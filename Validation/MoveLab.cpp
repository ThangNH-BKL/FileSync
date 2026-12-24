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
int main(){
    std::setvbuf(stdout,nullptr,_IONBF,0);
    WSADATA ws{};
    if(WSAStartup(MAKEWORD(2,2),&ws))return 1;
    try{
        const auto base=fs::temp_directory_path()/("fs-move-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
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
        {
            ClientEngine old(ca,&ui);Require(old.Start(),"old worker");
            Until([&]{return EqualBytes(dest/"report.txt","ABCD")&&EqualBytes(other/"ok.txt","Q");},"initial sync");
            Until([&]{return ui.has("HEALTHY");},"no completed inventory note");
            old.Stop();Require(old.LastDurableStopHealthy(),"old WAL");
        }
        Until([&]{return server.ClientListDetails().size()==1;},"online after disconnect");
        const auto wal=Dirs(ca.queueDirectory);
        Require(!wal.empty(),"WAL not present");
        std::puts("PASS original registration and second source");
        // Keep the original queue's scope (server, port, old path), deliberately
        // fail authentication on A, and prove that real watcher records survive
        // a stop and a move. Q must keep transferring during the failure.
        uint64_t pendingBeforeMove=0;
        {
            auto denied=ca;denied.token+="invalid";
            Ui refused;
            ClientEngine blocked(denied,&refused);Require(blocked.Start(),"blocked source");
            Until([&]{return refused.rejected.load() && blocked.IsWatcherMonitoring();},"authentication failure and active watcher");
            for(int i=0;i<5;++i)put(a/("pending-"+std::to_string(i)+".txt"),"buffered-"+std::to_string(i));
            put(q/"live.txt","during rejection");
            Until([&]{return blocked.GetQueueStatus().wal>=5 && EqualBytes(other/"live.txt","during rejection");},"waiting WAL or Q stalled");
            pendingBeforeMove=blocked.GetQueueStatus().wal;
            Require(server.ClientListDetails().size()==1 && !fs::exists(dest/"pending-0.txt"),"denied source online or wrote data");
            blocked.Stop();Require(blocked.LastDurableStopHealthy(),"stop with pending WAL");
        }
        std::printf("PASS denied source queued %llu pending records, durable stop, Q transferred during rejection\n",static_cast<unsigned long long>(pendingBeforeMove));
        ca.stableWatchRoot=a.wstring();ca.managedFolderId=Fingerprint(a);
        ca.sourceId=std::string(64,'A');put(a/".FileSyncIdentity",ca.sourceId);
        fs::rename(a,base/"stage");
        fs::create_directory(a);fs::rename(base/"stage",next);
        Require(Fingerprint(next)==ca.managedFolderId && Fingerprint(a)!=ca.managedFolderId,"directory replacement");
        put(a/"wrong.txt","wrong");put(next/"report.txt","WXYZ");put(next/"new.txt","after");
        {
            // Simulate the old source config being read before relocation has
            // been committed. A fresh folder now occupies its registered path.
            std::atomic<bool> replaced{false},readyOnWrongRoot{false};
            auto stale=ca;
            stale.publishReady=[&]{readyOnWrongRoot=true;return true;};
            stale.reportProblem=[&](const std::string& code,const std::string&,const std::string&,uint32_t error,uint32_t){
                if(code=="ROOT_REPLACED" && error==ERROR_FILE_INVALID)replaced=true;
            };
            ClientEngine outdated(stale,&ui);Require(outdated.Start(),"stale registration");
            Until([&]{return replaced.load();},"stale path was not identified");
            outdated.Stop();
            Require(outdated.LastDurableStopHealthy() && !readyOnWrongRoot && server.ClientListDetails().size()==1 &&
                !fs::exists(dest/"wrong.txt") && EqualBytes(dest/"report.txt","ABCD"),"used wrong root");
            std::puts("PASS stale registration reported ROOT_REPLACED and withheld readiness, existing destination intact");
        }
        std::atomic<bool> stop{false};
        SourceNote n;n.sourceId=ca.sourceId;n.watchRoot=a.u8string();n.action="BLOCKED";n.code="FAKE_TEST";n.detail="test";
        auto send=[&](const std::string& token){return diagnostic::Send(ca.serverIp,sc.port,token,n,stop);};
        Require(!send(sc.token+"wrong"),"accepted bad token");
        n.code="PATH_MISSING";Require(send(sc.token),"report diagnostic");
        Until([&]{return ui.has(n.code);},"diagnostic not received");
        n.watchRoot=(base/"unregistered").u8string();n.code="EXE_MISSING";
        Require(send(sc.token),"unbound diagnostic");Until([&]{return ui.has(n.code);},"missing unbound note");
        Require(!ui.has("FAKE_TEST")&&!fs::exists(target(base/"unregistered")) && server.ClientListDetails().size()==1,"diagnostic side effect");
        std::puts("PASS diagnostic authentication and no online/data creation");
        {
            auto overlap=setup(next,"bad");ClientEngine conflict(overlap,&ui);Require(conflict.Start(),"conflicting worker");
            Until([&]{return ui.has("OVERLAP");},"no overlap rejection",10);
            Require(server.ClientListDetails().size()==1 && !fs::exists(dest/"B"/"report.txt"),"overlap online");
            conflict.Stop();
        }
        std::puts("PASS no false Online or writes on physical/logical overlap");
        ca.watchRootUtf16=filesync_manager::LocateDirectory(ca.watchRootUtf16,ca.managedFolderId);
        Require(fs::equivalent(ca.watchRootUtf16,next),"automatic NTFS path lookup");
        {
            // A successful inventory could mask a discarded WAL. Check replay
            // before authentication succeeds or any new changes are made.
            auto denied=ca;denied.token+="invalid";
            Ui refused;
            ClientEngine replay(denied,&refused);Require(replay.Start(),"relocated replay");
            Until([&]{return refused.rejected.load() && replay.GetQueueStatus().wal>=pendingBeforeMove;},"lost pending WAL on relocation");
            Require(Dirs(ca.queueDirectory)==wal && !fs::exists(dest/"pending-0.txt"),"relocated replay changed queue or sent");
            std::printf("PASS recovered %llu pending records under original WAL before successful authentication\n",static_cast<unsigned long long>(replay.GetQueueStatus().wal));
            replay.Stop();Require(replay.LastDurableStopHealthy(),"replay stop");
        }
        std::string binding;
        const auto firstMove=WideToUtf8(ca.watchRootUtf16);
        std::atomic<int> ready{0};ca.publishReady=[&]{++ready;return true;};
        {
            ClientEngine moved(ca,&ui);Require(moved.Start(),"restart relocated worker");
            Until([&]{return EqualBytes(dest/"report.txt","WXYZ")&&EqualBytes(dest/"new.txt","after");},"missing relocated data");
            Until([&]{
                for(const auto& info:server.ClientListDetails()){
                    if(info.relocatedRoot!=firstMove)continue;
                    binding=info.hostKey;
                    return info.files.known && !info.files.partial &&
                        info.files.total==7 && info.files.copied==7;
                }
                return false;
            },"relocated folder retained stale per-client file counts");
            Until([&]{
                for(int i=0;i<5;++i)if(!EqualBytes(dest/("pending-"+std::to_string(i)+".txt"),"buffered-"+std::to_string(i)))return false;
                const auto s=moved.GetQueueStatus();
                return s.wal==0 && s.walHealthy && !s.walRejected;
            },"pending WAL data missing or not acknowledged");
            Require(ready==1 && Dirs(ca.queueDirectory)==wal,"ready or WAL key changed");
            Require(!fs::exists(dest/".FileSyncIdentity") && !fs::exists(dest/"wrong.txt")&&!fs::exists(dest/"B"/"report.txt"),"wrong root");
            for(const auto& info:server.ClientListDetails())if(info.relocatedRoot==firstMove)binding=info.hostKey;
            Require(!binding.empty()&&moves::Latest(dst.wstring(),binding)==firstMove,"missing new path");
            moved.Stop();Require(moved.LastDurableStopHealthy(),"relocated WAL");
        }
        put(q/"second.txt","still alive");
        Until([&]{return EqualBytes(other/"second.txt","still alive");},"unrelated client blocked");
        b.Stop();server.Stop();
        std::puts("PASS A -> A\\B same WAL, original target, same timestamp edits, isolated Q");
        {
            const auto otherParent=base/"new-parent",newRoot=otherParent/L"Trạm số 2";
            fs::create_directory(otherParent);
            fs::rename(next,newRoot);
            fs::create_directory(next);
            put(next/"offline.txt","impostor");
            put(newRoot/"offline.txt","offline");
            ca.watchRootUtf16=filesync_manager::LocateDirectory(ca.watchRootUtf16,ca.managedFolderId);
            Require(fs::equivalent(ca.watchRootUtf16,newRoot),"second NTFS lookup after parent change");
            // Simulate a missing destination for a file whose WAL record was
            // acknowledged before relocation. Only a full scan can restore it.
            fs::rename(dest/"pending-3.txt",base/"removed-on-server.txt");
            ServerEngine s2(sc,&ui);Require(s2.Start(),"server restart");
            ClientEngine again(ca,&ui);Require(again.Start(),"client restart");
            Until([&]{return EqualBytes(dest/"offline.txt","offline");},"offline file");
            Until([&]{return EqualBytes(dest/"pending-3.txt","buffered-3");},"missing destination after move");
            std::puts("PASS full inventory after move repairs previously acknowledged missing destination");
            again.Stop();s2.Stop();
            std::string display,line;
            Require(moves::Observe(dst.wstring(),binding,WideToUtf8(a.wstring()),WideToUtf8(ca.watchRootUtf16),display,line)&&line.empty(),"duplicate after reconnect");
            moves::Log history;
            Require(history.Open(dst.wstring(),binding,false),"path log");
            LONGLONG pos=0;std::string page;
            Require(history.Read(history.size,page,pos)&&!pos&&std::count(page.begin(),page.end(),'\n')==2 &&
                page.find("\t"+WideToUtf8(a.wstring())+"\t"+firstMove+"\r\n")!=std::string::npos &&
                page.find("\t"+firstMove+"\t"+WideToUtf8(ca.watchRootUtf16)+"\r\n")!=std::string::npos,
                "history after restart");
            std::puts("PASS negotiated path history two moves, stable binding, no duplicates");
            Verify(dest/"report.txt","WXYZ");Verify(dest/"new.txt","after");Verify(other/"second.txt","still alive");
            for(int i=0;i<5;++i)Verify(dest/("pending-"+std::to_string(i)+".txt"),"buffered-"+std::to_string(i));
            Verify(other/"live.txt","during rejection");Verify(other/"ok.txt","Q");
            Verify(dest/"offline.txt","offline");
            Require(std::distance(fs::directory_iterator(dest),fs::directory_iterator{})==8,"unexpected duplicates or missing entries");
            std::puts("PASS all eight A files and three Q files byte-verified after restart, no duplicate A entries");
            Require(Dirs(ca.queueDirectory)==wal && !fs::exists(dest/".FileSyncIdentity"),"restarted WAL/marker");
        }
        std::puts("PASS same-volume lookup twice, Unicode new parent, both endpoints restarted and offline data reconciled");
    }catch(const std::exception& e){std::fprintf(stderr,"FAIL %s\n",e.what());return 2;}
    WSACleanup();return 0;
}
