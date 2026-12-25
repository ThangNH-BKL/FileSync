#include "Fixtures.h"
#include "SourceRootGuard.h"
#include "SourceMoves.h"
#include "../FileSyncManager/VolumeLookup.h"
#include "ReportTransport.h"


#include <atomic>
#include <set>

class Ui:public IUiCallbacks {
    std::mutex lock;
    std::vector<SourceNote> notes;
public:
    std::atomic<bool> rejected{false};
    void OnLog(LogLevel level,const std::string& line)override{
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

struct Gate:Ui{
    bool firstCommit;
    explicit Gate(bool after):firstCommit(after){}
    std::atomic<bool> hold{true},inside{false};
    void Pause(){
        if(!hold.load())return;
        inside=true;
        for(int n=0;n<1800&&hold.load();++n)Sleep(10);
        hold=false;
    }
    void OnFileDone(const std::string&,uint64_t)override{if(firstCommit)Pause();}
    void OnConnState(ConnStateUi s)override{if(!firstCommit&&s==ConnStateUi::Syncing)Pause();}
};
struct Release {Gate& g;~Release(){g.hold=false;}};
int main(){
    std::setvbuf(stdout,nullptr,_IONBF,0);
    WSADATA ws{};
    if(WSAStartup(MAKEWORD(2,2),&ws))return 1;
    try{
        std::wstring longTemp;
        Require(server_layout_binding::LongSpelling(fs::temp_directory_path().wstring(),longTemp),"long temp path");
        const auto base=fs::path(longTemp)/("fs-move-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
        Require(fs::create_directory(base),"temporary directory");
        const auto dst=base/"dst",a=base/"A",q=base/"Q",next=a/"B";
        fs::create_directory(dst);
        ServerEngine::Config sc;
        sc.port=FreePort();sc.token="test-"+std::to_string(GetTickCount64());
        sc.serverRootUtf16=dst.wstring();sc.extFilterSpec="*";
        sc.verificationOptionsFromDialog=true;sc.comparisonLogEnabled=true;sc.fastUnchangedEnabled=true;
        sc.sched.mode=SchedMode::Window;sc.sched.windowStartMin=sc.sched.windowEndMin=0;
        auto setup=[&](const fs::path& root,const std::string& key){
            fs::create_directories(root);
            ClientEngine::Config c;
            c.serverIp="127.0.0.1";c.port=sc.port;c.token=sc.token;
            c.watchRootUtf16=root.wstring();
            c.queueDirectory=(base/("wal"+key)).wstring();c.logDirectory=(base/("log"+key)).wstring();
            fs::create_directory(c.queueDirectory);fs::create_directory(c.logDirectory);
            c.durableQueue=true;
            return c;
        };
        const auto stamp=fs::file_time_type::clock::now()-std::chrono::minutes(7);
        auto put=[&](const fs::path& file,const std::string& data){Write(file,data);fs::last_write_time(file,stamp);};
        auto ca=setup(a,"A"),cq=setup(q,"Q");
        auto target=[&](const fs::path& root){
            std::wstring rel;Require(server_data_layout::DataRelative(ca.serverIp,root.wstring(),rel),"layout");return dst/rel;
        };
        const auto dest=target(a),other=target(q);
        put(a/"report.txt","ABCD");put(q/"ok.txt","Q");
        Ui ui;
        ServerEngine server(sc,&ui);Require(server.Start(),"server");

        ClientEngine b(cq,&ui);Require(b.Start(),"second worker");
        Until([&]{return EqualBytes(other/"ok.txt","Q");},"Q initial");
        ca.stableWatchRoot=ca.watchRootUtf16;ca.managedFolderId=Fingerprint(a);
        ca.sourceId=std::string(64,'A');put(a/".FileSyncIdentity",ca.sourceId);
        put(a/"queued.txt","queue");put(a/"removed.txt","old");
        std::string key;
        auto online=[&]{
            for(auto& entry:server.ClientListDetails())
                if(entry.watchRoot==a.u8string()){key=entry.hostKey;return true;}
            return false;
        };
        auto status=[&]{
            for(auto& entry:server.ClientListDetails())if(entry.hostKey==key)return entry;
            return ClientConnectionInfo{};
        };
        auto moved=base/L"Source Đã chuyển";
        {
            Gate gate(true);ClientEngine one(ca,&gate);Release release{gate};
            Require(one.Start(),"managed start");
            Until([&]{return gate.inside.load()&&online()&&one.IsWatcherMonitoring();},"first commit");
            const auto t=Clock::now();
            fs::rename(a,moved);fs::create_directory(a);
            put(a/"wrong.txt","impostor");put(a/"report.txt","wrong contents");
            Until([&]{return !online();},"moved worker did not release session",8);
            const auto delay=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-t).count();
            Require(gate.hold.load(),"network worker was not held");
            gate.hold=false;
            put(q/"alive.txt","alive");
            Until([&]{return EqualBytes(other/"alive.txt","alive");},"Q during pause");
            Require(!online()&&!fs::exists(dest/"wrong.txt")&&!EqualBytes(dest/"report.txt","wrong contents"),"wrong directory");
            one.Stop();Require(one.LastDurableStopHealthy(),"WAL");
            std::printf("PASS live rename stopped only A in %lld ms while network worker busy, Q transferred\n",(long long)delay);
        }
        ca.watchRootUtf16=filesync_manager::LocateDirectory(ca.watchRootUtf16,ca.managedFolderId);
        Require(fs::equivalent(ca.watchRootUtf16,moved),"NTFS lookup");
        put(moved/".FileSyncIdentity",std::string(64,'C'));
        {
            auto wrong=ca;std::atomic<bool> rejected{false},ready{false};
            wrong.reportProblem=[&](const auto& code,const auto&,const auto&,auto,auto){if(code=="ROOT_REPLACED")rejected=true;};
            wrong.publishReady=[&]{ready=true;return true;};
            ClientEngine invalid(wrong,&ui);Require(invalid.Start(),"invalid marker launch");
            Until([&]{return rejected.load();},"mismatched marker");
            invalid.Stop();Require(!ready.load()&&!online()&&moves::Latest(dst.wstring(),key).empty(),"false new path");
            std::puts("PASS mismatched source marker rejected before reporting NEW or entering queue");
        }
        put(moved/".FileSyncIdentity",ca.sourceId);
        fs::rename(moved/"removed.txt",base/"held.txt");
        put(moved/"report.txt","changed");
        for(int i=0;i<4;i++)put(moved/("new"+std::to_string(i)+".txt"),std::to_string(i));
        {
            Gate gate(false);ClientEngine rebound(ca,&gate);Release release{gate};
            Require(rebound.Start(),"new source");
            Until([&]{return gate.inside.load()&&online()&&status().relocatedRoot==moved.u8string();},"waiting for inventory",10);
            auto pending=status();
            Require(pending.files.loading&&!pending.files.known&&!pending.files.total&&
                !fs::exists(dest/"new0.txt")&&!EqualBytes(dest/"report.txt","changed"),"published or copied too soon");
            put(q/"another.txt","still active");
            Until([&]{return EqualBytes(other/"another.txt","still active");},"Q during recount");
            std::puts("PASS no stale totals or transfer before TREE_END, second source still active");
            gate.hold=false;
            Until([&]{auto e=status();return e.syncState==HostSyncState::Done&&e.files.known&&!e.files.partial&&
                e.files.total==6&&e.files.copied==6;},"new inventory total");
            Verify(dest/"report.txt","changed");Verify(dest/"queued.txt","queue");
            for(int i=0;i<4;i++)Verify(dest/("new"+std::to_string(i)+".txt"),std::to_string(i));
            Require(!fs::exists(dest/"wrong.txt")&&moves::Latest(dst.wstring(),key)==moved.u8string(),"wrong source history");
            rebound.Stop();Require(rebound.LastDurableStopHealthy(),"WAL after move");
            std::puts("PASS same binding, full replacement inventory 6/6, all bytes verified");
        }
        b.Stop();server.Stop();
    }catch(const std::exception& e){std::fprintf(stderr,"FAIL %s\n",e.what());return 2;}
    WSACleanup();return 0;
}
