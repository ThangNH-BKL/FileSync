// Execute the complete production EnableManager.inl transaction using a fake
// worker, SCM, registry, clock and filesystem. Real NTFS tests run separately.
namespace activation {
using filesync_manager::Text;
using filesync_manager::Problem;
using filesync_manager::Check;
using filesync_manager::Win;
using filesync_manager::Require;
using filesync_manager::Equal;
using filesync_manager::Get;
using filesync_manager::Number;
using filesync_manager::Set;
using filesync_manager::SetNum;
using filesync_manager::Flush;
using filesync_manager::Service;
using filesync_manager::ServiceKey;
using filesync_manager::prefix;
using filesync_manager::managerName;
using filesync_manager::HostCommand;
using filesync_manager::OpenManager;
namespace fs=std::filesystem;
const Text fixtureSource(64,L'A'),path=L"C:\\NEWMODEL\\Test",tag(40,L'1'),hash(64,L'B');
HKEY fixtureKey=(HKEY)(size_t)0x301,d=(HKEY)(size_t)0x302;
Service OpenServiceByName(const Text&,DWORD){return Service(fake::service,fake::Close);}
struct Registry {
    HKEY key;
    Registry(HKEY h,decltype(&RegCloseKey)):key(h){}
    HKEY get()const{return key;}
};
Registry Key(const Text&,bool){return {d,RegCloseKey};}
struct Handle{void reset(HANDLE){} explicit operator bool()const{return true;}};
struct State {
    bool manual=false,overlap=false,denied=false,ready=true,hostFailure=false;
    bool restartFailed=false,failMarker=false,stopFailure=false,manualAfterStop=false;
    DWORD pid=12;
    unsigned stop=0,start=0,host=0;
    Text marker;
    ULONGLONG clock=0;
} fixtureState;
struct ScmConfig{
    Text image=L"worker",account=L"LocalService",display;
    DWORD type=SERVICE_WIN32_OWN_PROCESS,startup=SERVICE_AUTO_START;
    explicit ScmConfig(SC_HANDLE){}
};
struct Worker {
    Text id=fixtureSource,path=activation::path,expectedHash,folderId;
    struct Scm{SC_HANDLE get()const{return fake::service;}} scm;
    Registry key{fixtureKey,RegCloseKey};
    ScmConfig config{fake::service};
    bool enabled=false,byId=false,folderMode=false;
    Worker(const Text& name,bool){
        TEST(name==id);
        enabled=Number(fixtureKey,L"ManagerEnabled")==1;byId=Number(fixtureKey,L"ManagerById")==1;
        folderId=Get(fixtureKey,L"ManagerFolderId",false);expectedHash=Get(fixtureKey,L"ManagerHash",false);
    }
    bool Disabled()const{return fixtureState.manual;}
    void Validate()const{}
    Text Exe(const Text&)const{return L"worker";}
    bool Ready(DWORD pid)const{return fixtureState.ready&&pid&&pid==fixtureState.pid;}
};
Text ReadIdentity(const Text&){return fixtureState.marker;}
void EnrollIdentity(const Text&,const Text& id,Text* created){
    if(fixtureState.marker.empty()){*created=L"new";fixtureState.marker=id;}
    if(fixtureState.failMarker)throw Problem{ERROR_WRITE_FAULT,L"marker"};
}
void DeleteCreatedIdentity(const Text&,const Text& created){TEST(created==L"new");fixtureState.marker.clear();}
Text Normalize(const Text& p){return p;}
Text LocateDirectory(const Text& p,const Text&){return p;}
void CheckOverlap(const Text&,const Text&){Require(!fixtureState.overlap,L"overlap",ERROR_ALREADY_EXISTS);}
struct Pinned{
    Text Source(const Text&,bool){return tag;}
    Text TrustedImage(const Text&,bool){Require(!fixtureState.denied,L"bad owner",ERROR_ACCESS_DENIED);return hash;}
    void CheckMarkerAccess(const Text&){}
};
Text InstalledControl(){return L"control";}
bool IsControllerV2(const Text&){return true;}
bool SupportsSourceCheck(const Text&){return true;}
template<class T> void EnsureHostAt(const Text&){++fixtureState.host;Require(!fixtureState.hostFailure,L"host",ERROR_SERVICE_DISABLED);}
SERVICE_STATUS_PROCESS Status(SC_HANDLE){
    SERVICE_STATUS_PROCESS st{};st.dwProcessId=fixtureState.pid;
    st.dwCurrentState=fixtureState.pid?SERVICE_RUNNING:SERVICE_STOPPED;return st;
}
BOOL DrainWorker(SC_HANDLE,DWORD command,SERVICE_STATUS*){
    TEST(command==SERVICE_CONTROL_STOP&&fixtureState.pid);
    if(fixtureState.stopFailure){SetLastError(ERROR_ACCESS_DENIED);return FALSE;}
    ++fixtureState.stop;fixtureState.pid=0;return TRUE;
}
void WaitStopped(SC_HANDLE){TEST(!fixtureState.pid);if(fixtureState.manualAfterStop)fixtureState.manual=true;}
void Stop(SC_HANDLE){TEST(fixtureState.pid!=0);++fixtureState.stop;fixtureState.pid=0;}
BOOL StartWorker(SC_HANDLE,DWORD,LPCWSTR*){
    TEST(!fixtureState.pid&&!fixtureState.manual);++fixtureState.start;
    if(fixtureState.restartFailed&&fixtureState.start==1){SetLastError(ERROR_SERVICE_REQUEST_TIMEOUT);return FALSE;}
    fixtureState.pid=100+fixtureState.start;return TRUE;
}
#undef StartServiceW
#define StartServiceW StartWorker
#define ControlService DrainWorker
#define GetTickCount64() fixtureState.clock
#define Sleep(n) (fixtureState.clock+=15000)
#define IsUserAnAdmin() TRUE
#define CreateMutexW(a,b,c) nullptr
#include "EnableManager.inl"
#undef CreateMutexW
#undef IsUserAnAdmin
#undef GetTickCount64
#undef Sleep
#undef ControlService
#undef StartServiceW
void Reset(){
    fixtureState={};fake::s={};fake::values.clear();fake::failWrite=-1;
    Set(fixtureKey,L"WatchRoot",path);Set(d,L"WatchRoot",path);SetNum(fixtureKey,L"Published",1);
    Set(fixtureKey,L"Token",L"dummy");Set(fixtureKey,L"QueueDirectory",L"same WAL");SetNum(fixtureKey,L"Port",9797);
}
void Verify(){
    TEST(Get(fixtureKey,L"WatchRoot")==path&&Get(d,L"WatchRoot")==path&&Get(fixtureKey,L"QueueDirectory")==L"same WAL");
    TEST(Get(fixtureKey,L"Token")==L"dummy"&&Number(fixtureKey,L"Port")==9797&&Number(fixtureKey,L"Published")==1);
    TEST(!Number(fixtureKey,L"ManagerPending")&&!Number(fixtureKey,L"ManagerEnableUndo"));
}
void Test(){
    Text result;
    Reset();auto before=fake::values;
    TEST(!CheckSource(fixtureSource,result));TEST(fake::values==before&&!fixtureState.stop&&!fixtureState.start&&!fixtureState.host&&fixtureState.marker.empty());
    TEST(!EnableForSource(fixtureSource,result));TEST(fixtureState.host==1&&fixtureState.stop==1&&fixtureState.start==1&&fixtureState.marker==fixtureSource);
    TEST(Number(d,L"ManagerById")==1&&Number(fixtureKey,L"ManagerEnabled")==1&&Get(fixtureKey,L"StableWatchRoot")==path);
    TEST(!EnableForSource(fixtureSource,result));TEST(fixtureState.stop==1&&fixtureState.start==1);Verify();
    Reset();fixtureState.pid=0;
    TEST(!EnableNewSource(fixtureSource,result));TEST(fixtureState.stop==0&&fixtureState.start==0&&!fixtureState.pid);
    fixtureState.pid=22;TEST(!ConfirmNewSource(fixtureSource,result));fixtureState.ready=false;
    TEST(ConfirmNewSource(fixtureSource,result)==ERROR_TIMEOUT);Verify();
    Reset();fixtureState.manual=true;fixtureState.pid=0;
    TEST(!EnableForSource(fixtureSource,result));TEST(!fixtureState.stop&&!fixtureState.start&&fixtureState.manual);Verify();
    Reset();fixtureState.manual=true;
    TEST(!EnableForSource(fixtureSource,result));TEST(fixtureState.stop==1&&!fixtureState.start&&fixtureState.manual);Verify();
    Reset();fixtureState.overlap=true;
    TEST(EnableForSource(fixtureSource,result)==ERROR_ALREADY_EXISTS);TEST(!fixtureState.host&&!fixtureState.stop);Verify();
    Reset();fixtureState.denied=true;
    TEST(EnableForSource(fixtureSource,result)==ERROR_ACCESS_DENIED);TEST(!fixtureState.host&&!fixtureState.stop);Verify();
    Reset();fixtureState.marker=Text(64,L'C');
    TEST(EnableForSource(fixtureSource,result)==ERROR_DUP_NAME);TEST(!fixtureState.host&&!fixtureState.stop);Verify();
    Reset();fixtureState.hostFailure=true;
    TEST(EnableForSource(fixtureSource,result)==ERROR_SERVICE_DISABLED);TEST(!fixtureState.stop&&fake::values==before);
    Reset();fixtureState.stopFailure=true;
    TEST(EnableForSource(fixtureSource,result)==ERROR_ACCESS_DENIED);TEST(!fixtureState.stop&&!fixtureState.start);Verify();
    Reset();fixtureState.failMarker=true;
    TEST(EnableForSource(fixtureSource,result)==ERROR_WRITE_FAULT);TEST(fixtureState.marker.empty()&&fixtureState.start==1);Verify();
    Reset();fixtureState.restartFailed=true;
    TEST(EnableForSource(fixtureSource,result)==ERROR_SERVICE_REQUEST_TIMEOUT);
    TEST(fixtureState.start==2&&fixtureState.stop==1&&fixtureState.pid&&fixtureState.marker.empty()&&!Number(fixtureKey,L"ManagerEnabled"));Verify();
    Reset();fixtureState.ready=false;fixtureState.marker=fixtureSource;
    TEST(EnableForSource(fixtureSource,result)==ERROR_TIMEOUT);
    TEST(fixtureState.stop==2&&fixtureState.start==2&&fixtureState.marker==fixtureSource&&!Number(fixtureKey,L"ManagerEnabled"));Verify();
    Reset();fixtureState.manualAfterStop=true;
    TEST(EnableForSource(fixtureSource,result)==ERROR_BUSY);TEST(!fixtureState.start&&fixtureState.manual&&!fixtureState.pid);Verify();
    Reset();fixtureState.pid=0;
    EnableBackup backup{fixtureKey,d};backup.Save();backup.Begin();
    SetNum(fixtureKey,L"ManagerEnabled",1);SetNum(d,L"ManagerById",1);
    Set(fixtureKey,L"StableWatchRoot",L"interrupted");
    TEST(CheckSource(fixtureSource,result)==ERROR_BUSY);TEST(Number(fixtureKey,L"ManagerPending")==1);
    RepairEnable(fixtureKey,fixtureSource);
    TEST(!Number(fixtureKey,L"ManagerEnabled")&&!Number(d,L"ManagerById")&&Get(fixtureKey,L"StableWatchRoot",false).empty());
    TEST(!fixtureState.start&&!fixtureState.stop);Verify();
    Reset();fixtureState.pid=0;backup.Save();backup.Begin();
    SetNum(fixtureKey,L"ManagerEnabled",1);SetNum(d,L"ManagerById",1);backup.Publish();
    RepairEnable(fixtureKey,fixtureSource);
    TEST(Number(fixtureKey,L"ManagerEnabled")==1&&Number(d,L"ManagerById")==1);
    TEST(!fixtureState.start&&!fixtureState.stop);Verify();
    Reset();
}
}
