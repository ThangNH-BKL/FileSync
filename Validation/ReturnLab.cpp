#include <sstream>
#include "Fixtures.h"
#include "SourceRootGuard.h"
#include "SourceMoves.h"
#include "../FileSyncManager/VolumeLookup.h"
#include "ReportTransport.h"


#include <atomic>
#include <set>

class Ui final:public IUiCallbacks {
    std::mutex lock;
    std::vector<SourceNote> notes;
public:
    std::vector<std::string> changes;
    std::atomic<bool> rejected{false};
    void OnLog(LogLevel level,const std::string& line)override{
        if(line.find("Folder change [OLD]")!=std::string::npos){std::lock_guard<std::mutex> guard(lock);changes.push_back(line);}
        if(level==LogLevel::Error)std::fprintf(stderr,"log %s\n",line.c_str());
    }
    void OnConnState(ConnStateUi state)override{if(state==ConnStateUi::AuthFail)rejected=true;}
    void OnSourceNote(const SourceNote& n)override{
        std::lock_guard<std::mutex> guard(lock);
        std::printf("note %.64s %.24s %.120s\n",n.code.c_str(),n.action.c_str(),n.detail.c_str());
        notes.push_back(n);
    }
    bool has(const std::string& code) {
        std::lock_guard<std::mutex> guard(lock);
        for(const auto& n:notes)if(n.code==code)return true;
        return false;
    }
};
template<class F>void Until(F test,const char* why,int seconds=35) {
    const auto end=Clock::now()+std::chrono::seconds(seconds);
    while(!test()){
        Require(Clock::now()<end,why);
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
    }
}
std::wstring Fingerprint(const fs::path& path) {
    auto h=CreateFileW(path.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
        nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,nullptr);
    BY_HANDLE_FILE_INFORMATION i{};
    Require(h!=INVALID_HANDLE_VALUE && GetFileInformationByHandle(h,&i),"folder id");
    CloseHandle(h);
    return source_retry::FolderId(i);
}
std::set<fs::path> Dirs(const fs::path& parent) {
    std::set<fs::path> result;
    for(const auto& entry:fs::directory_iterator(parent))if(entry.is_directory())result.insert(entry.path());
    return result;
}
bool EqualBytes(const fs::path& path,const std::string& bytes){
    try{Verify(path,bytes);return true;}catch(...){return false;}
}

