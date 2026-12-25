#include "Fixtures.h"
#include "DiskSensor.h"
#include "ServerRetention.h"
#include "LatestOnlyRelayPolicy.h"
#include "FastUnchangedPolicy.h"
#include <atomic>
struct TimeUi: IUiCallbacks {
    std::atomic<unsigned> done{0},healthy{0};
    void OnLog(LogLevel l,const std::string& s)override {
        if(s.find(" received_utc=")!=std::string::npos)++done;
        if(l==LogLevel::Error)std::fprintf(stderr,"log %s\n",s.c_str());
    }
    void OnConnState(ConnStateUi)override{}
    void OnSourceNote(const SourceNote& n)override{if(n.code=="HEALTHY")++healthy;}
};
template<class F>void WaitFor(F test,const char* why) {
    const auto end=Clock::now()+std::chrono::seconds(32);
    while(!test()){Require(Clock::now()<end,why);Sleep(10);}
}
SourceFileTimes ReadTimes(const fs::path& path){
    FileIo f;SourceFileTimes r;
    if(f.OpenForRead(path.wstring()))f.GetSourceTimes(r);
    return r;
}
void PutTimes(const fs::path& path,SourceFileTimes times){
    UniqueHandle f(CreateFileW(path.c_str(),FILE_WRITE_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
        nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
    auto c=retention::AsFileTime(times.created),w=retention::AsFileTime(times.written);
    Require(SetFileTime(f.get(),&c,nullptr,&w)!=FALSE,"fixture times");
}
uint64_t Received(const fs::path& p){
    uint64_t t=0;auto status=retention::ReadReceipt(p.wstring(),t);
    if(status!=retention::ReceiptStatus::Present){
        auto error=GetLastError();
        std::fprintf(stderr,"read status=%d error=%lu path length=%zu\n",int(status),error,p.wstring().size());
    }
    Require(status==retention::ReceiptStatus::Present,"receipt missing");
    return t;
}
bool Match(const fs::path& p,const std::string& value,SourceFileTimes t){
    if(!fs::exists(p))return false;
    try{Verify(p,value);return ReadTimes(p)==t;}catch(...){return false;}
}
int main(int argc,char** argv){ int slots=(argc>1 && *argv[1]=='2')?2:4;
    std::setvbuf(stdout,nullptr,_IONBF,0);
    WSADATA ws{};if(WSAStartup(MAKEWORD(2,2),&ws))return 1;
    try{

        const auto base=fs::temp_directory_path()/("Bench"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
        Require(fs::create_directory(base),"new test directory");
        auto root=base/"source",mid=base/"relay",dst=base/"final";
        for(const auto& p:{root,mid,dst})fs::create_directory(p);
        const std::string ip="127.0.0.1";
        auto server=[&](const fs::path& p){
            ServerEngine::Config s;s.port=FreePort();s.token="testonly";s.serverRootUtf16=p.wstring();s.extFilterSpec="*";
            s.verificationOptionsFromDialog=true;s.fastUnchangedEnabled=true;s.comparisonLogEnabled=true;
            s.autoDeleteAfter7Days=true;s.sched.mode=SchedMode::Window;s.sched.windowStartMin=s.sched.windowEndMin=0;return s;
        };
        auto a=server(mid),b=server(dst);while(a.port==b.port)b.port=FreePort();
        b.latestOnlyRelayPolicy=std::make_shared<LatestOnlyRelayPolicy>();
        Require(b.latestOnlyRelayPolicy->SetEnabled(ip,true),"relay policy");
        auto target=[&](fs::path src,fs::path dest){
            std::wstring rel;Require(server_data_layout::DataRelative(ip,src.wstring(),rel),"layout");return dest/rel;
        };
        auto data=target(root,mid),last=target(data,dst);
        auto client=[&](fs::path source,uint16_t port,std::string key){
            ClientEngine::Config c;c.serverIp=ip;c.port=port;c.token="testonly";c.watchRootUtf16=source.wstring();
            c.queueDirectory=(base/("wal"+key)).wstring();c.logDirectory=(base/("logs"+key)).wstring();
            fs::create_directory(c.queueDirectory);fs::create_directory(c.logDirectory);c.durableQueue=true;return c;
        };

        const SourceFileTimes old{131600000001234567ULL,131700000007654321ULL};
        const SourceFileTimes changed{old.created,old.written+7123456};
        std::string payload(4*1024*1024,0);
        uint32_t z=328526;
        for(auto& ch:payload){z=z*1664525+1013904223;ch=char(z>>24);}
        a.limitsFromDialog=true;a.maxActiveTransfers=slots;a.adaptiveMaximumBytesPerSecond=40*disk::MiB;
        if(argc>1 && *argv[1]=='R'){
            auto src=root/"report.txt",dest=data/"report.txt";
            auto opts=client(root,a.port,"1");
            Write(src,payload);PutTimes(src,old);
            {TimeUi su,cu;ServerEngine first(a,&su);Require(first.Start(),"server");
            ClientEngine sender(opts,&cu);Require(sender.Start(),"client");
            WaitFor([&]{return su.done==1;},"first commit");
            Require(Match(dest,payload,old),"base not committed");
            Sleep(500);
            for(char& x:payload)x^=0x55;
            Write(src,payload);PutTimes(src,changed);
            fs::path tmp;auto stages=mid/".fsync_state"/"transfer_stage";
            WaitFor([&]{
                for(const auto& item:fs::recursive_directory_iterator(stages)){
                    if(item.path().extension()==L".tmp"&&item.file_size()>=131072){
                        tmp=item.path();return true;
                    }
                }
                return false;
            },"find active stage");
            sender.Stop();first.Stop();
            Require(!tmp.empty()&&fs::exists(tmp)&&fs::file_size(tmp)<payload.size(),"partial staging");
            std::string prior=payload;for(char& x:prior)x^=0x55;
            Require(Match(dest,prior,old)&&su.done==1,"unverified file published before restart");
            // Simulate loss / corruption of buffered stage bytes, not a power cycle.
            Write(tmp,std::string(1048576,'?'));
            std::puts("PASS interrupted stage, previous contents and timestamps retained");}
            {TimeUi su,cu;ServerEngine again(a,&su);Require(again.Start(),"restart");
            ClientEngine sender(opts,&cu);Require(sender.Start(),"client restart");
            WaitFor([&]{return su.done>=1;},"recover");
            Require(Match(dest,payload,changed)&&Received(dest)>0,"recovery SHA/times");
            Sleep(300);sender.Stop();again.Stop();
            std::puts("PASS both endpoints restarted with bad temporary data, bytes, creation, modification and receipt verified");}
            WSACleanup();return 0;
        }
        if(argc>1&&*argv[1]=='O')a.autoDisk=false;
        TimeUi ui,cu;
        ServerEngine x(a,&ui);Require(x.Start(),"start");
        std::vector<std::unique_ptr<ClientEngine>> workers;
        std::vector<fs::path> sources,outputs;
        for(int i=1;i<=4;i++){
            auto key=std::to_string(i);
            auto src=base/("S"+key);
            fs::create_directory(src);
            sources.push_back(src/"report.txt");outputs.push_back(target(src,mid)/"report.txt");
            Write(sources.back(),payload);PutTimes(sources.back(),old);
            auto c=client(src,a.port,key);
            workers.push_back(std::make_unique<ClientEngine>(c,&cu));
        }
        const auto begin=Clock::now();
        for(auto& c:workers)Require(c->Start(),"client start");
        WaitFor([&]{return ui.done>=4;},"new files");
        std::printf("slots %d, 4 local sources x 4 MiB new, elapsed %.3f s\n",slots,std::chrono::duration<double>(Clock::now()-begin).count());
        auto view=x.DiskStatus();
        std::printf("sample disk=%d usage=%.1f read=%.1f write=%.1f latency=%.1f queue=%.2f cpu=%.1f free=%.1f slots=%u mode=%s\n",
            view.sample.physical,view.sample.busy,view.sample.read,view.sample.write,view.sample.Latency(),
            view.sample.queue,view.sample.cpu,view.sample.freePct,view.slots,disk::Label(view.mode));
        disk::Relay relay(outputs.front().parent_path().wstring());
        disk::Relay::ReadBudget(&relay,65536);
        Require(relay.Active(),"relay not identified");
        std::puts("PASS relay detection below active ServerRoot");
        std::vector<uint64_t> received;
        for(auto& dest:outputs){
            Require(Match(dest,payload,old),"initial data mismatch");
            received.push_back(Received(dest));
        }
        Sleep(550);
        auto now=Clock::now();
        for(auto& src:sources){
            std::ofstream out(src,std::ios::binary|std::ios::app);
            out.put('a');out.close();Require(out.good(),"append");
            PutTimes(src,changed);
        }
        payload+='a';
        WaitFor([&]{return ui.done>=8;},"appended");
        std::printf("slots %d, 4 local sources x 1 B appends, elapsed (includes watch delay) %.3f s\n",slots,std::chrono::duration<double>(Clock::now()-now).count());
        for(int i=0;i<4;++i){
            Require(Match(outputs[i],payload,changed)&&Received(outputs[i])>received[i],"append data mismatch");
        }
        Sleep(500);for(auto& c:workers)c->Stop();x.Stop();
        std::puts("PASS all 4 sources, new and appended; byte compare, both timestamps and receipt");
    }catch(const std::exception& e){std::fprintf(stderr,"FAIL %s\n",e.what());return 2;}
    WSACleanup();return 0;
}
