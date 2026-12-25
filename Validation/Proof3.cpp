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
        auto sc2=sc;sc2.port=FreePort();while(sc2.port==sc.port)sc2.port=FreePort();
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

        c.Stop();relay.Stop();x.Stop();y.Stop();
        PutTimes(data/"report.txt",{old.created-333,old.written+111});PutTimes(last/"report.txt",{old.created-236,old.written+111});
        auto t1=Received(data/"report.txt"),t2=Received(last/"report.txt");
        ServerEngine m(sc,&ui),n(sc2,&ui);Require(m.Start()&&n.Start(),"restart");
        ClientEngine c2(cc,&ui),r2(cc2,&ui);Require(r2.Start(),"relay before source");
        WaitFor([&]{return done(n);},"relay first done");
        auto seen=ReadTimes(last/"report.txt");
        std::printf("CHECK relay-first temporarily propagated wrong timestamp=%d\n",int(!(seen==only)));
        Require(c2.Start(),"first hop after relay");
        WaitFor([&]{return done(m)&&Match(data/"report.txt","second",only);},"time correction");
        for(int j=0;j<160&&!Match(last/"report.txt","second",only);j++)Sleep(100);
        std::printf("CHECK after first hop repairs both times mid=%d last=%d receiptsStable=%d\n",int(Match(data/"report.txt","second",only)),int(Match(last/"report.txt","second",only)),int(Received(data/"report.txt")==t1&&Received(last/"report.txt")==t2));
        Sleep(1200);
        const SourceFileTimes creation{only.created+400000,only.written};
        PutTimes(root/"report.txt",creation);
        for(int j=0;j<130&&!Match(last/"report.txt","second",creation)&&!fs::exists(last/"report (1).txt");j++)Sleep(100);
        std::printf("CHECK creation-only at source: primary mid=%d final=%d numbered mid=%d final=%d\n",int(Match(data/"report.txt","second",creation)),int(Match(last/"report.txt","second",creation)),int(Match(data/"report (1).txt","second",creation)),int(Match(last/"report (1).txt","second",creation)));
        WaitFor([&]{return done(m)&&done(n);},"settle after timestamp correction");
        view(m,"mid after creation-only");view(n,"final after creation-only");
        Require(Match(data/"report.txt","second",creation)&&Match(last/"report.txt","second",creation)&&
          !fs::exists(data/"report (1).txt")&&!fs::exists(last/"report (1).txt"),"creation-only change");
        Require(Received(data/"report.txt")==t1&&Received(last/"report.txt")==t2,"receipt changed");
        c2.Stop();r2.Stop();m.Stop();n.Stop();
        std::puts("PASS creation-only change preserved across two hops");
        ServerEngine s(sc,&ui),t(sc2,&ui);Require(s.Start()&&t.Start(),"reopen identity");
        ClientEngine c3(cc,&ui),r3(cc2,&ui);Require(c3.Start()&&r3.Start(),"clients after correction");
        WaitFor([&]{return done(s)&&done(t);},"settle after restart");
        auto third=creation;third.written+=98765;
        Write(root/"report.txt","third");PutTimes(root/"report.txt",third);
        WaitFor([&]{return done(s)&&done(t)&&Match(data/"report.txt","third",third)&&
            Match(last/"report.txt","third",third);},"edit after correction and restart");
        Require(!fs::exists(data/"report (1).txt")&&!fs::exists(last/"report (1).txt"),"extra copy");
        c3.Stop();r3.Stop();s.Stop();t.Stop();
        std::puts("PASS corrected identity survives restart and later content update on both hops");
    }catch(const std::exception& ex){std::fprintf(stderr,"ERR %s\n",ex.what());return 2;}
    WSACleanup();
}