int main(){
    std::setvbuf(stdout,nullptr,_IONBF,0);
    WSADATA ws{};if(WSAStartup(MAKEWORD(2,2),&ws))return 1;
    try{
        std::wstring tmp;
        Require(server_layout_binding::LongSpelling(fs::temp_directory_path().wstring(),tmp),"temp");
        auto base=fs::path(tmp)/("Return Lab "+std::to_string(GetTickCount64())+"-"+std::to_string(GetCurrentProcessId()));
        Require(fs::create_directory(base),"base");
        auto a=base/"A",b=a/"TEST",c=b/"TEST1",dst=base/"dst",stage=base/"stage";
        fs::create_directory(a);fs::create_directory(dst);
        ServerEngine::Config sc;sc.port=FreePort();sc.token="test-"+std::to_string(GetTickCount64());
        sc.serverRootUtf16=dst.wstring();sc.extFilterSpec="*.txt";sc.autoDeleteAfter7Days=true;
        sc.verificationOptionsFromDialog=true;sc.fastUnchangedEnabled=true;
        sc.sched.mode=SchedMode::Window;sc.sched.windowStartMin=sc.sched.windowEndMin=0;
        ClientEngine::Config cfg;cfg.serverIp="127.0.0.1";cfg.port=sc.port;cfg.token=sc.token;
        cfg.stableWatchRoot=a.wstring();cfg.managedFolderId=Fingerprint(a);
        cfg.sourceId=std::string(64,'A');cfg.durableQueue=true;
        cfg.queueDirectory=(base/"queue").wstring();cfg.logDirectory=(base/"logs").wstring();
        fs::create_directory(cfg.queueDirectory);fs::create_directory(cfg.logDirectory);
        Write(a/".FileSyncIdentity",cfg.sourceId);
        std::wstring rel;Require(server_data_layout::DataRelative(cfg.serverIp,cfg.stableWatchRoot,rel),"rel");
        const auto target=dst/rel;
        Ui ui;
        std::string key;
        auto shortName=[](const fs::path& p){
            wchar_t buf[1025]{};auto n=GetShortPathNameW(p.c_str(),buf,1025);
            Require(n>0&&n<1025,"short path lookup");return fs::path(buf);
        };
        auto writeData=[&](const fs::path& p,const std::string& value){
            Write(p/"data.txt",value);
            fs::last_write_time(p/"data.txt",fs::file_time_type::clock::now()-std::chrono::minutes(10));
        };
        auto extras=[&](const fs::path& dir,int count){
            for(int i=1;i<=5;i++){
                auto p=dir/("extra"+std::to_string(i)+".txt");
                if(i>count){fs::remove(p);continue;}
                Write(p,"keep-"+std::to_string(i));
                fs::last_write_time(p,fs::file_time_type::clock::now()-std::chrono::minutes(10));
            }
        };
        auto check=[&](const fs::path& dir,const std::string& expected,int n,const fs::path& label){
            Require(Fingerprint(dir)==cfg.managedFolderId,"identity");
            const uint64_t count=n==0?6:n==1?2:(n==2||n==6)?4:1;
            cfg.watchRootUtf16=dir.wstring();
            ServerEngine server(sc,&ui);Require(server.Start(),"server");
            ClientEngine client(cfg,&ui);Require(client.Start(),"client");
            Until([&]{auto list=server.ClientListDetails();
                if(list.size()!=1||list[0].syncState!=HostSyncState::Done)return false;
                const auto& h=list.front();
                if(key.empty())key=h.hostKey;
                return h.hostKey==key&&h.files.known&&!h.files.partial&&!h.files.loading&&h.files.total==count&&h.files.copied==count&&
                    h.relocatedRoot==label.u8string()&&EqualBytes(target/"data.txt",expected);
            },"content, location or Processed mismatch");
            for(int i=1;i<=5;i++) Verify(target/("extra"+std::to_string(i)+".txt"),"keep-"+std::to_string(i));
            client.Stop();server.Stop();
            Require(ui.changes.size()==size_t(n),"missing or duplicate folder change");
            Require(client.LastDurableStopHealthy(),"WAL");
        };
        extras(a,5);writeData(a,"original");auto alias=shortName(a);
        check(alias,"original",0,{});check(a,"original",0,{});
        if(!server_layout_binding::EqualPath(alias.wstring(),a.wstring()))std::puts("PASS real Windows 8.3 alias to long path, no false move");
        else std::puts("SKIP no 8.3 alias available on volume");
        fs::rename(a,stage);fs::create_directory(a);fs::rename(stage,b);
        extras(b,1);writeData(b,"first");check(shortName(b),"first",1,b);check(b,"first",1,b);
        std::puts("PASS A -> A/TEST with replaced A, second connection no duplicate");
        fs::rename(b,stage);fs::create_directory(b);fs::rename(stage,c);
        extras(c,3);writeData(c,"second");check(c,"second",2,c);check(shortName(c),"second",2,c);
        std::puts("PASS A/TEST -> A/TEST/TEST1, OLD is A/TEST");
        fs::rename(c,stage);fs::rename(a,base/"oldcontainers");fs::rename(stage,a);
        extras(a,0);writeData(a,"return");check(shortName(a),"return",3,a);check(a,"return",3,a);
        std::puts("PASS return and restart, stable HostKey, Processed 1/1, Retention enabled");
        std::puts("PASS 6/6 -> 2/2 -> 4/4 -> 1/1, all five historical files retained and byte verified");
        {
            fs::rename(a/"data.txt",base/"held.txt");
            cfg.watchRootUtf16=a.wstring();
            ServerEngine server(sc,&ui);Require(server.Start(),"empty server");
            ClientEngine client(cfg,&ui);Require(client.Start(),"empty client");
            auto done=[&](uint64_t count){
                auto rows=server.ClientListDetails();
                if(rows.size()!=1||rows[0].hostKey!=key||rows[0].syncState!=HostSyncState::Done)return false;
                auto f=rows[0].files;
                return f.known&&!f.partial&&!f.loading&&f.total==count&&f.copied==count;
            };
            Until([&]{return done(0);},"empty should be 0/0");
            std::puts("PASS empty 0/0 despite old data at server");
            auto from=a/"Before",to=a/"After";
            fs::create_directory(from);extras(from,3);
            Until([&]{return done(3)&&EqualBytes(target/"Before"/"extra3.txt","keep-3");},"live initial");
            fs::rename(from,to);
            Until([&]{return done(3)&&EqualBytes(target/"After"/"extra3.txt","keep-3");},"live folder renamed; stale total");
            for(int i=1;i<=3;i++) Verify(target/"After"/("extra"+std::to_string(i)+".txt"),"keep-"+std::to_string(i));
            client.Stop();server.Stop();
            Require(client.LastDurableStopHealthy(),"live WAL");
            std::puts("PASS live directory rename 3/3 -> 3/3, content verified, no artificial deletes");
        }
        moves::Log history;Require(history.Open(dst.wstring(),key,false),"history");
        LONGLONG pos=0;std::string data;Require(history.Read(history.size,data,pos)&&!pos,"read");
        std::istringstream input(data);std::string line;
        std::vector<fs::path> route{a,b,c,a};
        for(int i=0;i<3;++i){
            Require(bool(std::getline(input,line)),"missing step");
            Require(line.substr(24)=="\t"+route[i].u8string()+"\t"+route[i+1].u8string()+"\r","wrong raw chain");
            auto expected=moves::LocalStamp(line.substr(0,24))+" [INFO] ip=127.0.0.1  Folder change [OLD] "+
                route[i].u8string()+" -> [NEW FOLDER] "+route[i+1].u8string();
            Require(ui.changes[i]==expected,"wrong log or timestamp");
        }
        Require(!std::getline(input,line),"unexpected extra records");
        Require(moves::Latest(dst.wstring(),key)==a.u8string(),"return not persisted");
        std::puts("PASS repeated sessions, 3 exact timestamped log entries and all physical steps in order");
        CloseHandle(history.h);history.h=INVALID_HANDLE_VALUE;
        auto x=base/"offline1",y=base/"offline2";
        auto offline=[&](const fs::path& dir){
            cfg.watchRootUtf16=dir.wstring();
            ClientEngine client(cfg,&ui);Require(client.Start(),"offline launch");
            Sleep(900);client.Stop();Require(client.LastDurableStopHealthy(),"offline WAL");
        };
        fs::rename(a,x);offline(x);offline(x);
        fs::rename(x,y);offline(y);
        fs::rename(y,a);fs::rename(base/"held.txt",a/"data.txt");writeData(a,"recovered");check(a,"recovered",6,a);check(a,"recovered",6,a);
        std::vector<fs::path> steps{a,x,y,a};
        for(size_t i=0;i<3;++i)
            Require(ui.changes[3+i].find("[OLD] "+steps[i].u8string()+" -> [NEW FOLDER] "+steps[i+1].u8string())!=std::string::npos,"wrong offline history");
        std::puts("PASS three moves across offline restarts, no duplicates after reconnect");
    }catch(std::exception& e){std::fprintf(stderr,"FAIL %s\n",e.what());return 2;}
    WSACleanup();
}
