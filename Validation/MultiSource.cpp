#include "Fixtures.h"
#include <memory>
#include <atomic>

constexpr int clients=12, files=250;
class Observe final : public IUiCallbacks {
public:
    std::atomic<int> done{0};
    std::atomic<int> fast{0};
    void OnLog(LogLevel lv, const std::string& line) override {
        if(line.find("PERF_COMPARE mode=FAST result=DONE")!=std::string::npos){
            auto ix=line.find("fast_unchanged=");
            if(ix!=std::string::npos)fast.fetch_add(atoi(line.c_str()+ix+15));
            ++done;
        }
        if(lv==LogLevel::Error)std::fprintf(stderr,"%s\n",line.c_str());
    }
    void OnConnState(ConnStateUi) override {}
};
int main() {
    std::setvbuf(stdout,nullptr,_IONBF,0);
    WSADATA ws{};
    if(WSAStartup(MAKEWORD(2,2),&ws))return 1;
    try {
        const auto base=fs::current_path()/("lab"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
        Require(fs::create_directory(base),"base");
        ServerEngine::Config sc;
        sc.port=FreePort(); sc.token="lab"+std::to_string(GetTickCount64())+std::to_string(GetCurrentProcessId());
        const auto dst=base/"dst";
        fs::create_directory(dst);sc.serverRootUtf16=dst.wstring(); sc.extFilterSpec="*.txt";
        sc.verificationOptionsFromDialog=true;sc.comparisonLogEnabled=true;sc.fastUnchangedEnabled=true;
        sc.maxActiveTransfers=12; sc.limitsFromDialog=true;
        sc.sched.mode=SchedMode::Window;sc.sched.windowStartMin=sc.sched.windowEndMin=0;
        std::vector<ClientEngine::Config> cc;
        std::vector<fs::path> target;
        const auto stamp=fs::file_time_type::clock::now()-std::chrono::minutes(10);
        auto name=[](int j){return std::to_string(j)+".txt";};
        auto content=[](int i,int j,int change){
            auto val=std::string(4096,char(65+i));
            val[12]=char(35+j);val[2048]=char(48+change);return val;
        };
        for(int i=0;i<clients;++i) {
            auto source=base/("s"+std::to_string(i));fs::create_directory(source);
            ClientEngine::Config c;c.serverIp="127.0.0.1";c.port=sc.port;c.token=sc.token;c.watchRootUtf16=source.wstring();
            c.queueDirectory=(base/("q"+std::to_string(i))).wstring();
            c.logDirectory=(base/("l"+std::to_string(i))).wstring();
            fs::create_directory(c.queueDirectory);fs::create_directory(c.logDirectory);
            std::wstring rel;
            Require(server_data_layout::DataRelative(c.serverIp,c.watchRootUtf16,rel),"layout");
            target.push_back(dst/rel);cc.push_back(c);
            for(int j=0;j<files;++j){
                auto p=source/name(j);Write(p,content(i,j,0));fs::last_write_time(p,stamp);
            }
        }
        int changes=0;
        auto run=[&](bool seed,bool edit){
            
            if(edit) {
                ++changes;
                for(int i=0;i<clients;++i){
                    auto p=fs::path(cc[i].watchRootUtf16)/name(0);Write(p,content(i,0,changes));fs::last_write_time(p,stamp);
                }
            }
            Observe ui;ServerEngine server(sc,&ui);Require(server.Start(),"server");
            std::vector<std::unique_ptr<ClientEngine>> cs;
            for(auto& c:cc){
                cs.emplace_back(std::make_unique<ClientEngine>(c,&ui));
            }
            std::atomic<int> ready{0},success{0};
            std::atomic<bool> launch{false};
            std::vector<std::thread> start;
            for(int i=0;i<clients;++i)start.emplace_back([&,i]{
                ++ready;
                while(!launch.load())std::this_thread::yield();
                if(cs[i]->Start())++success;
            });
            while(ready<clients)std::this_thread::yield();
            auto started=Clock::now();
            launch=true;
            for(auto& t:start)t.join();
            Require(success==clients,"client");
            while(ui.done<clients && Clock::now()-started<std::chrono::seconds(60))
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-started).count();
            auto p=server.GetProgress();
            std::printf("seed=%d mixed=%d ms=%lld sessions=%d fast=%d unchanged=%llu updated=%llu failed=%llu\n",
                seed,edit,(long long)ms,ui.done.load(),ui.fast.load(),(unsigned long long)p.unchanged,(unsigned long long)p.updated,(unsigned long long)p.failed);
            Require(ui.done==clients && p.completed==clients*files && p.updated==(seed?clients*files:edit?clients:0) && !p.skipped && !p.failed,"progress");
            auto hosts=server.ClientListDetails();
            Require(hosts.size()==clients,"unique hosts");
            for(auto& h:hosts)Require(h.files.known&&!h.files.partial&&h.files.total==files&&h.files.copied==files,"unique files");
            for(auto& c:cs)c->Stop();
            server.Stop();
            for(int i=0;i<clients;++i)for(int j=0;j<files;++j)
                Verify(target[i]/name(j),content(i,j,j?0:changes));
            std::puts("3000/3000 byte checks PASS");
        };
        run(true,false);
        for(int k=0;k<3;++k)run(false,false);
        for(int k=0;k<2;++k)run(false,true);
    }catch(const std::exception& e){std::fprintf(stderr,"ERROR: %s\n",e.what());return 2;}
    WSACleanup();
}

