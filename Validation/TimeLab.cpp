#include "Fixtures.h"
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
    while(!test()){Require(Clock::now()<end,why);Sleep(80);}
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
void Wire(){
    FileDoneMsg m{},r{};m.relPath="report.txt";m.finalSize=19;m.times={123456789012345678ULL,133456789012345679ULL};
    std::vector<uint8_t> old,newer;
    Require(MarshalCompletion(m,false,old)&&MarshalCompletion(m,true,newer)&&newer.size()==old.size()+16,"wire length");
    Require(ReadCompletion(old,false,r)&&!r.times.Valid(),"old sender");
    Require(ReadCompletion(newer,true,r)&&r.times==m.times,"new sender");
    Require(!ReadCompletion(old,true,r)&&!ReadCompletion(newer,false,r),"no downgrade");
    newer.pop_back();Require(!ReadCompletion(newer,true,r),"truncated times");
    using namespace fast_unchanged;
    HashResult e{};e.available=true;e.times=m.times;
    std::vector<HashResult> got;
    auto data=Encode({e,{}},true);
    Require(Decode(data,2,got,true)&&got[0].times==m.times&&!got[1].available,"batch times");
    Require(!Decode(data,2,got,false),"wrong batch mode");
    data.back()=1;Require(!Decode(data,2,got,true),"nonempty unavailable");
    std::puts("PASS old/new completion and batch metadata, malformed and truncated frames");
}
int main(){
    std::setvbuf(stdout,nullptr,_IONBF,0);
    WSADATA ws{};if(WSAStartup(MAKEWORD(2,2),&ws))return 1;
    try{
        Wire();
        const auto base=fs::temp_directory_path()/("FileSyncTiming"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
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
        auto ca=client(root,a.port,"1"),cb=client(data,b.port,"2");
        const auto original=root/"report.txt",second=data/"report.txt",third=last/"report.txt";
        const SourceFileTimes old{131600000001234567ULL,131700000007654321ULL};
        const SourceFileTimes changed{old.created,old.written+7123456};
        const auto start=retention::Now();
        std::string payload="2020-01-01,device,ok";
        Write(original,payload);PutTimes(original,old);
        Write(root/"empty.txt","");PutTimes(root/"empty.txt",old);
        uint64_t firstReceipt=0,lastReceipt=0;
        {
            TimeUi ui;ServerEngine x(a,&ui),y(b,&ui);Require(x.Start()&&y.Start(),"server start");
            ClientEngine c(ca,&ui);Require(c.Start(),"client start");
            WaitFor([&]{return Match(second,payload,old);},"first hop");
            firstReceipt=Received(second);Require(firstReceipt>=start,"server receipt");
            ClientEngine relay(cb,&ui);Require(relay.Start(),"relay start");
            WaitFor([&]{return Match(third,payload,old)&&Match(last/"empty.txt","",old);},"two hops");
            lastReceipt=Received(third);Require(lastReceipt>=firstReceipt,"receipt local");
            WaitFor([&]{return ui.done>=2;},"UTC DONE log");
            std::puts("PASS two real loopback hops with retention, exact 100 ns times, empty file, local UTC log");
            Sleep(500);payload+=",append";
            Write(original,payload);PutTimes(original,changed);
            WaitFor([&]{return Match(second,payload,changed)&&Match(third,payload,changed);},"live edit forwarded");
            Require(Received(second)>firstReceipt&&Received(third)>lastReceipt,"new receipt on new data");
            firstReceipt=Received(second);lastReceipt=Received(third);
            c.Stop();relay.Stop();x.Stop();y.Stop();
            std::puts("PASS live data replacement and latest-only relay refresh both receipts");
        }
        std::atomic<bool> stop{false};
        retention::Sweeper sweep(dst.wstring(),stop,nullptr);
        Require(!sweep.Run().deleted&&Match(third,payload,changed),"fresh receipt for old file");
        PutTimes(second,{old.created-400,old.written});PutTimes(third,{old.created-900,old.written});
        {
            TimeUi ui;ServerEngine x(a,&ui),y(b,&ui);Require(x.Start()&&y.Start(),"restart");
            ClientEngine c(ca,&ui),relay(cb,&ui);Require(c.Start(),"source restart");
            WaitFor([&]{return Match(second,payload,changed);},"fast time correction first");
            Require(relay.Start(),"relay restart");
            WaitFor([&]{return Match(third,payload,changed);},"fast time correction final");
            WaitFor([&]{return ui.healthy>=2;},"healthy after restart");
            c.Stop();relay.Stop();x.Stop();y.Stop();
            Require(Received(second)==firstReceipt&&Received(third)==lastReceipt,"unchanged must not extend retention");
            Require(!fs::exists(last/"report (1).txt"),"duplicate");
            std::puts("PASS restart all endpoints, Fast unchanged repairs times without renewing receipts or duplicates");
        }
        Require(retention::WriteReceipt(third.wstring(),retention::Now()-retention::kSevenDays-10000000),"backdate receipt");
        PutTimes(third,{start,start});
        Require(sweep.Run().deleted==1&&!fs::exists(third)&&fs::exists(last/"empty.txt"),"retention expiry independent of source");
        std::puts("PASS retention keeps newly received old data and deletes only expired receipt despite recent source dates");
        const auto empty=last/"empty.txt";
        Write(retention::ReceiptPath(empty.wstring()),"corrupt");
        PutTimes(empty,old);
        Require(!sweep.Run().deleted&&Match(empty,"",old),"invalid receipt must not delete data");
        std::puts("PASS corrupt receipt protects old file");
        auto direct=server(base/"off");fs::create_directory(base/"off");
        direct.autoDeleteAfter7Days=false;direct.fastUnchangedEnabled=false;
        auto fresh=client(root,direct.port,"3");
        auto manual=target(root,base/"off")/"report.txt";
        {
            TimeUi ui;ServerEngine x(direct,&ui);Require(x.Start(),"no-retention server");
            ClientEngine c(fresh,&ui);Require(c.Start(),"no-retention client");
            WaitFor([&]{return Match(manual,payload,changed);},"ordinary sync with retention off");
            WaitFor([&]{return ui.healthy>=1;},"ordinary source healthy");
            c.Stop();x.Stop();
        }
        const auto originalReceipt=Received(manual);
        PutTimes(manual,{changed.created-1,changed.written});
        direct.autoDeleteAfter7Days=true;
        {
            TimeUi ui;ServerEngine x(direct,&ui);Require(x.Start(),"enable retention later");
            ClientEngine c(fresh,&ui);Require(c.Start(),"ordinary source restart");
            WaitFor([&]{return Match(manual,payload,changed);},"creation-only repair");
            WaitFor([&]{return ui.healthy>=1;},"ordinary source healthy after correction");
            c.Stop();x.Stop();
        }
        Require(Received(manual)==originalReceipt,"ordinary correction renewed receipt");
        std::puts("PASS Fast off, retention enabled after restart, creation-only repair keeps original receipt");
    }catch(const std::exception& e){std::fprintf(stderr,"FAIL %s\n",e.what());return 2;}
    WSACleanup();return 0;
}
