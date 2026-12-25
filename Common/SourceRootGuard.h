#pragma once
#include <windows.h>
#include <cwchar>
#include <cstring>
#include <string>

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
inline DWORD CheckHandle(HANDLE h,const std::wstring& expectedId){
    BY_HANDLE_FILE_INFORMATION f{};
    if(!GetFileInformationByHandle(h,&f))return GetLastError();
    if(!(f.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY))return ERROR_DIRECTORY;
    if(!expectedId.empty()){
        if(f.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)return ERROR_REPARSE_POINT_ENCOUNTERED;
        if(FolderId(f)!=expectedId)return ERROR_FILE_INVALID;
    }
    return ERROR_SUCCESS;
}
// A desktop Client has no registered ID. On a local fixed NTFS drive
// remember the opened folder for this run only. Never auto-select a new
// location, or persist it as an enrolled identity.
inline std::wstring SessionFolderId(const std::wstring& directory){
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
    const bool ok=GetFileInformationByHandle(h,&f)!=FALSE;
    CloseHandle(h);
    if(!ok||!(f.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)||
       (f.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)||!(f.nFileIndexHigh||f.nFileIndexLow))return {};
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
inline DWORD ProbeDirectory(const std::wstring& directory,const std::wstring& expectedId){
    const auto flags=FILE_FLAG_BACKUP_SEMANTICS | (expectedId.empty()?0:FILE_FLAG_OPEN_REPARSE_POINT);
    HANDLE h=CreateFileW(directory.c_str(),FILE_LIST_DIRECTORY|FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,flags,nullptr);
    if(h==INVALID_HANDLE_VALUE)return GetLastError();
    DWORD error=ERROR_SUCCESS;
    try{error=CheckHandle(h,expectedId);}catch(...){error=ERROR_OUTOFMEMORY;}
    CloseHandle(h);
    return error;
}
}
