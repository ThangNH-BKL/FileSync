#include "Fixtures.h"
#include "DistinctProgress.h"

#include <memory>
#include <random>
#include <numeric>

void IndexTest(const fs::path& base){
    const std::string a(40,'a'),b(40,'b');
    DistinctProgress t;t.Open(base/"tree");
    auto check=[&](unsigned total,unsigned copied){
        auto f=t.Snapshot(true);
        Require(f.known&&!f.partial&&f.total==total&&f.copied==copied&&f.updated<=copied,"counter mismatch");
    };
    t.Discover(u8"ĐaTa/Test.txt",a);t.VerifiedAt(u8"đata\\test.TXT",a,t.Ticket(),true);check(1,1);
    auto path=u8"ĐATA\\test.txt";
    for(int i=0;i<1000;i++){
        t.Dirty(path,a);auto old=t.Ticket();
        t.Dirty(path,a);t.VerifiedAt(path,a,old,true);t.Erase(path,a,old);check(1,0);
        t.VerifiedAt(path,a,t.Ticket(),i%2==0);t.VerifiedAt(path,a,t.Ticket(),true);check(1,1);
    }
    t.Erase(path,a);check(0,0);t.Dirty(path,b);t.Erase(path,a);t.VerifiedAt(path,a,t.Ticket(),true);check(1,0);
    t.PolicySkip(path,b,t.Ticket());check(1,0);
    t.Dirty(path,b);t.VerifiedAt(path,b,t.Ticket(),false);check(1,1);t.Erase(path,b);
    Require(t.Snapshot(false).partial,"partial");
    std::puts("PASS 1000 repeats, mixed case and separators, stale ACK, late delete, recreate, retention skip");
    auto name=[](int j){return "Data/Archive/LongFolderName/2026/Region/"+std::to_string(j)+".log";};
    for(int i=0;i<1000;i++){t.Discover(name(i),a);t.VerifiedAt(name(i),a,t.Ticket(),true);}
    check(1000,1000);t.Dirty(name(0),a);check(1000,999);
    for(int i=0;i<100;i++)t.Dirty(name(i),a);
    check(1000,900);
    for(int i=0;i<100;i++)t.VerifiedAt(name(i),a,t.Ticket(),true);
    check(1000,1000);
    Require(!t.PageWrites(),"small workload should fit cache");
    std::puts("PASS 1000/1000 -> 999/1000 -> 900/1000 -> 1000/1000, zero spill writes");
    constexpr int n=60000;
    auto start=Clock::now();
    std::vector<int> keys(n);std::iota(keys.begin(),keys.end(),0);
    std::mt19937 rng(2026);
    for(int i=0;i<n;i++)t.Discover(name(i),a);
    check(n,1000);
    for(int i=0;i<n;i++)t.VerifiedAt(name(i),a,t.Ticket(),false);
    check(n,n);
    std::shuffle(keys.begin(),keys.end(),rng);
    for(int i=0;i<3000;i++)t.Dirty(name(keys[i]),a);
    check(n,n-3000);
    for(int i=0;i<3000;i++)t.VerifiedAt(name(keys[i]),a,t.Ticket(),true);
    check(n,n);
    Require(t.Healthy(),"adaptive cache");
    auto previous=t.Ticket();
    std::printf("PASS 60000 paths, 3000 random edits, %lld ms, page writes=%llu reads=%llu\n",
        (long long)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start).count(),t.PageWrites(),t.PageReads());
    t.Open(base/"replacement");
    check(0,0);
    Require(!t.PageReads()&&!t.PageWrites()&&t.Ticket()>previous,"old index references");
    t.Discover(name(1),a);t.VerifiedAt(name(1),a,previous,true);check(1,0);
    t.VerifiedAt(name(1),a,t.Ticket(),false);check(1,1);
    t.Close();Require(!fs::exists(base/"tree.counts"),"close");
    std::puts("PASS replacement inventory releases all 60000 old entries and starts at zero");
    DistinctProgress small(0);small.Open(base/"small");
    for(int i=0;i<10000;i++)small.Discover(name(i),a);
    for(int i=0;i<10000;i++)small.VerifiedAt(name(i),a,small.Ticket(),false);
    Require(small.Healthy()&&small.PageWrites()&&small.PageReads()&&small.Snapshot(true).copied==10000,"small RAM paging");
    std::puts("PASS 10000 entries under restricted cache, stale previous inventory ACK ignored");
    DistinctProgress broken(0);broken.Open(base/"not-created"/"test");
    for(int i=0;i<10000;i++)broken.Discover(name(i),a);
    Require(!broken.Healthy()&&!broken.Snapshot(true).known,"unavailable");
    std::puts("PASS spill failure reports unknown, temporary file removed on close");
}
int main(){
    std::setvbuf(stdout,nullptr,_IONBF,0);
    WSADATA ws{};if(WSAStartup(MAKEWORD(2,2),&ws))return 1;
    try{
        const auto base=fs::current_path()/("unique"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
        Require(fs::create_directory(base),"base");
        IndexTest(base);
        auto src=base/"src",dst=base/"dst";
        fs::create_directory(src);fs::create_directory(dst);
        ServerEngine::Config sc;sc.port=FreePort();sc.token="test"+std::to_string(GetTickCount64());
        sc.serverRootUtf16=dst.wstring();sc.extFilterSpec="*.txt";
        sc.verificationOptionsFromDialog=true;sc.comparisonLogEnabled=true;sc.fastUnchangedEnabled=true;
        sc.sched.mode=SchedMode::Window;sc.sched.windowStartMin=sc.sched.windowEndMin=0;
        ClientEngine::Config cc;cc.serverIp="127.0.0.1";cc.port=sc.port;cc.token=sc.token;
        cc.watchRootUtf16=src.wstring();cc.queueDirectory=(base/"q").wstring();cc.logDirectory=(base/"l").wstring();
        fs::create_directory(cc.queueDirectory);fs::create_directory(cc.logDirectory);
        std::wstring rel;Require(server_data_layout::DataRelative(cc.serverIp,cc.watchRootUtf16,rel),"layout");
        auto out=dst/rel;
        auto put=[&](const std::string& path,const std::string& v){
            Write(src/path,v);fs::last_write_time(src/path,fs::file_time_type::clock::now()-std::chrono::minutes(10));
        };
        for(int i=0;i<100;i++)put(std::to_string(i)+".txt","seed"+std::to_string(i));
        BenchUi ui;ServerEngine s(sc,&ui);Require(s.Start(),"server");
        std::unique_ptr<ClientEngine> c;
        auto start=[&](){c=std::make_unique<ClientEngine>(cc,&ui);Require(c->Start(),"start");};
        auto check=[&](int count,std::string path,std::string content){
            auto until=Clock::now()+std::chrono::seconds(45);
            for(;;){
                auto hosts=s.ClientListDetails();
                auto f=hosts.empty()?HostFileProgress{}:hosts[0].files;
                Require(f.copied<=f.total,"copied > total");
                if(hosts.size()==1&&hosts[0].syncState==HostSyncState::Done&&f.known&&!f.partial&&f.total==count&&f.copied==count){
                    try{Verify(out/path,content);break;}catch(...){}
                }
                if(Clock::now()>until){
                    std::printf("timeout %s expected %d observed %s raw %llu\n",path.c_str(),count,f.Label().c_str(),s.GetProgress().completed);
                    throw std::runtime_error("counts or bytes");
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        };
        start();check(100,"0.txt","seed0");
        for(int i=1;i<=5;i++){put("0.txt","edit"+std::to_string(i));check(100,"0.txt","edit"+std::to_string(i));}
        for(int i=0;i<100;i++)put("0.txt","burst"+std::to_string(i));
        check(100,"0.txt","burst99");
        auto raw=s.GetProgress().completed;
        Require(raw>=106,"watcher did not exercise repeated commits");
        std::printf("PASS live updates + 100 writes, raw=%llu unique=100/100, last bytes verified\n",raw);
        put("extra.txt","new");check(101,"extra.txt","new");
        fs::rename(src/"extra.txt",src/"renamed.txt");check(101,"renamed.txt","new");
        std::puts("PASS add and rename");
        Require(fs::remove(src/"renamed.txt"),"delete test file");check(100,"0.txt","burst99");
        put("renamed.txt","recreated");check(101,"renamed.txt","recreated");
        std::puts("PASS delete and recreate");
        for(int i=1;i<=10;i++){
            c->Stop();c.reset();
            auto end=Clock::now()+std::chrono::seconds(10);
            while(!s.ClientListDetails().empty()){Require(Clock::now()<end,"disconnect");std::this_thread::sleep_for(std::chrono::milliseconds(50));}
            start();check(101,"renamed.txt","recreated");
            Verify(out/"0.txt","burst99");for(int j=1;j<100;j++)Verify(out/(std::to_string(j)+".txt"),"seed"+std::to_string(j));
        }
        c->Stop();s.Stop();
        std::puts("PASS 10 reconnects, 101/101 each time, all bytes checked");
    }catch(const std::exception& e){std::fprintf(stderr,"ERROR %s\n",e.what());return 2;}
    WSACleanup();
}
