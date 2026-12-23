#include "../../Common/SourceRetryPolicy.h"
#include <cstdlib>
#include <iostream>
#include <string_view>
#ifdef _WIN32
#include "../../Common/SourceRootGuard.h"
#include <filesystem>
#endif
using namespace fsyn::source_retry;
using namespace std::chrono_literals;
static int checks=0;
void check(bool ok,int line){
    ++checks;
    if(!ok){std::cerr<<"Failed at line "<<line<<"\n";std::exit(2);}
}
#define VERIFY_TEST(x) check((x),__LINE__)
int main(){
    Policy p, peer;
    const Policy::Clock::time_point zero{};
    const Issue folder{"ACCESS_DENIED","D:\\Plant\\Line 3",5};
    for(int i=1;i<=6;++i){
        const auto result=p.Fail(folder,zero+60s*i);
        VERIFY_TEST(result.attempts==uint32_t(i));
        VERIFY_TEST(result.pause==(i>=5));
        VERIFY_TEST(result.report==(i==1 || i==3 || i>=5));
        VERIFY_TEST(std::string_view(result.action)==(i>=5?"AUTO PAUSED":"RETRYING"));
        VERIFY_TEST(!peer.Paused());
    }
    VERIFY_TEST(Policy::RecheckMs==60000);
    VERIFY_TEST(p.Fail(Issue{"ACCESS_DENIED","D:\\Plant\\Line 4",5},zero+420s).attempts==1);
    VERIFY_TEST(!p.Paused());
    p.Reset();
    for(int i=0;i<5;++i)VERIFY_TEST(!p.Fail(folder,zero+76s*i).pause);
    VERIFY_TEST(p.Fail(folder,zero+305s).pause);
    p.Reset();
    VERIFY_TEST(!p.Paused() && p.Fail(folder).attempts==1);
    for(const auto& error:{"ROOT_MISSING","ROOT_INVALID","ROOT_REPLACED","DUPLICATE_SOURCE","PATH_OVERLAP"}){
        for(int i=0;i<5;++i)p.Fail({error,"X"},zero+30s*i);
        VERIFY_TEST(p.Paused());
    }
    for(const auto& error:{"CONNECT_ERROR","TRANSFER_ERROR","HOST_BUSY","SNAPSHOT_ERROR","SERVER_PAUSED","HANDSHAKE_ERROR"}){
        for(int i=0;i<12;++i){
            const auto result=p.Fail({error,"X"},zero+2s*i);
            VERIFY_TEST(!result.pause && result.attempts==uint32_t(i+1));
        }
    }
    VERIFY_TEST(Handshake("auth failed").code=="AUTH_FAILED");
    VERIFY_TEST(Handshake("server rejected handshake: LAYOUT: another HostKey owns overlapping Data/Metadata root").code=="PATH_OVERLAP");
    VERIFY_TEST(Handshake("server rejected handshake: LAYOUT: duplicate binding for the same WatchRoot").code=="DUPLICATE_SOURCE");
    VERIFY_TEST(Handshake("server rejected handshake: HostKey already has an active session; retry").code=="HOST_BUSY");
    VERIFY_TEST(Handshake("server rejected handshake: HostKey paused by Server operator").code=="SERVER_PAUSED");
    const auto bad=Handshake("server rejected handshake: HostKey paused by Server operator; SECRET");
    VERIFY_TEST(!bad.CanPause() && bad.detail.find("SECRET")==std::string::npos);
#ifdef _WIN32
    namespace fs=std::filesystem;
    const auto base=fs::temp_directory_path()/(L"fs-retry-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    VERIFY_TEST(fs::create_directory(base));
    const auto watch=base/L"watch";
    VERIFY_TEST(ProbeDirectory(watch.wstring(),{})!=ERROR_SUCCESS);
    VERIFY_TEST(fs::create_directory(watch));
    const auto h=CreateFileW(watch.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
        nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,nullptr);
    BY_HANDLE_FILE_INFORMATION info{};
    VERIFY_TEST(h!=INVALID_HANDLE_VALUE && GetFileInformationByHandle(h,&info));
    CloseHandle(h);
    const auto id=FolderId(info);
    VERIFY_TEST(id.size()==40 && ProbeDirectory(watch.wstring(),id)==ERROR_SUCCESS);
    const auto moved=base/L"moved";
    fs::rename(watch,moved);
    VERIFY_TEST(ProbeDirectory(watch.wstring(),id)!=ERROR_SUCCESS);
    VERIFY_TEST(ProbeDirectory(moved.wstring(),id)==ERROR_SUCCESS);
    VERIFY_TEST(fs::create_directory(watch));
    VERIFY_TEST(ProbeDirectory(watch.wstring(),id)==ERROR_FILE_INVALID);
    VERIFY_TEST(fs::remove(watch) && fs::remove(moved) && fs::remove(base));
#endif
    std::cout<<"PASS "<<checks<<" source retry, warning thresholds, recovery, identity, isolation checks\n";
}
