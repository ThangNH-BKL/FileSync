#include "Fixtures.h"
#include "FileVersionStore.h"
#include "ServerRetention.h"
#include "OfflineInventory.h"
using inventory::Coordinator;
template<class F>void Until(F f,const char* label,int seconds=55){
    auto end=Clock::now()+std::chrono::seconds(seconds);
    while(!f()){
        Require(Clock::now()<end,label);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}
inventory::Load idle(){
    inventory::Load sample;sample.measured=true;sample.busy=8;
    return sample;
}
struct Worker{
    GlobalTransferControl traffic;
    std::atomic<bool> stop{false};
    std::thread worker;
    explicit Worker(Coordinator& c):worker([&]{c.Run(stop,traffic);}){}
    ~Worker(){stop=true;worker.join();}
};
struct Bound{
    std::string key,source;
    fs::path data,meta,root;
    Bound(const fs::path& dst,const fs::path& dir):source(WideToUtf8(dir.wstring())),root(dst){
        std::wstring file,m;std::string e,id;
        bool good=server_layout_binding::Prepare(dst.wstring(),"127.0.0.1","ignored",dir.wstring(),file,m,e,&id);
        if(!good)std::printf("binding %s\n",e.c_str());
        Require(good,"binding");
        key="127.0.0.1\\"+id;data=file;meta=m;
        fs::create_directories(data);
    }
    fs::path Put(const std::wstring& path,char id,bool receipt=true){
        VersionPlan plan;
        Require(FileVersionStore::Resolve(root.wstring(),data.wstring(),(data/path).wstring(),std::string(40,id),plan,meta.wstring()),"resolve");
        Write(plan.destination,"payload");
        if(receipt)Require(retention::WriteReceipt(plan.destination,retention::Now()),"receipt");
        return plan.destination;
    }
    inventory::View Wait(Coordinator& c,int count){
        try{
            Until([&]{auto v=c.Get(key);return v.files.known&&v.files.copied==count&&v.note.find("Server inventory")==0;},"wait inventory");
        }catch(...){auto v=c.Get(key);std::printf("expected %d observed %s, %s\n",count,v.files.Label().c_str(),v.note.c_str());throw;}
        return c.Get(key);
    }
};
int main(){
    std::setvbuf(stdout,nullptr,_IONBF,0);
    WSADATA ws{};if(WSAStartup(MAKEWORD(2,2),&ws))return 1;
    try{
        inventory::Policy policy;
        inventory::Load l;
        Require(policy.Rate(l,0)==50,"no telemetry");
        l.measured=true;
        for(auto p:std::vector<std::pair<double,unsigned>>{{0,2000},{19,2000},{20,1000},{40,300},{60,50},{75,0},{90,0}}){
            l.busy=p.first;Require(policy.Rate(l,100)==p.second,"load levels");
        }
        l.busy=0;Require(policy.Rate(l,7099)==0&&policy.Rate(l,7100)==2000,"hold");
        l.latencyMs=44;Require(!policy.Rate(l,9000),"latency");
        l.latencyMs=0;l.queue=10;Require(!policy.Rate(l,18000),"queue");l.queue=0;
        l.verifying=true;Require(policy.Rate(l,27000)==50,"verification");
        l.verifying=false;l.active=1;Require(policy.Rate(l,28000)==300,"live");
        l.slowFlush=true;Require(!policy.Rate(l,29000),"flush");
        std::puts("PASS thresholds, 7s hysteresis, latency, queue, live priority and fast verification");
        wchar_t temp[MAX_PATH]{};
        Require(GetLongPathNameW(fs::temp_directory_path().c_str(),temp,MAX_PATH)>0,"temp");
        auto base=fs::path(temp)/("offline"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
        auto dst=base/"dst",src=base/"src";
        fs::create_directories(dst);fs::create_directories(src);
        Bound a(dst,src),b(dst,base/"sourceB");
        auto one=a.Put(L"one.txt",'a',false);
        auto second=a.Put(L"one.txt",'b');
        a.Put(L"two (1).txt",'e');
        a.Put(L"legacy.txt",'f',false);
        Write(a.data/L"one (Client_DL(7)).txt","history");
        Write(a.data/L".fsync.stage.tmp","unpublished");
        Write(a.data/L"manual.txt","unverified");
        fs::create_directories(a.data/L".fsync_state");
        Write(a.data/L".fsync_state"/"internal","not data");
        {
            const auto prefix=a.data.wstring().size()+1;
            Require(prefix<230,"fixture too long");
            const auto file=std::wstring(246-prefix-4,L'x')+L".txt";
            const auto path=a.Put(file,'9');
            std::wstring archive;
            Require(FileVersionStore::ArchiveDeletedGeneration(dst.wstring(),a.data.wstring(),
                path.wstring(),std::string(40,'9'),a.meta.wstring(),archive),"long archive");
            Require(archive.size()>=260,"long fixture");
            Verify(fs::path(L"\\\\?\\"+archive),"payload");
            Require(FileVersionStore::ArchiveDeletedGeneration(dst.wstring(),a.data.wstring(),
                path.wstring(),std::string(40,'9'),a.meta.wstring(),archive),"archive replay");
            std::puts("PASS long Client_DL rename above MAX_PATH including replay and byte check");
        }
        auto expired=b.Put(L"expired.txt",'a');
        auto fresh=b.Put(L"fresh.txt",'b');
        auto receipt=retention::Now()-10ull*86400*10000000;
        Require(retention::WriteReceipt(expired.wstring(),receipt),"expired receipt");
        std::string cached;
        {
            Coordinator c(dst.wstring(),true);
            c.Register(a.key,a.source,false);c.Register(b.key,b.source,false);
            Worker w(c);
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            Require(c.Get(a.key).note=="Waiting for Retention"&&!c.Get(b.key).files.known,"sweep priority");
            c.Sweep(false);
            auto v=a.Wait(c,3);
            Require(v.uncertain==1&&v.files.partial&&v.cache.empty(),"unknown isolated");
            Require(b.Wait(c,2).files.total==2,"second host");
            Verify(one,"payload");Verify(second,"payload");
            std::puts("PASS binding, numbered versions counted once, natural (1), legacy, unknown, private and archived exclusions");
            c.Sweep(true);
            int events=0;
            retention::Sweeper sweep(dst.wstring(),w.stop,nullptr,{},[&](auto& r,auto& p){
                c.Deleted(r,p);++events;return true;
            });
            auto stats=sweep.Run();c.Sweep(false);
            Require(stats.deleted==1&&events==1&&!fs::exists(expired)&&fs::exists(fresh)&&c.Get(b.key).files.total==1,"retention");
            Require(c.Get(a.key).files.total==3,"independent");
            c.Register(b.key,b.source,true,{},true);
            cached=b.Wait(c,1).cache;Require(!cached.empty(),"cache");
            std::puts("PASS real retention deletion adjusts only affected inventory, manual recount");
            fs::remove(one);
            c.Register(a.key,a.source,true,{},true);
            a.Wait(c,3);
            Verify(second,"payload");
            std::puts("PASS missing primary, surviving version keeps logical count");
        }
        {
            Coordinator c(dst.wstring());Worker w(c);
            c.Register(b.key,b.source,false,cached);Require(b.Wait(c,1).cache==cached,"restore");
            Coordinator damaged(dst.wstring());Worker w2(damaged);
            damaged.Register(b.key,b.source,false,"12345"+cached);
            Require(b.Wait(damaged,1).cache==cached,"corruption");
            auto late=b.Put(L"late.txt",'d');
            Coordinator changed(dst.wstring());Worker w3(changed);
            changed.Register(b.key,b.source,false,cached);
            b.Wait(changed,2);
            std::puts("PASS clean cache, tampered count and changed folder on restart");
        }
        {
            Coordinator c(dst.wstring(),true,idle);c.Sweep(true);
            c.Register(b.key,b.source,false);
            Worker w(c);w.traffic.ObserveStageFlush(90000);
            bool offered=false;
            retention::Sweeper sweep(dst.wstring(),w.stop,nullptr,{},{},[&](const auto& root,HANDLE h,uint64_t n){
                if(root==b.data.wstring())offered=true;
                c.Offer(root,h,n);
            });
            Require(sweep.Run().deleted==0&&offered,"summary");
            auto mark=Clock::now();c.Sweep(false);b.Wait(c,2);
            Require(Clock::now()-mark<std::chrono::seconds(4),"unnecessary second traversal");
            std::puts("PASS complete Retention receipt count reused during IO hold, no second walk");
        }
        for(int i=0;i<180;++i){
            auto f=b.data/(std::to_string(i)+".csv");
            Write(f,"data");Require(retention::WriteReceipt(f.wstring(),retention::Now()),"load");
        }
        {
            Coordinator c(dst.wstring());Worker w(c);w.traffic.ObserveStageFlush(55000);
            c.Register(b.key,b.source,false);c.Register(a.key,a.source,false);
            Until([&]{return c.Get(b.key).note=="Waiting for disk";},"pressure");
            Require(!c.Get(a.key).files.known&&c.Get(a.key).note=="Inventory pending","serial");
            c.Connection(b.key,true);
            Until([&]{return c.Get(a.key).note=="Waiting for disk";},"next root");
            Require(!c.Get(b.key).files.known&&c.Get(b.key).note.empty(),"cancel");
            std::puts("PASS slow flush pauses worker, one folder, cancellation and no partial commit");
        }
        {
            std::atomic<bool> pressure{true};
            Coordinator c(dst.wstring(),false,[&]{auto x=idle();if(pressure)x.busy=92;return x;});
            Worker w(c);c.Register(b.key,b.source,false);
            Until([&]{return c.Get(b.key).note=="Waiting for disk";},"pause");
            const auto tick=Clock::now();
            pressure=false;b.Wait(c,182);
            const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-tick).count();
            Require(elapsed>=6800,"early resume");
            std::printf("PASS simulated high disk load to idle, 182 files after %lld ms including cooldown\n",elapsed);
        }
        {
            auto tracker=std::make_shared<Coordinator>(dst.wstring(),false,idle);
            tracker->Register(b.key,b.source,false);
            tracker->Register(a.key,a.source,false);
            ServerEngine::Config sc;sc.serverRootUtf16=dst.wstring();sc.port=FreePort();sc.token="test"+std::to_string(GetTickCount64());
            sc.inventory=tracker;sc.extFilterSpec="*.txt";sc.sched.mode=SchedMode::Window;
            sc.sched.windowStartMin=sc.sched.windowEndMin=0;
            sc.verificationOptionsFromDialog=true;sc.fastUnchangedEnabled=true;
            BenchUi ui;ServerEngine server(sc,&ui);Require(server.Start(),"server");
            ClientEngine::Config cc;cc.serverIp="127.0.0.1";cc.token=sc.token;cc.port=sc.port;
            cc.watchRootUtf16=src.wstring();cc.queueDirectory=(base/"q").wstring();cc.logDirectory=(base/"logs").wstring();
            fs::create_directory(cc.queueDirectory);fs::create_directory(cc.logDirectory);
            auto writeLive=[&](std::string content){
                Write(src/"live.txt",content);
                fs::last_write_time(src/"live.txt",fs::file_time_type::clock::now()-std::chrono::minutes(10));
            };
            writeLive("initial");
            ClientEngine client(cc,&ui);Require(client.Start(),"client");
            Until([&]{auto h=server.ClientListDetails();return h.size()==1&&h[0].files.copied==1;},"live copy");
            Verify(a.data/"live.txt","initial");
            writeLive("latest");
            Until([&]{try{Verify(a.data/"live.txt","latest");return true;}catch(...){return false;}},"edit");
            Require(tracker->Get(a.key).note.empty()&&!tracker->Get(a.key).files.known,"live wins");
            b.Wait(*tracker,182);
            client.Stop();server.Stop();
            std::puts("PASS real reconnect supersedes offline job while second folder scanned, live bytes verified");
        }
    }catch(std::exception& e){std::fprintf(stderr,"ERROR %s\n",e.what());return 2;}
    WSACleanup();
}
