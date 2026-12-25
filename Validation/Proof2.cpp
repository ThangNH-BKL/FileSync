#include "Fixtures.h"
#include "FileInstanceId.h"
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
        wchar_t temp[MAX_PATH]{};GetLongPathNameW(fs::temp_directory_path().c_str(),temp,MAX_PATH);
        const auto base=fs::path(temp)/("review"+std::to_string(GetTickCount64()));
        Require(fs::create_directory(base),"isolation");
        auto root=base/"a",mid=base/"b",dst=base/"c";
        for(auto d:{root,mid,dst,root/"child",base/"q",base/"q2",base/"l",base/"l2"})fs::create_directory(d);
        ServerEngine::Config sc;sc.serverRootUtf16=mid.wstring();sc.port=FreePort();sc.token="review";sc.extFilterSpec="*.txt";sc.verificationOptionsFromDialog=true;sc.fastUnchangedEnabled=true;
        sc.sched.mode=SchedMode::Window;sc.sched.windowStartMin=sc.sched.windowEndMin=0;

        sc.noResyncDeleted=true;
        sc.autoDeleteAfter7Days=true;
        sc.inventory=std::make_shared<inventory::Coordinator>(mid.wstring());
        std::wstring rel;Require(server_data_layout::DataRelative("127.0.0.1",root.wstring(),rel),"path");
        auto data=mid/rel;
        ClientEngine::Config cc;cc.serverIp="127.0.0.1";cc.port=sc.port;cc.token=sc.token;cc.watchRootUtf16=root.wstring();cc.queueDirectory=(base/"q").wstring();cc.logDirectory=(base/"l").wstring();cc.durableQueue=true;
        auto done=[](ServerEngine& e){auto h=e.ClientListDetails();return h.size()==1&&h[0].syncState==HostSyncState::Done;};
        TimeUi ui;
        const SourceFileTimes old{131600000001234567ULL,131700000007654321ULL};
        auto original=root/"history.txt",copy=data/"history.txt";
        Write(original,"first");PutTimes(original,old);
        auto identity=GetFileInstanceId(original.wstring());Require(!identity.empty(),"id");
        {
            ServerEngine x(sc,&ui);Require(x.Start(),"server");
            ClientEngine c(cc,&ui);Require(c.Start(),"client");
            WaitFor([&]{return done(x)&&Match(copy,"first",old);},"initial");
            std::puts("CHECK first confirmed");
            Require(retention::WriteReceipt(copy.wstring(),retention::Now()-retention::kSevenDays-20000000),"age");PutTimes(copy,old);
            std::atomic<bool> stop{false};sc.inventory->Sweep(true);
            retention::Sweeper sw(mid.wstring(),stop,nullptr,{},[&](const auto& r,const auto& path){sc.inventory->Deleted(r,path);return true;});
            auto stats=sw.Run();sc.inventory->Sweep(false);Sleep(1200);
            auto h=x.ClientListDetails();Require(!h.empty(),"live");
            auto v=sc.inventory->Get(h[0].hostKey);
            std::printf("CHECK swept=%llu exists=%d done=%d copied=%llu total=%llu inventoryOverride=%d\n",stats.deleted,int(fs::exists(copy)),int(done(x)),h[0].files.copied,h[0].files.total,int(v.replacing));
            Require(h[0].files.copied==0&&h[0].files.total==1,"online expiry");
            std::ofstream out(original,std::ios::app|std::ios::binary);out<<"-NEW";out.close();PutTimes(original,{old.created,old.written+111111111});
            Require(GetFileInstanceId(original.wstring())==identity,"different id");
            WaitFor([&]{return x.GetProgress().skipped>0||fs::exists(copy);},"followup");Sleep(1300);
            std::printf("CHECK appended same ID, source bytes=%llu destination exists=%d skipped=%llu done=%d\n",uint64_t(fs::file_size(original)),int(fs::exists(copy)),x.GetProgress().skipped,int(done(x)));Verify(copy,"first-NEW");c.Stop();x.Stop();
        }
        sc.inventory.reset();
        // Same File ID, old bytes once seen, but the most recent copy was different.
        for(int i=0;i<3;i++){
            const std::string bytes=i==0?"first":"fIRST";
            if(i!=2){
                Require(fs::remove(copy),"remove latest");
                std::ofstream out(original,std::ios::binary|std::ios::trunc);out<<bytes;out.close();
                PutTimes(original,old);
            }else Require(fs::remove(copy),"remove identical");
            Require(GetFileInstanceId(original.wstring())==identity,"identity drift");
            ServerEngine x(sc,&ui);Require(x.Start(),"start digest");
            ClientEngine c(cc,&ui);Require(c.Start(),"start source");
            WaitFor([&]{return done(x);},"digest result");
            const auto h=x.ClientListDetails().front();
            if(i==2)Require(!fs::exists(copy)&&x.GetProgress().skipped==1&&h.files.copied==0&&h.files.total==1,"identical skip");
            else {Verify(copy,bytes);Require(h.files.copied==1,"not restored");}
            c.Stop();x.Stop();
        }
        std::puts("PASS rollback A-B-A, same-length same-time edit, then identical skip across restarts");
        sc.noResyncDeleted=false;
        {std::ofstream out(original,std::ios::binary|std::ios::trunc);out<<"first-NEW";out.close();PutTimes(original,old);}
        for(int i=0;i<2;i++){
            sc.noResyncDeleted=i==0;
            ServerEngine x(sc,&ui);Require(x.Start(),"restart");
            ClientEngine c(cc,&ui);Require(c.Start(),"restart client");
            WaitFor([&]{return done(x);},"done");
            auto h=x.ClientListDetails().front();
            std::printf("CHECK restart noResync=%d exists=%d skipped=%llu done=%d copied=%llu total=%llu\n",int(sc.noResyncDeleted),int(fs::exists(copy)),x.GetProgress().skipped,int(done(x)),h.files.copied,h.files.total);
            Verify(copy,"first-NEW");std::puts("PASS restored bytes survived restart");
            c.Stop();x.Stop();
        }
    }catch(const std::exception& ex){std::fprintf(stderr,"ERR %s\n",ex.what());return 2;}
    WSACleanup();
}
