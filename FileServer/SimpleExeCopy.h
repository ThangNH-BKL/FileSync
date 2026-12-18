#pragma once
#include "DirectExeReplace.h"
#include "Util.h"
#include <sddl.h>
#include <shlobj.h>
#include <filesystem>
#pragma comment(lib, "Shell32.lib")

namespace fsyn::exe_copy {
struct Target {
    std::string ip;
    std::wstring unc, status = L"READY", detail;
    bool online = false;
};

inline Target MakeTarget(const std::string& ip, bool online) {
    Target target;
    target.ip = ip;
    target.online = online;
    if (ui_path::IsIpv4(ip))
        target.unc = L"\\\\" + Utf8ToWide(ip) + L"\\C$\\Program Files\\FileSyncClient\\FileClient.exe";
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
struct LocalResource {
    void* value=nullptr;
    ~LocalResource(){if(value)LocalFree(value);}
};

inline DWORD ProtectedAcl(PSID owner,PACL acl,DWORD changeRights) {
    if(!owner||!acl)return ERROR_ACCESS_DENIED;
    LocalResource trustedInstaller;
    if(!ConvertStringSidToSidW(L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464",
                               &trustedInstaller.value))return GetLastError();
    const auto trusted=[&](PSID sid) {
        return IsWellKnownSid(sid,WinLocalSystemSid)||IsWellKnownSid(sid,WinBuiltinAdministratorsSid)||
               EqualSid(sid,trustedInstaller.value);
    };
    if(!trusted(owner))return ERROR_ACCESS_DENIED;
    GENERIC_MAPPING mapping{FILE_GENERIC_READ,FILE_GENERIC_WRITE,FILE_GENERIC_EXECUTE,FILE_ALL_ACCESS};
    for(DWORD i=0;i<acl->AceCount;++i) {
        void* raw=nullptr;
        if(!GetAce(acl,i,&raw))return GetLastError();
        const auto& header=*static_cast<ACE_HEADER*>(raw);
        if(header.AceFlags&INHERIT_ONLY_ACE)continue;
        if(header.AceType==ACCESS_ALLOWED_CALLBACK_ACE_TYPE||
           header.AceType==ACCESS_ALLOWED_CALLBACK_OBJECT_ACE_TYPE||
           header.AceType==ACCESS_ALLOWED_OBJECT_ACE_TYPE)return ERROR_ACCESS_DENIED;
        if(header.AceType!=ACCESS_ALLOWED_ACE_TYPE)continue;
        auto& entry=*static_cast<ACCESS_ALLOWED_ACE*>(raw);
        DWORD rights=entry.Mask;
        MapGenericMask(&rights,&mapping);
        if((rights&changeRights)&&!trusted(&entry.SidStart))return ERROR_ACCESS_DENIED;
    }
    return ERROR_SUCCESS;
}

inline DWORD CheckManagedDirectory(const std::wstring& path,DWORD requiredRights) {
    Handle directory(CreateFileW(path.c_str(),READ_CONTROL|FILE_READ_ATTRIBUTES|requiredRights,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!directory)return GetLastError();
    BY_HANDLE_FILE_INFORMATION info{};
    if(!GetFileInformationByHandle(directory.h,&info))return GetLastError();
    if(!(info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY))return ERROR_DIRECTORY;
    if(info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)return ERROR_REPARSE_POINT_ENCOUNTERED;
    PACL acl=nullptr;
    PSID owner=nullptr;
    LocalResource descriptor;
    const auto result=GetSecurityInfo(directory.h,SE_FILE_OBJECT,OWNER_SECURITY_INFORMATION|DACL_SECURITY_INFORMATION,
        &owner,nullptr,&acl,nullptr,&descriptor.value);
    const DWORD mutation=DELETE|WRITE_DAC|WRITE_OWNER|FILE_DELETE_CHILD|FILE_ADD_FILE|
        FILE_ADD_SUBDIRECTORY|FILE_WRITE_EA|FILE_WRITE_ATTRIBUTES;
    return result?result:ProtectedAcl(owner,acl,mutation);
}

}
inline bool OpenSource(const std::wstring& path,Source& source) {
    source=Source{};source.path=path;
    const auto filename=std::filesystem::path(path).filename().wstring();
    if(_wcsicmp(filename.c_str(),L"FileClient.exe")!=0) {
        source.detail=L"Choose FileClient.exe from the new release.";return false;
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
    if(!BasicExe(original.h,source.bytes)) {
        source.detail=L"SOURCE_NOT_X64_EXE: select a complete Release x64 application EXE.";return false;
    }
    if(!Hash(original.h,source.hash)) {
        source.detail=L"SOURCE_READ_FAILED: could not read the complete selected EXE.";return false;
    }
    // Keep the same verified bytes for every PC in the batch.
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
inline bool Copy(Target& target, const Source& source) {
    if (target.unc.empty() || !source.file) return false;
    const auto folder = std::filesystem::path(target.unc).parent_path();
    const auto programFiles = folder.parent_path();
    auto error = detail::CheckManagedDirectory(programFiles.wstring(), 0);
    if (!error) error = detail::CheckManagedDirectory(folder.wstring(), FILE_ADD_FILE);

    std::wstring backup;
    if (!error) error = ReplaceInstalledFile(source.file.h, source.hash, target.unc,
        [] { return ERROR_SUCCESS; }, backup);
    target.status = error ? L"FAILED" : L"COPIED";
    target.detail = error ? PathError(L"Cannot replace FileClient.exe", target.unc, error) :
        L"FileClient.exe was replaced.";
    if (error == ERROR_SHARING_VIOLATION || error == ERROR_ACCESS_DENIED)
        target.detail += L" | Verify C$ administrator access and stop the FileSync services on the PC.";
    if (!backup.empty()) target.detail += L" | Backup: " + backup;
    return error == ERROR_SUCCESS;
}
}
