// No Windows services or registry writes. Replace the service functions
// used by the production installer before compiling its translation unit.
#include <winsock2.h>
#include <windows.h>
#include <string>
#include <cstdio>
#include <stdexcept>
#include <map>
#include <vector>
namespace fake {
using Text=std::wstring;
struct State{
    Text cmd,account=L"LocalSystem",display=L"FileSync Manager";
    DWORD start=SERVICE_AUTO_START,status=SERVICE_STOPPED,type=SERVICE_WIN32_OWN_PROCESS;
    bool failStart=false,deny=false;
    int created=0,started=0,changed=0,deleted=0;
} s;
int tests=0;
void check(bool value,int line){++tests;if(!value)throw std::runtime_error("line "+std::to_string(line));}
#define TEST(e) fake::check(!!(e),__LINE__)
SC_HANDLE service=(SC_HANDLE)(size_t)0x101,scm=(SC_HANDLE)(size_t)0x102;
SC_HANDLE Open(LPCWSTR,LPCWSTR,DWORD){return scm;}
SC_HANDLE Find(SC_HANDLE h,LPCWSTR name,DWORD){
    TEST(h==scm && Text(name)==L"FileSyncManager");
    if(s.deny||s.cmd.empty()){SetLastError(s.deny?ERROR_ACCESS_DENIED:ERROR_SERVICE_DOES_NOT_EXIST);return nullptr;}
    return service;
}
BOOL Close(SC_HANDLE){return TRUE;}
SC_HANDLE Create(SC_HANDLE h,LPCWSTR name,LPCWSTR display,DWORD,DWORD type,DWORD start,DWORD,LPCWSTR command,
    LPCWSTR,LPDWORD,LPCWSTR,LPCWSTR account,LPCWSTR){
    TEST(h==scm && Text(name)==L"FileSyncManager" && s.cmd.empty());
    TEST(type==SERVICE_WIN32_OWN_PROCESS && start==SERVICE_AUTO_START);
    TEST(Text(account)==L"LocalSystem" && Text(display)==s.display);
    s.cmd=command;++s.created;return service;
}
BOOL Config(SC_HANDLE h,LPQUERY_SERVICE_CONFIGW c,DWORD len,LPDWORD n){
    TEST(h==service);*n=sizeof(*c);
    if(len<*n){SetLastError(ERROR_INSUFFICIENT_BUFFER);return FALSE;}
    c->lpDisplayName=s.display.data();c->lpServiceStartName=s.account.data();
    c->lpBinaryPathName=s.cmd.data();c->dwServiceType=s.type;c->dwStartType=s.start;return TRUE;
}
BOOL Status(SC_HANDLE h,SC_STATUS_TYPE,LPBYTE b,DWORD len,LPDWORD n){
    TEST(h==service && len>=sizeof(SERVICE_STATUS_PROCESS));
    *n=sizeof(SERVICE_STATUS_PROCESS);
    reinterpret_cast<SERVICE_STATUS_PROCESS*>(b)->dwCurrentState=s.status;
    return TRUE;
}
BOOL Describe(SC_HANDLE h,DWORD k,LPVOID){TEST(h==service&&k==SERVICE_CONFIG_DESCRIPTION);return TRUE;}
BOOL Start(SC_HANDLE h,DWORD,LPCWSTR*){
    TEST(h==service && s.status==SERVICE_STOPPED);++s.started;
    if(s.failStart){SetLastError(ERROR_SERVICE_REQUEST_TIMEOUT);return FALSE;}
    s.status=SERVICE_RUNNING;return TRUE;
}
BOOL Change(SC_HANDLE h,DWORD type,DWORD start,DWORD,LPCWSTR line,LPCWSTR,LPDWORD,LPCWSTR,LPCWSTR,LPCWSTR,LPCWSTR){
    TEST(h==service && type==SERVICE_NO_CHANGE && start==SERVICE_NO_CHANGE);
    ++s.changed;s.cmd=line;return TRUE;
}
BOOL Delete(SC_HANDLE h){TEST(h==service);++s.deleted;s.cmd.clear();return TRUE;}
struct Pin{void TrustedImage(const Text&,bool){}};
struct Value{
    DWORD type;
    std::vector<BYTE> data;
    bool operator==(const Value& rhs)const{return type==rhs.type&&data==rhs.data;}
};
using Values=std::map<std::pair<HKEY,Text>,Value>;
Values values;
int failWrite=-1;
LONG Put(HKEY k,LPCWSTR name,DWORD,DWORD type,const BYTE* data,DWORD bytes){
    if(failWrite>=0&&failWrite--==0)return ERROR_WRITE_FAULT;
    values[{k,name}]={type,{data,data+bytes}};return ERROR_SUCCESS;
}
LONG Query(HKEY k,LPCWSTR name,DWORD*,DWORD* type,BYTE* data,DWORD* bytes){
    auto it=values.find({k,name});if(it==values.end())return ERROR_FILE_NOT_FOUND;
    const auto& v=it->second;if(type)*type=v.type;
    if(data&&*bytes<v.data.size())return ERROR_MORE_DATA;
    *bytes=DWORD(v.data.size());if(data)memcpy(data,v.data.data(),*bytes);
    return ERROR_SUCCESS;
}
LONG Read(HKEY k,LPCWSTR,LPCWSTR name,DWORD,DWORD* type,void* data,DWORD* bytes){
    return Query(k,name,nullptr,type,static_cast<BYTE*>(data),bytes);
}
LONG Erase(HKEY k,LPCWSTR name){return values.erase({k,name})?ERROR_SUCCESS:ERROR_FILE_NOT_FOUND;}
LONG FlushKey(HKEY){return ERROR_SUCCESS;}
}
#define RegSetValueExW fake::Put
#define RegQueryValueExW fake::Query
#define RegGetValueW fake::Read
#define RegDeleteValueW fake::Erase
#define RegFlushKey fake::FlushKey
#define OpenSCManagerW fake::Open
#define OpenServiceW fake::Find
#define CloseServiceHandle fake::Close
#define CreateServiceW fake::Create
#define QueryServiceConfigW fake::Config
#define QueryServiceStatusEx fake::Status
#define ChangeServiceConfig2W fake::Describe
#define StartServiceW fake::Start
#define ChangeServiceConfigW fake::Change
#define DeleteService fake::Delete
#define FILESYNC_EMBEDDED_MANAGER
#include "Manager.cpp"
#include "EnableTests.inl"
#include "ActivationTests.inl"
int wmain(int argc,wchar_t** argv){
    using namespace filesync_manager;
    using fake::s;
    try{
        TEST(argc==4);
        const Text old=L"\"C:\\Program Files\\FileSyncManager\\FileSyncManager.exe\" --service";
        auto expect=[](auto fn,DWORD code){try{fn();}catch(const Problem& e){TEST(e.code==code);return;}TEST(false);};
        TEST(HostCommand(InstalledControl()).find(L"\\FileSyncClient\\FileClientControl.exe\" --filesync-manager-service")!=Text::npos);
        TEST(!IsControllerV2(argv[3]));
        TEST(!SupportsSourceCheck(argv[3]));
        ExerciseEnable();
        activation::Test();
        for(int i=1;i<=2;++i){
            const Text image=argv[i];
            auto run=[&]{EnsureHostAt<fake::Pin>(image);};
            TEST(IsControllerV2(image));
            TEST(SupportsSourceCheck(image));
            fake::Pin probe;
            s={};TEST(ProbeHost(probe,image)==L"not installed");
            TEST(!s.started&&!s.created&&!s.changed&&!s.deleted);
            s.cmd=HostCommand(image);TEST(ProbeHost(probe,image)==L"Stopped");
            s.status=SERVICE_RUNNING;TEST(ProbeHost(probe,image)==L"Running");
            s.start=SERVICE_DISABLED;expect([&]{ProbeHost(probe,image);},ERROR_SERVICE_DISABLED);
            s={};s.cmd=old;TEST(ProbeHost(probe,image)==L"legacy, stopped");
            s.status=SERVICE_RUNNING;expect([&]{ProbeHost(probe,image);},ERROR_BUSY);
            TEST(!s.started&&!s.created&&!s.changed&&!s.deleted);
            s={};run();run();
            TEST(s.created==1 && s.started==1 && s.changed==0 && s.cmd==HostCommand(image));
            s.status=SERVICE_STOPPED;run();TEST(s.started==2 && s.created==1);
            s.start=SERVICE_DISABLED;expect(run,ERROR_SERVICE_DISABLED);TEST(s.started==2);
            s={};s.cmd=old;run();TEST(s.changed==1&&s.created==0&&s.started==1 && s.cmd==HostCommand(image));
            s={};s.cmd=old;s.status=SERVICE_RUNNING;expect(run,ERROR_BUSY);TEST(!s.changed&&!s.deleted);
            s={};s.cmd=old;s.failStart=true;expect(run,ERROR_SERVICE_REQUEST_TIMEOUT);TEST(s.cmd==old&&s.changed==2&&!s.deleted);
            s={};s.failStart=true;expect(run,ERROR_SERVICE_REQUEST_TIMEOUT);TEST(s.created==1&&s.deleted==1);
            s={};s.deny=true;expect(run,ERROR_ACCESS_DENIED);TEST(!s.created);
            s={};s.cmd=L"\"D:\\Other.exe\" --service";expect(run,ERROR_SERVICE_EXISTS);TEST(!s.started&&!s.changed);
            s={};s.cmd=old;s.account=L"LocalService";expect(run,ERROR_SERVICE_EXISTS);TEST(!s.changed);
        }
        std::printf("PASS %d checks: embedded EXE, read-only checks, mock SCM, activation, rollback, registry fault injection, migration, ACL, disabled state\n",fake::tests);
        return 0;
    }catch(const Problem& e){std::fwprintf(stderr,L"%ls (%lu)\n",e.message.c_str(),e.code);}
    catch(const std::exception& e){std::fprintf(stderr,"FAIL %s\n",e.what());}
    return 2;
}
