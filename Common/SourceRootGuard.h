#pragma once
#include <windows.h>
#include <cwchar>
#include <cstring>
#include <string>
#include <memory>

namespace fsyn::source_retry {
// Must match the ManagerFolderId captured by the administrator. A pathname
// alone is not evidence of identity after an external rename/replacement.
inline std::wstring FolderId(const BY_HANDLE_FILE_INFORMATION& f){
    wchar_t id[41]{};
    swprintf_s(id,41,L"%08X%08X%08X%08X%08X",
        unsigned(f.dwVolumeSerialNumber),unsigned(f.nFileIndexHigh),unsigned(f.nFileIndexLow),
        unsigned(f.ftCreationTime.dwHighDateTime),unsigned(f.ftCreationTime.dwLowDateTime));
    return id;
}
// Creation time is mutable on a directory mirrored by another Server.
// A matching reference is only sufficient with independent proof: a pinned
// session handle, or the enrolled 64-byte marker on the same directory.
inline bool SameReference(const std::wstring& current,const std::wstring& expected){
    return current.size()==40 && expected.size()==40 &&
        current.compare(0,24,expected,0,24)==0 && current.find_first_not_of(L'0',8)<24;
}
inline DWORD CheckMarker(const std::wstring& directory,const std::string& source);
inline DWORD CheckHandle(HANDLE h,const std::wstring& expectedId,
                         const std::wstring& directory={},const std::string& source={},
                         HANDLE pinned=nullptr){
    BY_HANDLE_FILE_INFORMATION f{};
    if(!GetFileInformationByHandle(h,&f))return GetLastError();
    if(!(f.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY))return ERROR_DIRECTORY;
    if(!expectedId.empty()){
        if(f.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)return ERROR_REPARSE_POINT_ENCOUNTERED;
        const auto actual=FolderId(f);
        if(actual!=expectedId){
            if(!SameReference(actual,expectedId))return ERROR_FILE_INVALID;
            if(pinned){
                BY_HANDLE_FILE_INFORMATION original{};
                if(!GetFileInformationByHandle(pinned,&original) || FolderId(original)!=actual)
                    return ERROR_FILE_INVALID;
            }else if(directory.empty() || source.size()!=64 || CheckMarker(directory,source)!=ERROR_SUCCESS){
                return ERROR_FILE_INVALID;
            }
        }
    }
    return ERROR_SUCCESS;
}
// A desktop Client has no registered ID. On a local fixed NTFS drive
// remember the opened folder for this run only. Never auto-select a new
// location, or persist it as an enrolled identity.
inline std::wstring SessionFolderId(const std::wstring& directory,std::shared_ptr<void>* pin=nullptr){
    if(directory.size()<3||directory[1]!=L':')return {};
    wchar_t drive[]{directory[0],L':',L'\\',0},fs[32]{};
    if(GetDriveTypeW(drive)!=DRIVE_FIXED||
       !GetVolumeInformationW(drive,nullptr,0,nullptr,nullptr,nullptr,fs,_countof(fs))||
       _wcsicmp(fs,L"NTFS"))return {};
    HANDLE h=CreateFileW(directory.c_str(),FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if(h==INVALID_HANDLE_VALUE)return {};
    BY_HANDLE_FILE_INFORMATION f{};
    const std::shared_ptr<void> held(h,[](HANDLE handle){CloseHandle(handle);});
    const bool ok=GetFileInformationByHandle(h,&f)!=FALSE;
    if(!ok||!(f.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)||
       (f.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)||!(f.nFileIndexHigh||f.nFileIndexLow))return {};
    if(pin)*pin=held;
    return FolderId(f);
}
// Manager-created markers are 64 ASCII bytes. Validate independently of
// the stable path label before accepting a managed service configuration.
inline DWORD CheckMarker(const std::wstring& directory,const std::string& source){
    const auto name=directory+L"\\.FileSyncIdentity";
    HANDLE h=CreateFileW(name.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
        nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if(h==INVALID_HANDLE_VALUE)return GetLastError();
    BY_HANDLE_FILE_INFORMATION f{};
    DWORD n=0;char id[65]{};
    const bool ok=GetFileInformationByHandle(h,&f)&&f.nNumberOfLinks==1&&
        !(f.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY))&&
        !f.nFileSizeHigh&&f.nFileSizeLow==64&&ReadFile(h,id,64,&n,nullptr)&&n==64;
    CloseHandle(h);
    return ok&&source.size()==64&&_strnicmp(id,source.c_str(),64)==0?ERROR_SUCCESS:ERROR_FILE_INVALID;
}
inline DWORD ProbeDirectory(const std::wstring& directory,const std::wstring& expectedId,
                            const std::string& source={},HANDLE pinned=nullptr){
    const auto flags=FILE_FLAG_BACKUP_SEMANTICS | (expectedId.empty()?0:FILE_FLAG_OPEN_REPARSE_POINT);
    HANDLE h=CreateFileW(directory.c_str(),FILE_LIST_DIRECTORY|FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,flags,nullptr);
    if(h==INVALID_HANDLE_VALUE)return GetLastError();
    DWORD error=ERROR_SUCCESS;
    try{error=CheckHandle(h,expectedId,directory,source,pinned);}catch(...){error=ERROR_OUTOFMEMORY;}
    CloseHandle(h);
    return error;
}
}
