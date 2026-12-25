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
        wchar_t temp[MAX_PATH]{};GetLongPathNameW(fs::temp_directory_path().c_str(),temp,MAX_PATH);
        const auto base=fs::path(temp)/("review"+std::to_string(GetTickCount64()));
        Require(fs::create_directory(base),"isolation");
        auto root=base/"a",mid=base/"b",dst=base/"c";
        for(auto d:{root,mid,dst,root/"child",base/"q",base/"q2",base/"l",base/"l2"})fs::create_directory(d);
        ServerEngine::Config sc;sc.serverRootUtf16=mid.wstring();sc.port=FreePort();sc.token="review";sc.extFilterSpec="*.txt";sc.verificationOptionsFromDialog=true;sc.fastUnchangedEnabled=true;
        sc.sched.mode=SchedMode::Window;sc.sched.windowStartMin=sc.sched.windowEndMin=0;
        sc.inventory=std::make_shared<inventory::Coordinator>(mid.wstring());
        auto sc2=sc;sc2.inventory.reset();sc2.port=FreePort();while(sc2.port==sc.port)sc2.port=FreePort();
        sc2.serverRootUtf16=dst.wstring();sc2.latestOnlyRelayPolicy=std::make_shared<LatestOnlyRelayPolicy>();sc2.latestOnlyRelayPolicy->SetEnabled("127.0.0.1",true);
        std::wstring rel;Require(server_data_layout::DataRelative("127.0.0.1",root.wstring(),rel),"path");
        auto data=mid/rel;Require(server_data_layout::DataRelative("127.0.0.1",data.wstring(),rel),"path2");
        auto last=dst/rel;
        ClientEngine::Config cc;cc.serverIp="127.0.0.1";cc.port=sc.port;cc.token=sc.token;cc.watchRootUtf16=root.wstring();cc.queueDirectory=(base/"q").wstring();cc.logDirectory=(base/"l").wstring();cc.durableQueue=true;
        auto cc2=cc;cc2.port=sc2.port;cc2.watchRootUtf16=data.wstring();cc2.queueDirectory=(base/"q2").wstring();cc2.logDirectory=(base/"l2").wstring();
        TimeUi ui;ServerEngine x(sc,&ui),y(sc2,&ui);Require(x.Start()&&y.Start(),"launch");
        const SourceFileTimes old{131600000001234567ULL,131700000007654321ULL};
        auto put=[&](auto file,auto bytes){Write(file,bytes);PutTimes(file,old);};
        put(root/"report.txt","first");put(root/"child"/"sub.txt","child");
        auto done=[&](ServerEngine& e){auto h=e.ClientListDetails();return h.size()==1&&h[0].syncState==HostSyncState::Done;};
        auto view=[&](ServerEngine& e,const char* why){auto h=e.ClientListDetails();if(h.size())std::printf("CHECK %s done=%d copied=%llu total=%llu partial=%d\n",why,int(done(e)),h[0].files.copied,h[0].files.total,int(h[0].files.partial));};
        ClientEngine c(cc,&ui);Require(c.Start(),"source");
        WaitFor([&]{return done(x)&&Match(data/"report.txt","first",old);},"hop1");
        ClientEngine relay(cc2,&ui);Require(relay.Start(),"relay");
        WaitFor([&]{return done(y)&&Match(last/"report.txt","first",old);},"hop2");
        std::puts("CHECK initial two hops exact bytes and both times");
        auto edit=old;edit.written+=123456789;Write(root/"report.txt","second");PutTimes(root/"report.txt",edit);
        WaitFor([&]{return Match(data/"report.txt","second",edit)&&Match(last/"report.txt","second",edit);},"edited");
        std::puts("CHECK edit two hops exact bytes and both times");
        auto only=edit;only.written+=99991;PutTimes(root/"report.txt",only);
        for(int i=0;i<100&&!Match(last/"report.txt","second",only);i++)Sleep(100);
        std::printf("CHECK mtime-only mid=%d last=%d\n",int(Match(data/"report.txt","second",only)),int(Match(last/"report.txt","second",only)));
        relay.Stop();y.Stop();WaitFor([&]{return done(x);},"idle");view(x,"before");
        fs::rename(root/"child",base/"movedOut");
        Sleep(1900);put(root/"sentinel.txt","after");
        WaitFor([&]{return done(x)&&Match(data/"sentinel.txt","after",old);},"sentinel");Sleep(2200);view(x,"move-out actual client=2");
        Require(x.ClientListDetails().at(0).files.total==2&&x.ClientListDetails().at(0).files.copied==2,"stale total after move-out");
        c.Stop();WaitFor([&]{return x.ClientListDetails().empty();},"off");ClientEngine back(cc,&ui);Require(back.Start(),"back");WaitFor([&]{return done(x);},"reconnect");view(x,"reconnected actual client=2");
        const auto file=data/"sentinel.txt";
        Require(retention::WriteReceipt(file.wstring(),retention::Now()-retention::kSevenDays-20000000),"backdate");PutTimes(file,old);
        std::atomic<bool> stop{false};retention::Sweeper sweep(mid.wstring(),stop,nullptr,{},[&](const auto& r,const auto& path){sc.inventory->Deleted(r,path);return true;});
        auto stats=sweep.Run();
        std::printf("CHECK swept=%llu sentinel-present=%d\n",stats.deleted,int(fs::exists(file)));
        Sleep(1800);view(x,"after sweep actual sentinels=0 remaining current=1");
        Require(x.ClientListDetails().at(0).files.copied==1&&x.ClientListDetails().at(0).files.total==2,"stale verified after sweep");
        back.Stop();x.Stop();
        std::puts("PASS move out and online expiry");
    }catch(const std::exception& ex){std::fprintf(stderr,"ERR %s\n",ex.what());return 2;}
    WSACleanup();
}
