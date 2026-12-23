#pragma once
#include <windows.h>
#include <cwchar>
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
