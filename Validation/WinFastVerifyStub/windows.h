#pragma once
// Declarations for compile-only portability smoke. Not a Windows SDK or runtime.
#include <cstdint>
#include <cstddef>
#include <cwchar>
using DWORD=uint32_t;using BOOL=int;using HANDLE=void*;
#define INVALID_HANDLE_VALUE (reinterpret_cast<HANDLE>(-1))
constexpr BOOL FALSE=0;
constexpr DWORD GENERIC_READ=0x80000000,FILE_READ_ATTRIBUTES=0x80,FILE_SHARE_READ=1,FILE_SHARE_WRITE=2,FILE_SHARE_DELETE=4,OPEN_EXISTING=3;
constexpr DWORD FILE_ATTRIBUTE_NORMAL=0x80,FILE_ATTRIBUTE_DIRECTORY=0x10,FILE_ATTRIBUTE_REPARSE_POINT=0x400;
constexpr DWORD FILE_FLAG_OPEN_REPARSE_POINT=0x00200000,FILE_FLAG_SEQUENTIAL_SCAN=0x08000000;
constexpr DWORD FILE_NAME_NORMALIZED=0,VOLUME_NAME_DOS=0,FILE_BEGIN=0,ERROR_NOT_SUPPORTED=50,ERROR_SUCCESS=0,MAX_PATH=260;
struct FILETIME {DWORD dwLowDateTime,dwHighDateTime;};
struct LARGE_INTEGER {int64_t QuadPart;};
struct BY_HANDLE_FILE_INFORMATION {DWORD dwFileAttributes;FILETIME ftCreationTime,ftLastAccessTime,ftLastWriteTime;DWORD dwVolumeSerialNumber,nFileSizeHigh,nFileSizeLow,nNumberOfLinks,nFileIndexHigh,nFileIndexLow;};
struct FILE_BASIC_INFO {LARGE_INTEGER CreationTime,LastAccessTime,LastWriteTime,ChangeTime;DWORD FileAttributes;};
enum FILE_INFO_BY_HANDLE_CLASS{FileBasicInfo};
HANDLE CreateFileW(const wchar_t*,DWORD,DWORD,void*,DWORD,DWORD,HANDLE);
BOOL CloseHandle(HANDLE);BOOL GetFileInformationByHandle(HANDLE,BY_HANDLE_FILE_INFORMATION*);
DWORD GetFinalPathNameByHandleW(HANDLE,wchar_t*,DWORD,DWORD);int _wcsicmp(const wchar_t*,const wchar_t*);int _wcsnicmp(const wchar_t*,const wchar_t*,size_t);
int sprintf_s(char*,size_t,const char*,...);
long CompareFileTime(const FILETIME*,const FILETIME*);
BOOL SetFilePointerEx(HANDLE,LARGE_INTEGER,LARGE_INTEGER*,DWORD);
BOOL ReadFile(HANDLE,void*,DWORD,DWORD*,void*);
BOOL GetVolumePathNameW(const wchar_t*,wchar_t*,DWORD);
BOOL GetVolumeInformationW(const wchar_t*,wchar_t*,DWORD,DWORD*,DWORD*,DWORD*,wchar_t*,DWORD);
BOOL GetFileInformationByHandleEx(HANDLE,FILE_INFO_BY_HANDLE_CLASS,void*,DWORD);
BOOL DeviceIoControl(HANDLE,DWORD,void*,DWORD,void*,DWORD,DWORD*,void*);
DWORD GetLastError();
