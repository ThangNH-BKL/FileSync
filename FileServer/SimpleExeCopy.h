#pragma once
// V8.6.33.1: copy one chosen EXE to fixed FileClient.exe destinations.
#include "ExeCopyWin.h"
#include "Util.h"
#include <shlobj.h>
#include <filesystem>
#include <functional>
#include <fstream>
#include <cwchar>
#pragma comment(lib,"Shell32.lib")

namespace fsyn { namespace exe_copy {

struct Target {
    std::string hostKey,ip,watchRoot;
    std::wstring root,unc,status=L"NOT CHECKED",detail;
    bool online=false;
    bool centralManaged=false;
};
inline Target MakeTarget(const std::string& hostKey,const std::string& ip,
                         const std::string& watchRoot,bool online,bool centralManaged=false) {
    Target target;
    target.hostKey=hostKey;target.ip=ip;target.watchRoot=watchRoot;target.online=online;
    target.root=NormalizeRoot(Utf8ToWide(watchRoot));
    target.centralManaged=centralManaged;
    if(centralManaged) {
        target.status=L"MANAGED SERVICE";
        target.detail=L"Update FileClientControl.exe on this Client PC. All managed sources share that executable.";
        return target;
    }
    target.unc=UncRoot(ip,target.root);
    if(target.unc.empty()){target.status=L"BLOCKED";target.detail=L"UNSUPPORTED_PATH: an IPv4 HostKey with an absolute Client folder is required.";}
    else if(!online) {
        target.status=L"OFFLINE - REVIEW PATH";
        target.detail=L"Historical Client folder: review the HostKey and UNC destination before Copy. A running Client must reconnect for Server to request safe Exit.";
    }
    return target;
}
inline std::wstring NativeError(DWORD code) {
    if(!code)return {};
    wchar_t buffer[2048]{};
    const DWORD n=FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM|FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,code,0,buffer,static_cast<DWORD>(_countof(buffer)),nullptr);
    std::wstring message=n?std::wstring(buffer,n):std::wstring();
    for(auto& c:message)if(c<L' ')c=L' ';
    while(!message.empty()&&message.back()==L' ')message.pop_back();
    return L"Win32 "+std::to_wstring(code)+(message.empty()?std::wstring():L": "+message);
}
inline std::wstring PathError(const wchar_t* operation,const std::wstring& path,DWORD code) {
    return std::wstring(operation)+L" | "+path+L" | "+NativeError(code);
}
struct Source {
    std::wstring path,detail;
    Handle file;
    Digest hash{};
    uint64_t bytes=0;
};
namespace detail {
inline bool ReadAt(HANDLE file,uint64_t offset,void* data,DWORD size) {
    LARGE_INTEGER where{};where.QuadPart=static_cast<LONGLONG>(offset);
    if(!SetFilePointerEx(file,where,nullptr,FILE_BEGIN))return false;
    DWORD total=0;
    while(total<size) {
        DWORD read=0;
        if(!ReadFile(file,static_cast<BYTE*>(data)+total,size-total,&read,nullptr)||!read)return false;
        total+=read;
    }
    return true;
}
inline bool BasicExe(HANDLE file,uint64_t bytes) {
    if(bytes<sizeof(IMAGE_DOS_HEADER)||bytes>MaxExeBytes)return false;
    IMAGE_DOS_HEADER dos{};
    if(!ReadAt(file,0,&dos,sizeof(dos))||dos.e_magic!=IMAGE_DOS_SIGNATURE||
       dos.e_lfanew<static_cast<LONG>(sizeof(dos)))return false;
    const uint64_t offset=static_cast<uint64_t>(dos.e_lfanew);
    if(offset>bytes||sizeof(IMAGE_NT_HEADERS64)>bytes-offset)return false;
    IMAGE_NT_HEADERS64 nt{};
    if(!ReadAt(file,offset,&nt,sizeof(nt))||nt.Signature!=IMAGE_NT_SIGNATURE||
       nt.FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64||
       nt.OptionalHeader.Magic!=IMAGE_NT_OPTIONAL_HDR64_MAGIC||
       nt.FileHeader.SizeOfOptionalHeader!=sizeof(IMAGE_OPTIONAL_HEADER64)||
       !(nt.FileHeader.Characteristics&IMAGE_FILE_EXECUTABLE_IMAGE)||
       (nt.FileHeader.Characteristics&IMAGE_FILE_DLL)||
       !nt.FileHeader.NumberOfSections||nt.FileHeader.NumberOfSections>96)return false;
    const uint64_t sections=offset+sizeof(DWORD)+sizeof(IMAGE_FILE_HEADER)+nt.FileHeader.SizeOfOptionalHeader;
    const uint64_t sectionBytes=static_cast<uint64_t>(nt.FileHeader.NumberOfSections)*sizeof(IMAGE_SECTION_HEADER);
    if(sections>bytes||sectionBytes>bytes-sections||
       sections+sectionBytes>nt.OptionalHeader.SizeOfHeaders||nt.OptionalHeader.SizeOfHeaders>bytes)return false;
    for(WORD i=0;i<nt.FileHeader.NumberOfSections;++i) {
        IMAGE_SECTION_HEADER section{};
        if(!ReadAt(file,sections+static_cast<uint64_t>(i)*sizeof(section),&section,sizeof(section)))return false;
        if(section.SizeOfRawData) {
            const uint64_t start=section.PointerToRawData,length=section.SizeOfRawData;
            if(start<nt.OptionalHeader.SizeOfHeaders||start>bytes||length>bytes-start)return false;
        }
    }
    return true;
}
struct Snapshot {
    Handle guard,old;
    Record record{};
    Digest oldHash{};
    bool exclusive=false;
};
inline bool SharingBusy(DWORD error) {
    return error==ERROR_SHARING_VIOLATION||error==ERROR_LOCK_VIOLATION;
}
inline bool SnapshotTarget(Target& target,Snapshot& state) {
    if(target.centralManaged) return false;
    target.status=L"BLOCKED";
    if(target.unc.empty()||!PlainRoot(target.unc)) {
        target.detail=PathError(L"UNC_FOLDER_UNAVAILABLE",target.unc,GetLastError());return false;
    }
    const auto logs=target.unc+L"\\Logs",guardPath=GuardPath(target.unc);
    if(!PlainRoot(logs)||!PlainPath(guardPath,false)) {
        target.detail=L"INITIAL_INSTALL_REQUIRED: this Client has no usable copy/Exit record. Install the V8.6.33.1 patched Client once and open it. The original V8.6.33 cannot receive the new Exit command. | "+guardPath;
        return false;
    }
    if(!PlainPath(ExePath(target.unc),false)) {
        target.detail=PathError(L"CLIENT_EXE_UNAVAILABLE",ExePath(target.unc),GetLastError());return false;
    }
    Digest root{};
    if(!RootDigest(target.root,root)){target.detail=L"CLIENT_ROOT_INVALID";return false;}
    state.guard=OpenRead(guardPath,0);
    state.exclusive=static_cast<bool>(state.guard);
    if(!state.guard)state.guard=OpenRead(guardPath,FILE_SHARE_READ|FILE_SHARE_WRITE);
    if(!state.guard) {
        target.detail=PathError(L"CLIENT_RECORD_UNREADABLE",guardPath,GetLastError());return false;
    }
    if(!ReadRecord(state.guard.h,state.record)||state.record.root!=root) {
        target.detail=L"CLIENT_RECORD_MISMATCH: the UNC folder does not identify this Client root, or the record is incomplete.";return false;
    }
    if(!state.exclusive&&IsStoppedRecord(state.record)) {
        // A tray instance can briefly read the guard between our two opens.
        // A stopped receipt still requires an exclusive handle on the same record.
        state.guard.reset();
        const auto deadline=GetTickCount64()+2000;
        do {
            state.guard=OpenRead(guardPath,0);
            if(state.guard||!SharingBusy(GetLastError()))break;
            Sleep(100);
        } while(GetTickCount64()<deadline);
        Record confirmed{};
        if(!state.guard||!ReadRecord(state.guard.h,confirmed)||!SameRecord(confirmed,state.record)) {
            target.detail=L"SAFE_EXIT_UNCONFIRMED: the stopped Client record is busy or changed; retry after refreshing HostKeys.";
            return false;
        }
        state.exclusive=true;
    }
    if(state.exclusive?!IsStoppedRecord(state.record):state.record.kind!=Kind::Running) {
        target.detail=L"SAFE_EXIT_UNCONFIRMED: no clean Exit proof. Open the patched Client and use Exit normally before copying.";return false;
    }
    state.old=OpenRead(ExePath(target.unc));
    if(!state.old||!Hash(state.old.h,state.oldHash)) {
        target.detail=L"CLIENT_EXE_READ_FAILED: cannot read/lock the current FileClient.exe (limit 128 MiB).";return false;
    }
    target.status=state.exclusive?L"STOPPED_READY":L"RUNNING_READY";
    target.detail=state.exclusive?L"Clean Exit record; Client process guard is released.":
                                 L"Client is running; Server will request its normal safe Exit.";
    return true;
}
inline bool WriteProbe(Target& target) {
    Id id{};
    if(!Random(id)){target.detail=L"PROBE_ID_FAILED";return false;}
    const auto path=target.unc+L"\\Logs\\FileSync.ExeCopy.probe."+Hex(id.data(),id.size());
    auto probe=CreateNew(path);
    if(!probe){target.detail=PathError(L"UNC_WRITE_FAILED",path,GetLastError());return false;}
    probe.reset();
    if(!DeleteFileW(path.c_str())) {
        target.detail=PathError(L"UNC_DELETE_FAILED: remove this empty probe after fixing permissions",path,GetLastError());return false;
    }
    return true;
}
inline std::wstring BackupDirectory(const Id& id) {
    wchar_t local[MAX_PATH]{};
    if(FAILED(SHGetFolderPathW(nullptr,CSIDL_LOCAL_APPDATA,nullptr,SHGFP_TYPE_CURRENT,local)))return {};
    const auto folder=std::filesystem::path(local)/L"FileSync"/L"ExeCopy"/L"Backups"/Hex(id.data(),id.size());
    std::error_code error;
    if(!std::filesystem::create_directories(folder,error)||error||!PlainRoot(folder.wstring()))return {};
    return folder.wstring();
}
inline Handle CreateSourceSnapshot() {
    wchar_t local[MAX_PATH]{};
    if(FAILED(SHGetFolderPathW(nullptr,CSIDL_LOCAL_APPDATA,nullptr,SHGFP_TYPE_CURRENT,local)))return {};
    const auto folder=std::filesystem::path(local)/L"FileSync"/L"ExeCopy"/L"SourceCache";
    std::error_code error;
    std::filesystem::create_directories(folder,error);
    if(error||!PlainRoot(folder.wstring()))return {};
    Id id{};if(!Random(id))return {};
    const auto path=folder/(Hex(id.data(),id.size())+L".tmp");
    Handle file(CreateFileW(path.c_str(),GENERIC_READ|GENERIC_WRITE|DELETE,0,nullptr,
        CREATE_NEW,FILE_ATTRIBUTE_TEMPORARY|FILE_FLAG_DELETE_ON_CLOSE|FILE_FLAG_SEQUENTIAL_SCAN,nullptr));
    if(file&&!PlainHandle(file.h))file.reset();
    return file;
}
struct OwnedStage {
    std::wstring path;
    bool owned=false,keep=false;
    ~OwnedStage(){if(owned&&!keep)DeleteFileW(path.c_str());}
};
struct OwnedIntent {
    Target* target=nullptr;
    std::wstring path;
    bool owned=false;
    ~OwnedIntent() noexcept {
        if(!owned||DeleteFileW(path.c_str()))return;
        const DWORD error=GetLastError();
        if(error==ERROR_FILE_NOT_FOUND||error==ERROR_PATH_NOT_FOUND)return;
        // An already accepted Client holds this exact intent until process
        // death. Report a retained file instead of pretending a late accepted
        // Exit has been cancelled. No other job's intent is ever removed.
        try {
            if(target)target->detail+=L" | Intent retained (Client may already be stopping): "+
                path+L" | "+NativeError(error);
        }catch(...){} // cleanup diagnostics must not terminate the Server
    }
};
inline bool SamePaths(const Target& target) {
    return PlainRoot(target.unc)&&PlainRoot(target.unc+L"\\Logs")&&
           PlainPath(GuardPath(target.unc),false)&&PlainPath(ExePath(target.unc),false);
}
} // namespace detail

inline bool OpenSource(const std::wstring& path,Source& source) {
    source=Source{};source.path=path;
    const auto extension=std::filesystem::path(path).extension().wstring();
    if(_wcsicmp(extension.c_str(),L".exe")!=0) {
        source.detail=L"SELECT_EXE: choose the new FileClient executable.";return false;
    }
    auto original=OpenRead(path);
    if(!original) {
        source.detail=PathError(L"SOURCE_OPEN_FAILED: cannot read/lock a regular single-link EXE",path,GetLastError());return false;
    }
    LARGE_INTEGER length{};
    if(!GetFileSizeEx(original.h,&length)||length.QuadPart<=0||
       static_cast<uint64_t>(length.QuadPart)>MaxExeBytes) {
        source.detail=L"SOURCE_SIZE_INVALID: the EXE must be nonempty and no larger than 128 MiB.";return false;
    }
    source.bytes=static_cast<uint64_t>(length.QuadPart);
    if(!detail::BasicExe(original.h,source.bytes)) {
        source.detail=L"SOURCE_NOT_X64_EXE: select a complete Release x64 application EXE.";return false;
    }
    if(!Hash(original.h,source.hash)) {
        source.detail=L"SOURCE_READ_FAILED: could not read the complete selected EXE.";return false;
    }
    // Freeze exactly the bytes selected at Browse. Release the original file
    // before Exit/copy, including when it is itself a target or an SMB alias.
    // The cache never executes and Windows deletes it when this handle closes.
    auto snapshot=detail::CreateSourceSnapshot();
    Digest copied{};
    if(!snapshot||!CopyHandle(original.h,snapshot.h)||!Hash(snapshot.h,copied)||copied!=source.hash) {
        source.detail=L"SOURCE_SNAPSHOT_FAILED: cannot retain a complete local Server copy. Check free space/access in LocalAppData\\FileSync\\ExeCopy.";return false;
    }
    source.file=std::move(snapshot);
    source.detail = L"SHA-256: " + Hex(source.hash.data(), source.hash.size());
    return true;
}
inline bool Probe(Target& target) {
    detail::Snapshot snapshot;
    if(!detail::SnapshotTarget(target,snapshot))return false;
    if(!detail::WriteProbe(target)){target.status=L"BLOCKED";return false;}
    target.detail+=L" UNC create/delete permission confirmed.";return true;
}

// The callback only queues a bounded request on the matched live TCP session.
// Copy waits for the independent local clean-stop record and process guard.
using ExitRequester=std::function<bool(const Target&,const Record&,std::wstring&)>;
inline bool Copy(Target& target,const Source& source,const ExitRequester& requestExit) {
    if(!source.file||!source.bytes||source.bytes>MaxExeBytes) {
        target.status=L"BLOCKED";target.detail=L"SOURCE_NOT_READY: Browse a readable EXE first.";return false;
    }
    detail::Snapshot snapshot;
    if(!detail::SnapshotTarget(target,snapshot))return false;
    target.status=L"BLOCKED";
    if(!detail::WriteProbe(target))return false;
    Id job{};
    if(!Random(job)){target.detail=L"COPY_JOB_ID_FAILED";return false;}
    const auto backupDir=detail::BackupDirectory(job);
    if(backupDir.empty()){target.detail=L"BACKUP_DIRECTORY_FAILED: cannot create a local Server backup folder.";return false;}
    const auto backup=backupDir+L"\\FileClient.old.exe";
    Digest verifiedHash{};
    auto backupFile=CreateNew(backup);
    if(!backupFile||!CopyHandle(snapshot.old.h,backupFile.h)||
       !Hash(backupFile.h,verifiedHash)||verifiedHash!=snapshot.oldHash) {
        target.detail=L"BACKUP_FAILED: Client remains unchanged. | "+backup;return false;
    }
    backupFile.reset();
    {
        std::ofstream note(std::filesystem::path(backupDir)/L"target.txt",std::ios::binary);
        note<<"HostKey: "<<target.hostKey<<"\r\nDestination: "<<WideToUtf8(ExePath(target.unc))
            <<"\r\nOriginal SHA256: "<<WideToUtf8(Hex(snapshot.oldHash.data(),snapshot.oldHash.size()))
            <<"\r\nSelected SHA256: "<<WideToUtf8(Hex(source.hash.data(),source.hash.size()))<<"\r\n";
        note.flush();
        if(!note){target.detail=L"BACKUP_NOTE_FAILED | "+backup;return false;}
    }
    detail::OwnedStage stage{StagePath(target.unc, job)};
    auto output=CreateNew(stage.path);
    if(!output){target.detail=PathError(L"STAGE_CREATE_FAILED",stage.path,GetLastError())+L" | Backup: "+backup;return false;}
    stage.owned=true;
    if(!CopyHandle(source.file.h,output.h)||!Hash(output.h,verifiedHash)||verifiedHash!=source.hash) {
        target.detail=L"STAGE_COPY_FAILED: incomplete/mismatching copy; Client has not been asked to Exit. | Backup: "+backup;return false;
    }
    output.reset();
    auto staged=OpenRead(stage.path);
    if(!staged||!Hash(staged.h,verifiedHash)||verifiedHash!=source.hash) {
        target.detail=L"STAGE_READBACK_FAILED: Client has not been asked to Exit. | Backup: "+backup;return false;
    }
    Record observed{};
    if(!detail::SamePaths(target)||!ReadRecord(snapshot.guard.h,observed)||
       !SameRecord(observed,snapshot.record)) {
        target.detail=L"CLIENT_INSTANCE_CHANGED: retry after refreshing HostKeys. | Backup: "+backup;return false;
    }
    Record expected=snapshot.record;
    detail::OwnedIntent intent;
    intent.target=&target;
    if(!snapshot.exclusive) {
        expected.kind=Kind::Request;expected.job=job;
        intent.path=IntentPath(target.unc,job);
        auto requestFile=CreateNew(intent.path);
        if(!requestFile) {
            target.status=L"EXIT_REQUEST_FAILED";
            target.detail=PathError(L"EXIT_INTENT_CREATE_FAILED",intent.path,GetLastError())+
                L" | Backup: "+backup;return false;
        }
        intent.owned=true;
        if(!WriteRecord(requestFile.h,expected)) {
            target.status=L"EXIT_REQUEST_FAILED";
            target.detail=L"EXIT_INTENT_WRITE_FAILED: no TCP Exit was requested. | "+intent.path+
                L" | Backup: "+backup;return false;
        }
        requestFile.reset(); // the Client must be able to read and hold it
        std::wstring error;
        if(!requestExit||!requestExit(target,expected,error)) {
            target.status=L"EXIT_REQUEST_FAILED";
            target.detail=L"Client has not confirmed a safe Exit. "+error+L" | Backup: "+backup;return false;
        }
        snapshot.guard.reset();snapshot.old.reset();
        target.status=L"WAITING_SAFE_EXIT";
        const auto deadline=GetTickCount64()+120000;
        while(GetTickCount64()<deadline) {
            snapshot.guard=OpenRead(GuardPath(target.unc),0);
            if(snapshot.guard)break;
            Sleep(250);
        }
        snapshot.exclusive=static_cast<bool>(snapshot.guard);
        if(!snapshot.guard||!ReadRecord(snapshot.guard.h,observed)||!MatchingStop(observed,expected)) {
            target.status=L"EXIT_UNCONFIRMED";
            target.detail=L"No matching clean Exit record within the wait. FileClient.exe was not replaced. Check the Client's stop/WAL log. | Backup: "+backup;return false;
        }
    }
    // Holding this guard prevents a patched Client from starting during copy.
    const auto stoppedAt=GetTickCount64();
    Sleep(static_cast<DWORD>(MinStoppedDelayMs));
    snapshot.old.reset();
    const auto destinationPath=ExePath(target.unc);
    const auto deadline=GetTickCount64()+10000;
    Handle destination;
    do {
        destination.reset(CreateFileW(destinationPath.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,
            OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN,nullptr));
        // The exclusive guard stays held while tray instances exit. Never
        // retry replacement itself because its result may be ambiguous.
        if(destination||!detail::SharingBusy(GetLastError()))break;
        Sleep(125);
    } while(GetTickCount64()<deadline);
    Digest oldNow{},stagedNow{};
    if(!destination||!PlainHandle(destination.h)||!detail::SamePaths(target)||
       !ReadRecord(snapshot.guard.h,observed)||!Hash(destination.h,oldNow)||
       !Hash(staged.h,stagedNow)||
       !CanReplace(observed,expected,snapshot.exclusive,oldNow==snapshot.oldHash,
                   stagedNow==source.hash,GetTickCount64()-stoppedAt)) {
        target.status=L"COPY_BLOCKED";
        target.detail=L"FINAL_CHECK_FAILED: Client/EXE still in use, identity changed, or bytes differ. FileClient.exe was not replaced. | Backup: "+backup;return false;
    }
    destination.reset();staged.reset();
    // Never fall back to truncating the existing EXE. The stage is complete,
    // flushed, read back and in the same share before this single replacement.
    target.status=L"COPY_UNCERTAIN";
    if(!ReplaceFileW(ExePath(target.unc).c_str(),stage.path.c_str(),nullptr,0,nullptr,nullptr)) {
        stage.keep=true; // Preserve recovery files on ambiguous ReplaceFile failures.
        target.detail=PathError(L"REPLACE_FAILED",ExePath(target.unc),GetLastError())+
            L" | Backup: "+backup+L" | Staged file if present: "+stage.path;return false;
    }
    stage.owned=false;
    auto installed=OpenRead(ExePath(target.unc));
    if(!installed||!Hash(installed.h,verifiedHash)||verifiedHash!=source.hash) {
        target.detail=L"COPY_READBACK_FAILED: replacement was attempted but final bytes were not confirmed. | Backup: "+backup;return false;
    }
    target.status=L"COPIED";
    target.detail = L"FileClient.exe copied and verified. | Backup: " + backup;
    return true;
}
}} // namespace fsyn::exe_copy
