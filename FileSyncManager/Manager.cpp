#include <winsock2.h>
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <shlobj.h>
#include <shellapi.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <memory>
#include <vector>
#include <map>
#include <string>
#include "../Common/ExeCopyWin.h"
#include "../Common/LogFolderPolicy.h"
#include "../FileClient/InstallationAcl.h"
#include "ManagerPolicy.h"
#include "VolumeLookup.h"
#include "ManagerHost.h"
#include "../Common/ManagerReport.h"

namespace filesync_manager {
namespace fs=std::filesystem;
namespace exe=fsyn::exe_copy;
using Handle=exe::Handle;
using Registry=std::unique_ptr<HKEY__,decltype(&RegCloseKey)>;
using Service=std::unique_ptr<SC_HANDLE__,decltype(&CloseServiceHandle)>;
using Local=std::unique_ptr<void,decltype(&LocalFree)>;
std::string AsciiId(const Text& id){
    Require(ValidId(id),L"Invalid service ID");
    std::string ascii;
    for(wchar_t c:id)ascii.push_back(static_cast<char>(c));
    return ascii;
}
constexpr wchar_t services[]=L"SYSTEM\\CurrentControlSet\\Services";
HANDLE done=nullptr;
bool reports=false;
bool Stopping(){return done && WaitForSingleObject(done,0)==WAIT_OBJECT_0;}
void StopReports(){if(reports){fsyn::StopManagerReports();reports=false;}}
Text Image(){
    wchar_t path[32768]{};
    DWORD n=GetModuleFileNameW(nullptr,path,32768);
    Require(n>0&&n<32768,L"Cannot read image path");
    return Text(path,n);
}
Text KnownFolder(REFKNOWNFOLDERID id){
    PWSTR p=nullptr;
    HRESULT hr=SHGetKnownFolderPath(id,KF_FLAG_DEFAULT,nullptr,&p);
    std::unique_ptr<wchar_t,decltype(&CoTaskMemFree)> release(p,CoTaskMemFree);
    Require(SUCCEEDED(hr)&&p,L"Cannot locate Windows directory");
    return p;
}
Text Normalize(const Text& path){
    auto p=exe::NormalizeRoot(path);
    Require(!p.empty()&&p.size()<MAX_PATH-32&&p.find(L'%')==Text::npos,L"Use a short absolute folder path on a local drive",ERROR_BAD_PATHNAME);
    return p;
}
bool Exists(const Text& path){
    if(GetFileAttributesW(path.c_str())!=INVALID_FILE_ATTRIBUTES)return true;
    DWORD error=GetLastError();
    if(!Missing(error))Check(error,L"Cannot check "+path);
    return false;
}
Text AccountName(PSID sid){
    if(!sid||!IsValidSid(sid))return L"(unknown SID)";
    LPWSTR value=nullptr;
    if(!ConvertSidToStringSidW(sid,&value))return L"(SID unavailable)";
    Local freeValue(value,LocalFree);
    wchar_t user[256]{},domain[256]{};
    DWORD u=static_cast<DWORD>(std::size(user)),d=static_cast<DWORD>(std::size(domain));
    SID_NAME_USE kind{};
    if(!LookupAccountSidW(nullptr,sid,user,&u,domain,&d,&kind))return value;
    return (domain[0]?Text(domain)+L"\\":Text())+user+L" / "+value;
}
Text ModificationRights(SE_OBJECT_TYPE type,DWORD rights){
    wchar_t mask[16]{};
    swprintf_s(mask,L"0x%08lX",rights);
    Text result=mask;
    const auto add=[&](DWORD bit,const wchar_t* name){if(rights&bit)result+=Text(L" ")+name;};
    add(DELETE,L"DELETE");add(WRITE_DAC,L"WRITE_DAC");add(WRITE_OWNER,L"WRITE_OWNER");
    if(type==SE_REGISTRY_KEY){
        add(KEY_SET_VALUE,L"KEY_SET_VALUE");add(KEY_CREATE_SUB_KEY,L"KEY_CREATE_SUB_KEY");
        add(KEY_CREATE_LINK,L"KEY_CREATE_LINK");
    }else{
        add(FILE_WRITE_DATA,L"WRITE_DATA/ADD_FILE");add(FILE_APPEND_DATA,L"APPEND_DATA/ADD_SUBDIRECTORY");
        add(FILE_WRITE_EA,L"WRITE_EA");add(FILE_WRITE_ATTRIBUTES,L"WRITE_ATTRIBUTES");
        add(FILE_DELETE_CHILD,L"DELETE_CHILD");
    }
    return result;
}
void CheckProtectedAccess(PSID owner,PACL acl,SE_OBJECT_TYPE type,DWORD rights,const Text& path){
    PSID installer=nullptr;
    Win(ConvertStringSidToSidW(L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464",&installer),L"TrustedInstaller SID not available");
    Local freeInstaller(installer,LocalFree);
    const auto trusted=[&](PSID sid){
        return IsWellKnownSid(sid,WinLocalSystemSid)||IsWellKnownSid(sid,WinBuiltinAdministratorsSid)||EqualSid(sid,installer);
    };
    if(!owner||!IsValidSid(owner)||!trusted(owner))
        throw Problem{ERROR_ACCESS_DENIED,L"Protected owner required. Path: "+path+L" | Owner: "+AccountName(owner)+
            L" | Expected: Administrators, SYSTEM or TrustedInstaller"};
    if(!acl)throw Problem{ERROR_ACCESS_DENIED,L"Unrestricted access. Path: "+path+L" | Owner: "+AccountName(owner)+L" | Rights: NULL DACL"};
    const auto issue=fsyn::installation_acl::Inspect(acl,rights,trusted);
    if(issue.error)throw Problem{issue.error,L"Unsafe permissions. Path: "+path+L" | Owner: "+AccountName(owner)+
        (issue.sid?L" | Account: "+AccountName(issue.sid)+L" | Rights: "+ModificationRights(type,issue.rights):
                   Text(L" | Unsupported or invalid ACL"))};
}
void Protected(HANDLE h,SE_OBJECT_TYPE type,DWORD rights,const Text& path){
    PSID owner=nullptr;
    PACL acl=nullptr;
    PSECURITY_DESCRIPTOR sd=nullptr;
    auto rc=GetSecurityInfo(h,type,OWNER_SECURITY_INFORMATION|DACL_SECURITY_INFORMATION,&owner,nullptr,&acl,nullptr,&sd);
    Local freeSd(sd,LocalFree);
    Check(rc,L"Cannot inspect owner and permissions. Path: "+path);
    CheckProtectedAccess(owner,acl,type,rights,path);
}
constexpr DWORD fileRights=DELETE|WRITE_OWNER|WRITE_DAC|FILE_WRITE_DATA|FILE_WRITE_EA|FILE_WRITE_ATTRIBUTES|FILE_APPEND_DATA;
Text FinalPath(HANDLE h){
    wchar_t value[1024]{};
    const DWORD n=GetFinalPathNameByHandleW(h,value,1024,FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
    Require(n>4 && n<1024 && wcsncmp(value,L"\\\\?\\",4)==0,L"Unrecognized path");
    return value+4;
}
struct Pinned {
    std::vector<Handle> handles;
    Text Directory(const Text& path,bool executable=false){
        return PinDirectory(path,executable,false);
    }
    // Only a data root whose worker is separately verified in Program Files
    // may have ordinary owners. Never use this as an executable trust check.
    Text Source(const Text& path,bool folderMode){
        auto fingerprint=PinDirectory(path,folderMode,!folderMode);
        sourceHandle=handles.back().h;
        return fingerprint;
    }
    void CheckMarkerAccess(const Text& path)const{
        Require(sourceHandle!=INVALID_HANDLE_VALUE&&Equal(FinalPath(sourceHandle),path),
            L"Pin the source before checking marker access. Path: "+path,ERROR_BAD_PATHNAME);
        // Access check only, without creating any probe files. Match both
        // canonical path and NTFS identity against the pinned source.
        Handle probe(CreateFileW(path.c_str(),FILE_ADD_FILE|FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,
            nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,nullptr));
        if(!probe)throw Problem{GetLastError(),L"Cannot add the identity marker. Path: "+path+L" | Required: FILE_ADD_FILE"};
        BY_HANDLE_FILE_INFORMATION info{},pinned{};
        Win(GetFileInformationByHandle(probe.h,&info),L"Cannot inspect source for marker access");
        Win(GetFileInformationByHandle(sourceHandle,&pinned),L"Cannot inspect pinned source");
        Require((info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)&&!(info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)&&
            Equal(FinalPath(probe.h),path)&&Fingerprint(info)==Fingerprint(pinned),L"Source changed during marker preflight. Path: "+path,ERROR_BAD_PATHNAME);
    }
private:
    HANDLE sourceHandle=INVALID_HANDLE_VALUE;
    Text PinDirectory(const Text& path,bool executable,bool dataOnly){
        auto root=fs::path(Normalize(path));
        Text drive=root.root_path().wstring();
        Require(GetDriveTypeW(drive.c_str())==DRIVE_FIXED,L"Only fixed local drives may be managed");
        wchar_t type[32]{};
        Win(GetVolumeInformationW(drive.c_str(),nullptr,0,nullptr,nullptr,nullptr,type,32),L"Cannot query volume");
        Require(Equal(type,L"NTFS"),L"Manager requires a local NTFS volume");
        fs::path current=root.root_path();
        BY_HANDLE_FILE_INFORMATION info{};
        auto hold=[&](bool volume){
            DWORD access=FILE_READ_ATTRIBUTES;
            if(!dataOnly)access|=READ_CONTROL;
            else if(current==root)access|=FILE_LIST_DIRECTORY;
            Handle h(CreateFileW(current.c_str(),access,
                FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
                FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,nullptr));
            if(!h)throw Problem{GetLastError(),L"Cannot open "+Text(dataOnly?L"data":L"protected service")+L" path: "+current.wstring()};
            Win(GetFileInformationByHandle(h.h,&info),L"Cannot identify folder");
            Require((info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) &&
                !(info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) &&
                (volume || Equal(FinalPath(h.h),current.wstring())),L"Invalid folder, short alias or junction: "+current.wstring(),ERROR_BAD_PATHNAME);
            if(!dataOnly){
                DWORD rights=fsyn::installation_acl::ParentRights(volume);
                if(!volume)rights|=FILE_WRITE_ATTRIBUTES|FILE_WRITE_EA;
                if(executable&&current==root)rights|=FILE_ADD_FILE|FILE_ADD_SUBDIRECTORY;
                Protected(h.h,SE_FILE_OBJECT,rights,current.wstring());
            }
            handles.emplace_back(std::move(h));
        };
        hold(true);
        for(const auto& part:root.relative_path()){current/=part;hold(false);}
        Require(info.nFileIndexHigh||info.nFileIndexLow,L"Missing NTFS identity");
        return Fingerprint(info);
    }
public:
    Text TrustedImage(const Text& path,bool worker){
        Directory(fs::path(path).parent_path().wstring(),true);
        auto h=exe::OpenRead(path);
        Require(h&&Equal(FinalPath(h.h),path),L"Executable must be a regular protected file: "+path,ERROR_ACCESS_DENIED);
        Protected(h.h,SE_FILE_OBJECT,fileRights,path);
        exe::Digest digest{};
        Require(exe::Hash(h.h,digest),L"Cannot verify executable");
        if(worker){
            LARGE_INTEGER n{};
            Require(GetFileSizeEx(h.h,&n)&&n.QuadPart>0&&n.QuadPart<=64*1024*1024&&exe::Rewind(h.h),L"Worker binary too large or invalid");
            std::vector<BYTE> bytes(static_cast<size_t>(n.QuadPart));
            DWORD read=0;
            Win(ReadFile(h.h,bytes.data(),static_cast<DWORD>(bytes.size()),&read,nullptr),L"Cannot check worker release");
            const auto* v=reinterpret_cast<const BYTE*>(version);
            Require(read==bytes.size()&&std::search(bytes.begin(),bytes.end(),v,v+sizeof(version)-sizeof(wchar_t))!=bytes.end(),
                L"Update the existing worker to the managed-path build before enabling Manager",ERROR_REVISION_MISMATCH);
        }
        handles.emplace_back(std::move(h));
        return exe::Hex(digest.data(),digest.size());
    }
};
Registry Key(const Text& path,bool writable=false,bool protect=true){
    HKEY k=nullptr;
    Check(RegOpenKeyExW(HKEY_LOCAL_MACHINE,path.c_str(),0,KEY_READ|(writable?KEY_SET_VALUE:0),&k),L"Cannot open HKLM\\"+path);
    Registry handle(k,RegCloseKey);
    if(protect)Protected(k,SE_REGISTRY_KEY,WRITE_DAC|WRITE_OWNER|DELETE|KEY_SET_VALUE|KEY_CREATE_SUB_KEY|KEY_CREATE_LINK|GENERIC_WRITE|GENERIC_ALL,L"HKLM\\"+path);
    return handle;
}
Text Get(HKEY key,const wchar_t* field,bool required=true){
    DWORD n=0;
    auto error=RegGetValueW(key,nullptr,field,RRF_RT_REG_SZ,nullptr,nullptr,&n);
    if(!required&&error==ERROR_FILE_NOT_FOUND)return {};
    Check(error,Text(L"Cannot read ")+field);
    Require(n>0&&n<=32768&&n%2==0,L"Invalid registry text");
    std::vector<wchar_t> value(n/2);
    Check(RegGetValueW(key,nullptr,field,RRF_RT_REG_SZ,nullptr,value.data(),&n),L"Cannot read registry value");
    Require(wcslen(value.data())+1==n/2,L"Invalid registry text");
    return value.data();
}
template<class T=DWORD>
T Number(HKEY key,const wchar_t* field){
    T value=0;
    DWORD n=sizeof(value);
    auto e=RegGetValueW(key,nullptr,field,sizeof(T)==8?RRF_RT_REG_QWORD:RRF_RT_REG_DWORD,nullptr,&value,&n);
    if(e!=ERROR_FILE_NOT_FOUND)Check(e,Text(L"Cannot read ")+field);
    return value;
}
void Set(HKEY key,const wchar_t* field,const Text& value){
    Check(RegSetValueExW(key,field,0,REG_SZ,reinterpret_cast<const BYTE*>(value.c_str()),
        static_cast<DWORD>((value.size()+1)*sizeof(wchar_t))),Text(L"Cannot write ")+field);
}
void SetNum(HKEY key,const wchar_t* field,DWORD value){
    Check(RegSetValueExW(key,field,0,REG_DWORD,reinterpret_cast<const BYTE*>(&value),sizeof(value)),Text(L"Cannot write ")+field);
}
void Flush(HKEY key){Check(RegFlushKey(key),L"Cannot commit service configuration");}
Text ServiceKey(const Text& id){return Text(services)+L"\\"+prefix+id;}
Registry Config(const Text& id,bool writable=false){
    Require(ValidId(id),L"Invalid service ID");
    return Key(ServiceKey(id)+L"\\Parameters",writable);
}
Service OpenManager(DWORD rights=SC_MANAGER_CONNECT){
    Service m(OpenSCManagerW(nullptr,nullptr,rights),CloseServiceHandle);
    Win(m!=nullptr,L"Cannot open Service Control Manager");
    return m;
}
Service OpenServiceByName(const Text& svc,DWORD access){
    auto scm=OpenManager();
    Service service(OpenServiceW(scm.get(),svc.c_str(),access),CloseServiceHandle);
    Win(service!=nullptr,L"Cannot access this service");
    return service;
}
struct ScmConfig {
    Text image,account,display;
    DWORD type{},startup{};
    explicit ScmConfig(SC_HANDLE s){
        DWORD bytes=0;QueryServiceConfigW(s,nullptr,0,&bytes);
        Require(bytes!=0,L"Cannot determine service configuration");
        std::vector<BYTE> storage(bytes);
        auto q=reinterpret_cast<QUERY_SERVICE_CONFIGW*>(storage.data());
        Win(QueryServiceConfigW(s,q,bytes,&bytes),L"Cannot query service configuration");
        Require(q->lpBinaryPathName&&q->lpServiceStartName&&q->lpDisplayName,L"Invalid service configuration");
        image=q->lpBinaryPathName;account=q->lpServiceStartName;display=q->lpDisplayName;
        type=q->dwServiceType;startup=q->dwStartType;
    }
};
SERVICE_STATUS_PROCESS Status(SC_HANDLE s){
    SERVICE_STATUS_PROCESS st{};DWORD n=0;
    Win(QueryServiceStatusEx(s,SC_STATUS_PROCESS_INFO,reinterpret_cast<BYTE*>(&st),sizeof(st),&n),L"Cannot query service status");
    return st;
}
void WaitStopped(SC_HANDLE s){
    const auto deadline=GetTickCount64()+90000;
    for(;;){
        const auto status=Status(s);
        if(status.dwCurrentState==SERVICE_STOPPED){
            Check(status.dwWin32ExitCode,L"Service stop did not complete cleanly");
            return;
        }
        Require(GetTickCount64()<deadline,L"Timed out waiting for clean service stop",ERROR_TIMEOUT);
        Sleep(200);
    }
}
void Stop(SC_HANDLE s){
    auto st=Status(s);
    if(st.dwCurrentState==SERVICE_STOPPED)return;
    if(st.dwCurrentState!=SERVICE_STOP_PENDING){
        SERVICE_STATUS tmp{};
        Win(ControlService(s,SERVICE_CONTROL_STOP,&tmp),L"Cannot request normal service stop");
    }
    WaitStopped(s);
}

// Discovery and enrollment are entirely local. No service command, marker
// or registry value from a remote peer can opt a source into relocation.
std::vector<Text> WorkerIds(){
    auto key=Key(services,false,false);
    std::vector<Text> ids;
    for(DWORD i=0;;++i){
        wchar_t service[512]{};DWORD n=512;
        DWORD error=RegEnumKeyExW(key.get(),i,service,&n,nullptr,nullptr,nullptr,nullptr);
        if(error==ERROR_NO_MORE_ITEMS)break;
        Check(error,L"Cannot enumerate registered sources");
        const Text item=exe::Fold(service);
        if(!item.empty()&&item.rfind(L"FILESYNCCLIENT_",0)==0){
            auto id=item.substr(std::size(prefix)-1);
            if(ValidId(id))ids.push_back(id);
        }
    }
    return ids;
}
void CheckOverlap(const Text& id,const Text& path){
#ifndef FILESYNC_EMBEDDED_MANAGER
    Require(!Overlap(path,fs::path(Image()).parent_path().wstring()),L"Cannot monitor the manager's own installation");
#endif
    Require(!fsyn::log_folder::ExcludedDirectory(path),L"Source is inside an excluded Log or Logs directory",ERROR_BAD_PATHNAME);
    const auto state=KnownFolder(FOLDERID_ProgramData)+L"\\FileSyncClient";
    Require(!Overlap(path,state),L"Cannot monitor the worker state folder");
    Require(!Overlap(path,KnownFolder(FOLDERID_ProgramFiles)+L"\\FileSyncClient"),L"Cannot monitor the FileSync program folder");
    exe::Digest physical{};
    Require(exe::RootDigest(path,physical),L"Cannot identify requested source");
    const auto pathId=exe::Hex(physical.data(),physical.size());
    for(const auto& other:WorkerIds()){
        if(other==id)continue;
        auto k=Config(other);
        if(Number(k.get(),L"Published")!=1)continue;
        Require(pathId!=other,L"Path reserved by a different source identity",ERROR_DUP_NAME);
        const auto otherPath=Normalize(Get(k.get(),L"WatchRoot"));
        Require(!Overlap(path,otherPath),L"Overlapping source "+otherPath,ERROR_ALREADY_EXISTS);
        const auto stable=Get(k.get(),L"StableWatchRoot",false);
        if(!stable.empty())
            Require(!Overlap(path,Normalize(stable)),L"Path overlaps another source's original server mapping: "+stable,ERROR_ALREADY_EXISTS);
        // A move can occur between two Manager passes. Do not enroll a
        // second watch over the same live directory under its new name.
        if(Number(k.get(),L"ManagerEnabled")==1&&Number(k.get(),L"ManagerById")==1&&
           Equal(fs::path(path).root_path().wstring(),fs::path(otherPath).root_path().wstring())){
            Text live;
            try{live=LocateDirectory(otherPath,Get(k.get(),L"ManagerFolderId"),other);}
            catch(const Problem& e){
                if(!Missing(e.code)&&e.code!=ERROR_WRONG_DISK&&e.code!=ERROR_FILE_INVALID)
                    throw Problem{ERROR_BUSY,L"Cannot verify the current folder of "+otherPath+L" ("+std::to_wstring(e.code)+L")"};
            }
            if(!live.empty())Require(!Overlap(path,live),L"Overlaps relocated source "+live,ERROR_ALREADY_EXISTS);
        }
    }
}
std::string ReadSmall(const Text& path,bool protect=false){
    auto f=exe::OpenRead(path);
    Require(f&&Equal(FinalPath(f.h),path),L"Cannot inspect "+path,ERROR_ACCESS_DENIED);
    if(protect)Protected(f.h,SE_FILE_OBJECT,fileRights,path);
    char bytes[256]{};DWORD n=0;
    Win(ReadFile(f.h,bytes,sizeof(bytes),&n,nullptr),L"Cannot read source status");
    Require(n<sizeof(bytes),L"Unexpected marker length");
    return std::string(bytes,n);
}
Text ReadIdentity(const Text& folder,bool protect=true){
    const auto path=folder+L"\\"+marker;
    if(!Exists(path))return {};
    const auto text=ReadSmall(path,protect);
    Text id(text.begin(),text.end());
    Require(ValidId(id),L"Invalid source identity marker: "+path);
    return id;
}
Text MarkerFingerprint(HANDLE h,const Text& path){
    BY_HANDLE_FILE_INFORMATION info{};
    Win(GetFileInformationByHandle(h,&info),L"Cannot identify source marker");
    Require(!(info.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY))&&
        info.nNumberOfLinks==1&&(info.nFileIndexHigh||info.nFileIndexLow)&&Equal(FinalPath(h),path),
        L"Identity marker is not a regular file: "+path,ERROR_ACCESS_DENIED);
    return Fingerprint(info);
}
void DeleteCreatedIdentity(const Text& folder,const Text& createdId){
    if(createdId.empty())return;
    const auto path=folder+L"\\"+marker;
    Handle file(CreateFileW(path.c_str(),DELETE|FILE_READ_ATTRIBUTES,0,nullptr,OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!file){
        const DWORD error=GetLastError();
        if(Missing(error))return;
        throw Problem{error,L"Cannot open new identity marker for rollback: "+path};
    }
    Require(MarkerFingerprint(file.h,path)==createdId,L"Marker changed. Rollback left it untouched: "+path,ERROR_FILE_INVALID);
    FILE_DISPOSITION_INFO dispose{TRUE};
    if(!SetFileInformationByHandle(file.h,FileDispositionInfo,&dispose,sizeof(dispose)))
        throw Problem{GetLastError(),L"Cannot roll back new identity marker: "+path};
}
void EnrollIdentity(const Text& folder,const Text& id,Text* createdId=nullptr){
    if(createdId)createdId->clear();
    const auto text=AsciiId(id);
    auto existing=ReadIdentity(folder);
    if(!existing.empty()){
        Require(existing==id,L"Source already marked with another ID: "+folder,ERROR_DUP_NAME);
        return;
    }
    PSECURITY_DESCRIPTOR sd=nullptr;
    Win(ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FR;;;AU)",SDDL_REVISION_1,&sd,nullptr),L"Cannot create protected marker descriptor");
    Local freeSd(sd,LocalFree);
    SECURITY_ATTRIBUTES sa{sizeof(sa),sd,FALSE};
    const auto path=folder+L"\\"+marker;
    Handle file(CreateFileW(path.c_str(),GENERIC_WRITE|DELETE|FILE_READ_ATTRIBUTES|READ_CONTROL,0,&sa,CREATE_NEW,
        FILE_ATTRIBUTE_HIDDEN|FILE_FLAG_WRITE_THROUGH|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!file)throw Problem{GetLastError(),L"Cannot create protected identity marker: "+path};
    try{
        const auto fingerprint=MarkerFingerprint(file.h,path);
        Protected(file.h,SE_FILE_OBJECT,fileRights,path);
        DWORD n=0;
        if(!WriteFile(file.h,text.data(),64,&n,nullptr)||n!=64||!FlushFileBuffers(file.h))
            throw Problem{ERROR_WRITE_FAULT,L"Cannot flush source marker: "+path};
        if(createdId)*createdId=fingerprint;
    }catch(...){
        FILE_DISPOSITION_INFO dispose{TRUE};
        if(!SetFileInformationByHandle(file.h,FileDispositionInfo,&dispose,sizeof(dispose)))
            throw Problem{GetLastError(),L"Cannot roll back incomplete identity marker: "+path};
        throw;
    }
    file.reset();
    Require(ReadIdentity(folder)==id,L"Source marker verification failed: "+path);
}

// Never enumerate a whole drive. Do not descend into a data root once its
// marker has been read. Any incomplete scan blocks automatic reassignment.
template<class PinDirectory,class ReadMarker>
std::vector<Text> ScanCandidates(const Text& scope,const Text& id,ReadMarker readMarker){
    std::vector<Text> pending{scope},matches;
    size_t inspected=0,entries=0;
    while(!pending.empty()){
        Require(!Stopping(),L"Manager stopping",ERROR_OPERATION_ABORTED);
        Require(++inspected<=4096,L"Scope too broad; choose a smaller parent",ERROR_BUFFER_OVERFLOW);
        auto folder=pending.back();pending.pop_back();
        // Reject traversal through a reparse point even if a directory was
        // replaced after its parent was enumerated. Keep it pinned for this page.
        PinDirectory pin;
        pin.Directory(folder);
        const auto tag=readMarker(folder);
        if(!tag.empty()){
            if(tag==id)matches.push_back(folder);
            continue;
        }
        WIN32_FIND_DATAW entry{};
        HANDLE raw=FindFirstFileW((folder+L"\\*").c_str(),&entry);
        if(raw==INVALID_HANDLE_VALUE){
            auto err=GetLastError();
            if(err==ERROR_FILE_NOT_FOUND)continue;
            Check(err,L"Cannot enumerate "+folder);
        }
        std::unique_ptr<void,decltype(&FindClose)> close(raw,FindClose);
        do {
            Require(++entries<=100000,L"Scope contains too many entries",ERROR_BUFFER_OVERFLOW);
            if(!(entry.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)||
               (entry.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)||
               wcscmp(entry.cFileName,L".")==0||wcscmp(entry.cFileName,L"..")==0)continue;
            Require(pending.size()<4096,L"Scope too broad",ERROR_BUFFER_OVERFLOW);
            pending.push_back(Normalize(folder+L"\\"+entry.cFileName));
        }while(FindNextFileW(raw,&entry));
        const DWORD error=GetLastError();
        if(error!=ERROR_NO_MORE_FILES)Check(error,L"Incomplete directory enumeration");
    }
    return matches;
}
std::vector<Text> FindCandidates(const Text& scope,const Text& id){
    return ScanCandidates<Pinned>(scope,id,[](const Text& path){return ReadIdentity(path);});
}
struct Worker {
    Text id;
    Registry key;
    Service scm;
    ScmConfig config;
    Text path,logs,scope,folderId,expectedHash;
    bool enabled,folderMode,byId;
    explicit Worker(const Text& source,bool write)
        :id(source),key(Config(id,write)),
         scm(OpenServiceByName(prefix+id,SERVICE_QUERY_STATUS|SERVICE_QUERY_CONFIG|
              (write?SERVICE_START|SERVICE_STOP|SERVICE_CHANGE_CONFIG:0))),
         config(scm.get()),path(Normalize(Get(key.get(),L"WatchRoot"))),
         logs(Normalize(Get(key.get(),L"LogDirectory"))),scope(Get(key.get(),L"ManagerScope",false)),
         folderId(Get(key.get(),L"ManagerFolderId",false)),expectedHash(Get(key.get(),L"ManagerHash",false)),
         enabled(Number(key.get(),L"ManagerEnabled")==1),
         folderMode(enabled?Number(key.get(),L"ManagerInFolder")==1:Equal(config.image,WorkerCommand(path+L"\\FileClient.exe",id))),
         byId(enabled&&Number(key.get(),L"ManagerById")==1){
        Require(Number(key.get(),L"Published")==1 && config.type==SERVICE_WIN32_OWN_PROCESS &&
            Equal(config.account,L"NT AUTHORITY\\LocalService"),L"Not a registered per-folder FileSync worker");
        const Text state=KnownFolder(FOLDERID_ProgramData)+L"\\FileSyncClient\\Workers\\"+id;
        Require(Equal(logs,state+L"\\Logs") && Equal(Get(key.get(),L"QueueDirectory"),state+L"\\event_queues") &&
                exe::PlainRoot(logs),L"Unexpected or missing worker state folder");
    }
    Text Exe(const Text& root)const{
        return (folderMode?root:KnownFolder(FOLDERID_ProgramFiles)+L"\\FileSyncClient")+L"\\FileClient.exe";
    }
    bool Disabled()const{return Exists(logs+L"\\disabled");}
    void Validate()const{
        Require(Equal(config.image,WorkerCommand(Exe(path),id)),L"Service command differs from enrolled worker");
        const auto stable=Get(key.get(),L"StableWatchRoot",enabled);
        exe::Digest digest{};
        Require(exe::RootDigest(stable.empty()?path:Normalize(stable),digest)&&exe::Hex(digest.data(),digest.size())==id,
            L"Service ID differs from original source",ERROR_DUP_NAME);
        if(enabled){
            Require(ValidId(expectedHash)&&folderId.size()==40&&Within(path,Normalize(scope)),L"Invalid registration");
            Require(!stable.empty(),L"Missing original source path");
        }
    }
    bool Ready(DWORD pid)const{
        if(!pid)return false;
        try{
            const auto record=ReadSmall(logs+L"\\manager.ready");
            const std::string line=std::to_string(pid)+"\n"+AsciiId(id)+"\nFileSyncManagedPathV1";
            std::string cleaned;
            for(char c:record)if(c!='\r')cleaned.push_back(c);
            return cleaned==line || cleaned==line+"\n";
        }catch(const Problem&){return false;}
    }
    static void Record(HKEY settings,const Text& source,Text note){
        for(auto& c:note)if(c<32)c=L' ';
        if(note.size()>220)note.resize(220);
        auto when=Number<uint64_t>(settings,L"ManagerNoteTime");
        const bool changed=Get(settings,L"ManagerNote",false)!=note||!when;
        if(changed){
            when=static_cast<uint64_t>(std::time(nullptr));
            Set(settings,L"ManagerNote",note);
            Check(RegSetValueExW(settings,L"ManagerNoteTime",0,REG_QWORD,
                reinterpret_cast<BYTE*>(&when),sizeof(when)),L"Cannot save status time");
        }
        if(ShouldReport(note,changed)){
            reports=true;
            try{fsyn::ReportManagerNote(source,note,when);}catch(...){/* retry on next scan */}
        }
    }
    void Note(Text note){
        if(enabled)Record(key.get(),id,std::move(note));
    }
    void Expected(bool running){
        if(Number(key.get(),L"ManagerExpected")!=(running?1u:0u))SetNum(key.get(),L"ManagerExpected",running?1:0);
    }
};

void Enroll(Worker& w,const Text& scope,bool byId=false){
    w.Validate();
    Require(Within(w.path,scope),L"Choose the source itself or a bounded parent folder");
    Pinned pin;
    auto folderId=pin.Source(w.path,w.folderMode);
    if(w.enabled)Require(w.folderId==folderId ||
        (fsyn::source_retry::SameReference(folderId,w.folderId) && ReadIdentity(w.path)==w.id),L"Folder changed; explicit rebind required");
    CheckOverlap(w.id,w.path);
    auto hash=pin.TrustedImage(w.Exe(w.path),true);
    if(byId)Require(Equal(LocateDirectory(w.path,folderId),w.path),L"NTFS ID does not match the registered directory");
    EnrollIdentity(w.path,w.id);
    if(!byId)Select(FindCandidates(scope,w.id),w.path,scope);
    const auto k=w.key.get();
    const auto existing=Get(k,L"StableWatchRoot",false);
    if(existing.empty())Set(k,L"StableWatchRoot",w.path);
    Set(k,L"ManagerFolderId",folderId);
    Set(k,L"ManagerHash",hash);
    Set(k,L"ManagerScope",scope);
    SetNum(k,L"ManagerById",byId?1:0);
    SetNum(k,L"ManagerInFolder",w.folderMode);
    w.Expected(Status(w.scm.get()).dwCurrentState==SERVICE_RUNNING && !w.Disabled());
    SetNum(k,L"ManagerEnabled",1);
    Flush(k);
    wprintf(L"Managed %ls %ls\n",w.id.c_str(),w.path.c_str());
}

Text ErrorNote(const Problem& e){
    const auto code=Missing(e.code)?L"PATH_MISSING|AUTO PAUSED|":
        e.code==ERROR_ACCESS_DENIED?L"ACCESS_DENIED|BLOCKED|":
        e.code==ERROR_DUP_NAME?L"DUPLICATE_ID|BLOCKED|":
        e.code==ERROR_ALREADY_EXISTS?L"OVERLAP|BLOCKED|":
        e.code==ERROR_REVISION_MISMATCH?L"IMAGE_CHANGED|BLOCKED|":L"MANAGER_CHECK|BLOCKED|";
    return Text(code)+e.message+L" ("+std::to_wstring(e.code)+L")";
}
void SetScm(Worker& w,const Text& root){
    auto command=WorkerCommand(w.Exe(root),w.id);
    auto title=L"FileSync Client | "+root.substr(0,225)+L" | "+w.id.substr(0,8);
    Win(ChangeServiceConfigW(w.scm.get(),SERVICE_NO_CHANGE,SERVICE_NO_CHANGE,SERVICE_NO_CHANGE,
        command.c_str(),nullptr,nullptr,nullptr,nullptr,nullptr,title.c_str()),L"Cannot change source location");
}
void WriteLocation(Worker& w,const Text& path,const Text& scope,const Text& tag){
    auto k=w.key.get();
    auto display=Key(ServiceKey(w.id)+L"\\SourceDisplay",true);
    SetNum(k,L"ManagerPending",1);
    Flush(k);
    SetScm(w,path);
    Set(k,L"WatchRoot",path);
    Set(display.get(),L"WatchRoot",path);
    Set(k,L"ManagerScope",scope);
    Set(k,L"ManagerFolderId",tag);
    Flush(k);
    SetNum(k,L"ManagerPending",0);
    Flush(k);
}
void Complete(HKEY k){
    SetNum(k,L"ManagerJournal",0);
    Flush(k);
}
void Restore(Worker& w,const Text& from,const Text& scope,const Text& tag){
    Pinned pin;
    if(w.folderMode && Exists(from)){
        // A new or unrelated executable may have occupied the old path.
        // Keep the worker stopped and journal intact in that case.
        pin.Directory(from,true);
        if(Exists(w.Exe(from))){
            Require(pin.TrustedImage(w.Exe(from),true)==w.expectedHash,
                L"Rollback blocked. Old worker image differs from approved release",ERROR_REVISION_MISMATCH);
        }
    }
    WriteLocation(w,from,scope,tag);
    Complete(w.key.get());
}
void Recover(Worker& w){
    const auto k=w.key.get();
    if(!Number(k,L"ManagerJournal"))return;
    // Never start a worker after an interrupted repair. Resolve the previous
    // mapping first and require the next ordinary validation pass.
    auto from=Normalize(Get(k,L"ManagerFrom"));
    auto to=Normalize(Get(k,L"ManagerTo"));
    auto scope=Normalize(Get(k,L"ManagerFromScope"));
    auto tag=Get(k,L"ManagerFromId");
    Require((Equal(w.path,from)||Equal(w.path,to)) && Within(from,scope) && tag.size()==40 &&
        (Equal(w.config.image,WorkerCommand(w.Exe(from),w.id)) ||
         Equal(w.config.image,WorkerCommand(w.Exe(to),w.id))),L"Conflicting interrupted relocation");
    Stop(w.scm.get());
    Restore(w,from,scope,tag);
    w.Note(L"ROLLBACK|BLOCKED|Interrupted move. Original mapping restored, check source");
}
struct Relocation {
    Worker& worker;
    Text to,scope,tag;
    bool automatic;
    bool restart=false;
    HKEY KeyHandle()const{return worker.key.get();}
    void Prepare(){
        auto& w=worker;
        Require(!Stopping(),L"Manager stopping",ERROR_OPERATION_ABORTED);
        auto status=Status(w.scm.get());
        Require(status.dwCurrentState==SERVICE_RUNNING || status.dwCurrentState==SERVICE_STOPPED,
            L"Wait for source service to settle",ERROR_BUSY);
        bool running=status.dwCurrentState==SERVICE_RUNNING;
        restart=ShouldRestart(running,w.Disabled(),w.config.startup==SERVICE_DISABLED,
            Number(KeyHandle(),L"ManagerExpected")==1,status.dwWin32ExitCode,automatic);
        const auto k=KeyHandle();
        Set(k,L"ManagerFrom",w.path);
        Set(k,L"ManagerTo",to);
        Set(k,L"ManagerFromScope",w.scope);
        Set(k,L"ManagerFromId",w.folderId);
        Flush(k);
        if(running){
            Require(Status(w.scm.get()).dwCurrentState==SERVICE_RUNNING,L"Stop already requested",ERROR_BUSY);
            Stop(w.scm.get());
        }
        SetNum(k,L"ManagerJournal",1);
        Flush(k);
    }
    void Apply(){
        auto& w=worker;
        Require(Status(w.scm.get()).dwCurrentState==SERVICE_STOPPED,L"Service was restarted externally",ERROR_BUSY);
        WriteLocation(w,to,scope,tag);
    }
    void Verify(){
        auto& w=worker;
        if(!restart||w.Disabled()){restart=false;return;}
        Require(!Stopping(),L"Manager stopping",ERROR_OPERATION_ABORTED);
        Require(Equal(ScmConfig(w.scm.get()).image,WorkerCommand(w.Exe(to),w.id)),L"Service path was changed externally");
        const auto deadline=GetTickCount64()+45000;
        Win(StartServiceW(w.scm.get(),0,nullptr),L"Cannot start relocated worker");
        do{
            auto st=Status(w.scm.get());
            if(st.dwCurrentState==SERVICE_RUNNING && w.Ready(st.dwProcessId))return;
            Require(st.dwCurrentState!=SERVICE_STOPPED,L"Worker failed to open relocated source",ERROR_SERVICE_NOT_ACTIVE);
            Sleep(200);
        }while(!Stopping()&&GetTickCount64()<deadline);
        throw Problem{ERROR_TIMEOUT,L"Worker did not confirm source readiness"};
    }
    void Complete(){filesync_manager::Complete(KeyHandle());}
    void Rollback(){
        Stop(worker.scm.get());
        Restore(worker,worker.path,worker.scope,worker.folderId);
        worker.Note(L"ROLLBACK|BLOCKED|Repair failed. Original mapping restored");
    }
};

void Rebind(Worker& w,const Text& target,const Text& scope,bool automatic){
    Require(w.enabled,L"First enroll the registered worker at its original path");
    w.Validate();
    Pinned pin;
    const bool direct=automatic&&w.byId;
    Text path;
    if(direct){
        path=Normalize(LocateDirectory(w.path,w.folderId,w.id));
        Require(!Equal(w.path,path),L"Original directory has lost its source marker",ERROR_FILE_NOT_FOUND);
    }else{
        pin.Directory(scope);
        path=Select(FindCandidates(scope,w.id),target,scope);
    }
    const auto tag=pin.Source(path,w.folderMode);
    Require(ReadIdentity(path)==w.id,L"Source ID mismatch",ERROR_DUP_NAME);
    if(automatic)Require(tag==w.folderId || fsyn::source_retry::SameReference(tag,w.folderId),L"NTFS folder changed. Explicit --rebind required");
    if(!Equal(w.path,path)&&Exists(w.path)){
        Pinned prior;
        prior.Source(w.path,w.folderMode);
        Require(ReadIdentity(w.path).empty(),L"Original folder still has a marker",ERROR_DUP_NAME);
    }
    CheckOverlap(w.id,path);
    auto hash=pin.TrustedImage(w.Exe(path),true);
    Require(Equal(hash,w.expectedHash),L"Worker EXE differs from approved release",ERROR_REVISION_MISMATCH);
    Relocation tx{w,path,direct?path:scope,tag,automatic};
    Commit(tx);
    w.Expected(tx.restart);
    w.Note(tx.restart?L"MOVED|INFO|Moved to "+path:L"MOVED|STOPPED|Moved. Preserved stopped state at "+path);
}
void Monitor(Worker& w){
    if(!w.enabled)return;
    auto key=w.key.get();
    if(Number(key,L"ManagerJournal")){
        Recover(w);return;
    }
    w.Validate();
    if(w.Disabled()||w.config.startup==SERVICE_DISABLED){
        w.Expected(false);
        if(w.byId && (!Exists(w.path)||!Exists(w.path+L"\\"+marker))){
            if(Status(w.scm.get()).dwCurrentState==SERVICE_STOPPED)Rebind(w,{},w.scope,true);
            return;
        }
        w.Note(L"MANUAL_STOP|STOPPED|Source stopped by operator");
        return;
    }
    const auto status=Status(w.scm.get());
    if(status.dwCurrentState!=SERVICE_RUNNING&&status.dwCurrentState!=SERVICE_STOPPED)return;
    const bool running=status.dwCurrentState==SERVICE_RUNNING;
    const bool missingLaunch=!running && Missing(status.dwWin32ExitCode);
    if(!running&&!missingLaunch)w.Expected(false);
    const auto current=Get(key,L"ManagerNote",false);
    if(!Exists(w.path)|| !Exists(w.path+L"\\"+marker)){
        if(!w.byId&&Equal(w.path,w.scope)&&!Exists(w.path)){
            w.Note(L"PATH_MISSING|BLOCKED|Source or marker unavailable. Confirm new path with --rebind");
            return;
        }
        Rebind(w,{},w.scope,true);
        return;
    }
    Pinned pin;
    const auto tag=pin.Source(w.path,w.folderMode);
    Require(tag==w.folderId || fsyn::source_retry::SameReference(tag,w.folderId),L"Folder identity changed. Explicit --rebind required");
    Require(ReadIdentity(w.path)==w.id,L"Duplicate or mismatched source marker",ERROR_DUP_NAME);
    if(!Exists(w.Exe(w.path))){
        w.Note(L"EXE_MISSING|AUTO PAUSED|Worker EXE not found at "+w.Exe(w.path));return;
    }
    if(!running){
        w.Note(L"WORKER_STOPPED|STOPPED|Service is stopped. Verify its status before starting");return;
    }
    w.Expected(true);
    if(!w.Ready(status.dwProcessId)){
        w.Note(L"NOT_READY|RETRYING|Worker started but has not confirmed the watch folder");return;
    }
    // The Server owns the sync health state. A worker-ready signal only
    // acknowledges that the local configuration and watch root opened.
    if(!current.empty() && !IsInformational(current))
        w.Note(L"READY|INFO|Watch folder accessible again");
}

struct Guard {
    Handle lock;
    Guard():lock(CreateMutexW(nullptr,FALSE,L"Global\\FileSyncClient_Enrollment")){
        Win(static_cast<bool>(lock),L"Cannot open enrollment lock");
        auto rc=WaitForSingleObject(lock.h,3000);
        Require(rc==WAIT_OBJECT_0||rc==WAIT_ABANDONED,L"Another source operation is in progress",ERROR_BUSY);
    }
    ~Guard(){ReleaseMutex(lock.h);}
};
#ifdef FILESYNC_EMBEDDED_MANAGER
void RepairEnable(HKEY k,const Text& id);
#endif
void Tick(){
    for(auto& id:WorkerIds()){
        if(Stopping())return;
        try{
            Guard guard;
            auto k=Config(id,true);
#ifdef FILESYNC_EMBEDDED_MANAGER
            RepairEnable(k.get(),id);
#endif
            if(Number(k.get(),L"ManagerEnabled")!=1)continue;
            try{Worker w(id,true);Monitor(w);}
            catch(const Problem& e){Worker::Record(k.get(),id,ErrorNote(e));}
        }catch(...){/* An invalid or unavailable worker must not block its siblings. */}
    }
}

SERVICE_STATUS_HANDLE handle=nullptr;
void ServiceStatus(DWORD state,DWORD error=ERROR_SUCCESS){
    SERVICE_STATUS status{};
    status.dwServiceType=SERVICE_WIN32_OWN_PROCESS;
    status.dwControlsAccepted=state==SERVICE_RUNNING?SERVICE_ACCEPT_STOP|SERVICE_ACCEPT_SHUTDOWN:0;
    status.dwCurrentState=state; status.dwWin32ExitCode=error;
    if(state==SERVICE_STOP_PENDING){status.dwWaitHint=120000;status.dwCheckPoint=1;}
    SetServiceStatus(handle,&status);
}
DWORD WINAPI Control(DWORD control,DWORD,void*,void*){
    if(control==SERVICE_CONTROL_INTERROGATE)return ERROR_SUCCESS;
    if(control!=SERVICE_CONTROL_STOP&&control!=SERVICE_CONTROL_SHUTDOWN)return ERROR_CALL_NOT_IMPLEMENTED;
    ServiceStatus(SERVICE_STOP_PENDING);
    SetEvent(done);
    return ERROR_SUCCESS;
}
void WINAPI MainService(DWORD,LPWSTR*){
    Handle stop(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    done=stop.h;
    handle=RegisterServiceCtrlHandlerExW(managerName,Control,nullptr);
    if(!handle)return;
    if(!stop){ServiceStatus(SERVICE_STOPPED,ERROR_NOT_ENOUGH_MEMORY);return;}
    ServiceStatus(SERVICE_RUNNING);
    // Let service-start dependencies settle before deciding a worker is absent.
    DWORD delay=10000;
    while(WaitForSingleObject(done,delay)==WAIT_TIMEOUT){
        try {Tick();} catch(...){/* e.g. Windows shutting down */}
        delay=60000;
    }
    StopReports();
    ServiceStatus(SERVICE_STOPPED);
}
#ifdef FILESYNC_EMBEDDED_MANAGER
Text InstalledControl(){
    return KnownFolder(FOLDERID_ProgramFiles)+L"\\FileSyncClient\\FileClientControl.exe";
}
template<size_t N> bool ControllerFeature(const Text& path,const wchar_t (&flag)[N]) noexcept{
    try{
        auto f=exe::OpenRead(path);
        LARGE_INTEGER size{};
        if(!f||!GetFileSizeEx(f.h,&size)||size.QuadPart<=0||size.QuadPart>64*1024*1024)return false;
        std::vector<BYTE> bytes(size_t(size.QuadPart));
        DWORD count=0;
        if(!ReadFile(f.h,bytes.data(),DWORD(bytes.size()),&count,nullptr)||count!=bytes.size())return false;
        const auto* signature=reinterpret_cast<const BYTE*>(flag);
        return std::search(bytes.begin(),bytes.end(),signature,signature+sizeof(flag)-sizeof(wchar_t))!=bytes.end();
    }catch(...){return false;}
}
bool IsControllerV2(const Text& path) noexcept{return ControllerFeature(path,serviceArg);}
bool SupportsSourceCheck(const Text& path) noexcept{return ControllerFeature(path,checkArg);}
Text HostCommand(const Text& image){return L"\""+image+L"\" "+serviceArg;}
DWORD DispatchEmbedded() noexcept{
    try{
        if(!Equal(InstalledControl(),Image()))return ERROR_BAD_PATHNAME;
        SERVICE_TABLE_ENTRYW table[]={{const_cast<LPWSTR>(managerName),MainService},{nullptr,nullptr}};
        if(!StartServiceCtrlDispatcherW(table))return GetLastError();
        return ERROR_SUCCESS;
    }catch(...){return ERROR_GEN_FAILURE;}
}
template<class Pin> void EnsureHostAt(const Text& image){
    const auto command=HostCommand(image);
    Pin pin;
    pin.TrustedImage(image,false);
    Require(IsControllerV2(image),L"Update FileClientControl.exe in Program Files before enabling Manager",ERROR_REVISION_MISMATCH);
    auto scm=OpenManager(SC_MANAGER_CREATE_SERVICE|SC_MANAGER_CONNECT);
    const DWORD rights=SERVICE_QUERY_CONFIG|SERVICE_QUERY_STATUS|SERVICE_START|SERVICE_CHANGE_CONFIG;
    Service host(OpenServiceW(scm.get(),managerName,rights),CloseServiceHandle);
    bool created=false;
    Text previous;
    if(!host){
        const auto error=GetLastError();
        Check(error==ERROR_SERVICE_DOES_NOT_EXIST?ERROR_SUCCESS:error,L"Cannot inspect Manager");
        host.reset(CreateServiceW(scm.get(),managerName,L"FileSync Manager",rights|DELETE,
            SERVICE_WIN32_OWN_PROCESS,SERVICE_AUTO_START,SERVICE_ERROR_NORMAL,command.c_str(),
            nullptr,nullptr,nullptr,L"LocalSystem",nullptr));
        Win(host!=nullptr,L"Cannot register FileSync Manager");
        created=true;
    }else{
        const ScmConfig cfg(host.get());
        Require(cfg.type==SERVICE_WIN32_OWN_PROCESS && Equal(cfg.account,L"LocalSystem"),
            L"Unexpected Manager service configuration",ERROR_SERVICE_EXISTS);
        Require(cfg.startup!=SERVICE_DISABLED,L"Manager is disabled by the administrator",ERROR_SERVICE_DISABLED);
        if(!Equal(cfg.image,command)){
            // Only accept a stopped, administrator-protected standalone Manager.
            const Text suffix=L"\" --service";
            Require(cfg.image.size()>suffix.size()+1 && cfg.image[0]==L'"' &&
                cfg.image.substr(cfg.image.size()-suffix.size())==suffix,L"Conflicting service command",ERROR_SERVICE_EXISTS);
            auto old=cfg.image.substr(1,cfg.image.size()-suffix.size()-1);
            Require(Equal(fs::path(old).filename().wstring(),L"FileSyncManager.exe") &&
                Equal(cfg.display,L"FileSync Manager"),L"Unexpected Manager installation",ERROR_SERVICE_EXISTS);
            pin.TrustedImage(old,false);
            Require(Status(host.get()).dwCurrentState==SERVICE_STOPPED,
                L"Stop the standalone FileSyncManager service first, then click Enable Manager. Keep the Client services installed.",ERROR_BUSY);
            previous=cfg.image;
            Win(ChangeServiceConfigW(host.get(),SERVICE_NO_CHANGE,SERVICE_NO_CHANGE,SERVICE_NO_CHANGE,
                command.c_str(),nullptr,nullptr,nullptr,nullptr,nullptr,nullptr),L"Cannot migrate the standalone Manager");
        }
    }
    try{
        if(created){
            wchar_t description[]=L"Tracks registered FileSync folders by NTFS ID. Closing the Control window leaves this service running.";
            SERVICE_DESCRIPTIONW d{description};
            Win(ChangeServiceConfig2W(host.get(),SERVICE_CONFIG_DESCRIPTION,&d),L"Cannot describe Manager");
        }
        auto status=Status(host.get());
        if(status.dwCurrentState==SERVICE_STOPPED){
            Win(StartServiceW(host.get(),0,nullptr),L"Cannot start Manager");
            status=Status(host.get());
        }
        const auto until=GetTickCount64()+20000;
        while(status.dwCurrentState==SERVICE_START_PENDING && GetTickCount64()<until){
            Sleep(100);status=Status(host.get());
        }
        Require(status.dwCurrentState==SERVICE_RUNNING,L"Manager did not reach Running; check Service Control Manager",ERROR_SERVICE_NOT_ACTIVE);
    }catch(...){
        if(Status(host.get()).dwCurrentState==SERVICE_STOPPED){
            if(created)DeleteService(host.get());
            if(!previous.empty())Win(ChangeServiceConfigW(host.get(),SERVICE_NO_CHANGE,SERVICE_NO_CHANGE,SERVICE_NO_CHANGE,
                previous.c_str(),nullptr,nullptr,nullptr,nullptr,nullptr,nullptr),L"Check Manager service path after failed migration");
        }
        throw;
    }
}
#include "EnableManager.inl"
#else
void Install(){
    const auto image=Image();
    Pinned pin;
    Require(Equal(fs::path(image).filename().wstring(),L"FileSyncManager.exe"),L"Use the original manager name");
    pin.TrustedImage(image,false);
    for(auto& id:WorkerIds()){
        auto k=Config(id);
        Require(!Overlap(fs::path(image).parent_path().wstring(),Get(k.get(),L"WatchRoot")),
            L"Manager installation directory overlaps a worker folder",ERROR_ALREADY_EXISTS);
    }
    auto manager=OpenManager(SC_MANAGER_CREATE_SERVICE|SC_MANAGER_CONNECT);
    auto command=L"\""+image+L"\" --service";
    Service service(CreateServiceW(manager.get(),managerName,L"FileSync Manager",SERVICE_START|SERVICE_CHANGE_CONFIG|DELETE,
        SERVICE_WIN32_OWN_PROCESS,SERVICE_AUTO_START,SERVICE_ERROR_NORMAL,command.c_str(),nullptr,nullptr,nullptr,
        L"LocalSystem",nullptr),CloseServiceHandle);
    Win(service!=nullptr,L"Cannot register manager. An existing service will not be overwritten");
    try{
        wchar_t detail[]=L"Validates and relocates explicitly enrolled FileSync Client sources.";
        SERVICE_DESCRIPTIONW description{detail};
        Win(ChangeServiceConfig2W(service.get(),SERVICE_CONFIG_DESCRIPTION,&description),L"Cannot set service description");
        Win(StartServiceW(service.get(),0,nullptr),L"Cannot start FileSync Manager");
    }catch(...){DeleteService(service.get());throw;}
    wprintf(L"FileSync Manager registered at %ls. Use --enroll for each managed source.\n",image.c_str());
}
void Uninstall(){
    auto service=OpenServiceByName(managerName,SERVICE_QUERY_CONFIG|SERVICE_QUERY_STATUS|SERVICE_STOP|DELETE);
    Require(Equal(ScmConfig(service.get()).image,L"\""+Image()+L"\" --service"),
        L"Use the registered manager executable for removal");
    Stop(service.get());
    Win(DeleteService(service.get()),L"Cannot remove manager");
    wprintf(L"Manager removed. Client services, identities and WAL retained.\n");
}
int Command(int argc,wchar_t** argv){
    const Text cmd=argc>=2?argv[1]:L"";
    if(argc==2&&cmd==L"--service"){
        SERVICE_TABLE_ENTRYW table[]={{const_cast<LPWSTR>(managerName),MainService},{nullptr,nullptr}};
        Win(StartServiceCtrlDispatcherW(table),L"Service dispatcher unavailable");
        return 0;
    }
    if(argc==2&&(cmd==L"--list"||cmd==L"--check")){
        int failures=0;
        for(auto& id:WorkerIds()){
            try{
                Worker w(id,false);
                w.Validate();
                wprintf(L"%ls  %ls  %ls  %ls\n",id.c_str(),w.enabled?L"managed":L"unmanaged",
                    w.path.c_str(),Get(w.key.get(),L"ManagerNote",false).c_str());
                if(cmd==L"--check"){
                    CheckOverlap(id,w.path);
                    if(w.enabled){
                        auto match=w.byId?Normalize(LocateDirectory(w.path,w.folderId,w.id)):Select(FindCandidates(Normalize(w.scope),id),{},w.scope);
                        Require(ReadIdentity(match)==id,L"Source identity marker differs");
                        CheckOverlap(id,match);
                        Pinned pin;
                        const auto verified=pin.Source(match,w.folderMode);
                        Require(verified==w.folderId || fsyn::source_retry::SameReference(verified,w.folderId),L"Mapping must be confirmed manually");
                        Require(pin.TrustedImage(w.Exe(match),true)==w.expectedHash,L"Image changed");
                        wprintf(L"  Verified %ls\n",match.c_str());
                    }
                }
            }catch(const Problem& e){++failures;fwprintf(stderr,L"%ls: %ls\n",id.c_str(),ErrorNote(e).c_str());}
        }
        return failures?1:0;
    }
    if(cmd==L"--install"||cmd==L"--uninstall"||cmd==L"--enroll"||cmd==L"--forget"||cmd==L"--rebind"){
        Require(IsUserAnAdmin()!=FALSE,L"Use an elevated administrator terminal",ERROR_ACCESS_DENIED);
        if(argc==2&&cmd==L"--install"){Guard lock;Install();return 0;}
        if(argc==2&&cmd==L"--uninstall"){Uninstall();return 0;}
        if((argc==4&&cmd==L"--enroll")||(argc==3&&cmd==L"--forget")||(argc==5&&cmd==L"--rebind")){
            Guard lock;
            Worker w(exe::Fold(argv[2]),true);
            if(Number(w.key.get(),L"ManagerJournal")){
                Recover(w);
                throw Problem{ERROR_RETRY,L"Recovered incomplete move. Verify original configuration first"};
            }
            if(cmd==L"--enroll")Enroll(w,Normalize(argv[3]));
            else if(cmd==L"--rebind")Rebind(w,Normalize(argv[3]),Normalize(argv[4]),false);
            else{
                SetNum(w.key.get(),L"ManagerEnabled",0);
                Flush(w.key.get());
                wprintf(L"Manager opt-in removed. Source identity and settings preserved.\n");
            }
            return 0;
        }
    }
    wprintf(L"FileSync Manager (Windows x64)\n"
        L"  --list | --check                     Show workers / validate sources without changes\n"
        L"  --install | --uninstall              Register or remove Manager at its permanent location\n"
        L"  --enroll ID SCOPE                    Approve this worker and its local NTFS parent\n"
        L"  --rebind ID NEW_FOLDER NEW_SCOPE     Confirm a move, including a changed volume\n"
        L"  --forget ID                          Stop managing a source, retain its registration\n"
        L"An elevated administrator terminal is required. See README.md before enrollment.\n");
    return argc==1||cmd==L"--help"?0:1;
}
#endif
} // namespace filesync_manager

#ifndef FILESYNC_EMBEDDED_MANAGER
int wmain(int argc,wchar_t** argv){
    using namespace filesync_manager;
    int rc=1;
    try{rc=Command(argc,argv);}
    catch(const Problem& e){fwprintf(stderr,L"%ls (Windows error %lu)\n",e.message.c_str(),e.code);}
    catch(...){fwprintf(stderr,L"Manager operation failed. Check --list and --check.\n");}
    StopReports();
    return rc;
}
#endif
