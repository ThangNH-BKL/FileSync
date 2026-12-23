// Isolated directory, no registered service. Exercises actual overlapped
// ReadDirectoryChangesW while replacement and original directories coexist.
#include "framework.h"
#include "Watcher.h"
#include "SourceRootGuard.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <mutex>
#include <stdexcept>
namespace fs=std::filesystem;
using namespace fsyn;
using namespace std::chrono_literals;
static void require(bool ok,const char* what){if(!ok)throw std::runtime_error(what);}
template<class F> static bool waitFor(F condition){
    auto until=std::chrono::steady_clock::now()+8s;
    while(!condition() && std::chrono::steady_clock::now()<until)std::this_thread::sleep_for(30ms);
    return condition();
}
int main()try{
    auto dir=fs::temp_directory_path()/(L"watchtest"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    require(fs::create_directory(dir),"fixture");
    const auto watch=dir/L"watch", moved=dir/L"moved",other=dir/L"other";
    require(fs::create_directory(moved),"source");
    const auto h=CreateFileW(moved.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,
                              OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,nullptr);
    BY_HANDLE_FILE_INFORMATION info{};
    require(h!=INVALID_HANDLE_VALUE && GetFileInformationByHandle(h,&info),"identity");
    CloseHandle(h);
    require(fs::create_directory(watch),"initial replacement");
    std::mutex mutex;
    std::set<std::string> paths;
    std::atomic<unsigned> recovery{0};
    auto has=[&](const std::string& path){std::lock_guard<std::mutex> guard(mutex);return paths.count(path)!=0;};
    Watcher watcher(watch.wstring(),[&](const FileEventMsg& m){
        std::lock_guard<std::mutex> guard(mutex);paths.insert(m.relPath);
    },nullptr,[&]{++recovery;},source_retry::FolderId(info));
    require(watcher.Start(),"start");
    std::this_thread::sleep_for(1200ms);
    require(!watcher.IsMonitoring() && !recovery,"armed on wrong initial folder");
    {std::ofstream(watch/L"wrong.txt")<<"ignored";}
    fs::rename(watch,other);
    fs::rename(moved,watch);
    require(waitFor([&]{return watcher.IsMonitoring() && recovery.load()>=1;}),"restored original");
    {std::ofstream(watch/L"first.txt")<<"live original";}
    require(waitFor([&]{return has("first.txt");}),"lost initial event");
    const auto old=recovery.load();
    fs::rename(watch,moved);
    fs::rename(other,watch);
    {std::ofstream(watch/L"wrong2.txt")<<"replacement";}
    require(waitFor([&]{return !watcher.IsMonitoring();}),"stale open handle");
    {std::ofstream(moved/L"gap.txt")<<"during gap";}
    fs::rename(watch,other);
    fs::rename(moved,watch);
    require(waitFor([&]{return watcher.IsMonitoring() && recovery.load()>old;}),"no full recovery requested");
    {std::ofstream(watch/L"last.txt")<<"after restore";}
    require(waitFor([&]{return has("last.txt");}),"lost event after re-arm");
    watcher.Stop();
    require(!has("wrong.txt")&&!has("wrong2.txt"),"crossed root IDs");
    std::cout<<"PASS managed startup replacement, two re-arms, rename during active overlapped I/O and live events after restore\n";
    return 0;
} catch(const std::exception& e){std::cerr<<"FAIL "<<e.what()<<"\n"; return 2;}
