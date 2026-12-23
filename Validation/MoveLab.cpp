#include "Fixtures.h"
#include "SourceRootGuard.h"
#include "../FileSyncManager/VolumeLookup.h"
#include "ReportTransport.h"


#include <atomic>
#include <set>

class Ui final:public IUiCallbacks {
    std::mutex lock;
    std::vector<SourceNote> notes;
public:
    void OnLog(LogLevel level,const std::string& line)override{
        if(level==LogLevel::Error)std::fprintf(stderr,"log %s\n",line.c_str());
    }
    void OnConnState(ConnStateUi)override{}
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
        ca.stableWatchRoot=a.wstring();ca.managedFolderId=Fingerprint(a);
        ca.sourceId=std::string(64,'A');put(a/".FileSyncIdentity",ca.sourceId);
        fs::rename(a,base/"stage");
        fs::create_directory(a);fs::rename(base/"stage",next);
        Require(Fingerprint(next)==ca.managedFolderId && Fingerprint(a)!=ca.managedFolderId,"directory replacement");
        put(a/"wrong.txt","wrong");put(next/"report.txt","WXYZ");put(next/"new.txt","after");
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
        std::atomic<int> ready{0};ca.publishReady=[&]{++ready;return true;};
        {
            ClientEngine moved(ca,&ui);Require(moved.Start(),"restart relocated worker");
            Until([&]{return EqualBytes(dest/"report.txt","WXYZ")&&EqualBytes(dest/"new.txt","after");},"missing relocated data");
            Require(ready==1 && Dirs(ca.queueDirectory)==wal,"ready or WAL key changed");
            Require(!fs::exists(dest/".FileSyncIdentity") && !fs::exists(dest/"wrong.txt")&&!fs::exists(dest/"B"/"report.txt"),"wrong root");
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
            ServerEngine s2(sc,&ui);Require(s2.Start(),"server restart");
            ClientEngine again(ca,&ui);Require(again.Start(),"client restart");
            Until([&]{return EqualBytes(dest/"offline.txt","offline");},"offline file");
            again.Stop();s2.Stop();
            Verify(dest/"report.txt","WXYZ");Verify(dest/"new.txt","after");Verify(other/"second.txt","still alive");
            Require(Dirs(ca.queueDirectory)==wal && !fs::exists(dest/".FileSyncIdentity"),"restarted WAL/marker");
        }
        std::puts("PASS same-volume lookup twice, Unicode new parent, both endpoints restarted and offline data reconciled");
    }catch(const std::exception& e){std::fprintf(stderr,"FAIL %s\n",e.what());return 2;}
    WSACleanup();return 0;
}
