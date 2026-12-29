#pragma once
// Compile-only Win32 declarations to syntax-check WinSingleInstance.h on Linux.
// NOT shipped in any Visual Studio include path; never used for real execution.
#include <cstddef>
#include <cstdint>
#include <cwchar>
#ifndef CALLBACK
#define CALLBACK
#endif
using DWORD = std::uint32_t;
using SOCKET = std::uintptr_t;
using UINT = unsigned int;
using BOOL = int;
using ULONG_PTR = std::uintptr_t;
using LPARAM = std::intptr_t;
using LPVOID = void*;
using HANDLE = void*;
using HWND = void*;
using LPCWSTR = const wchar_t*;
constexpr BOOL TRUE=1,FALSE=0;
constexpr DWORD INVALID_FILE_ATTRIBUTES = ~DWORD(0);
#define INVALID_HANDLE_VALUE (reinterpret_cast<HANDLE>(-1))
constexpr DWORD FILE_SHARE_READ=1,FILE_SHARE_WRITE=2,FILE_SHARE_DELETE=4;
constexpr DWORD OPEN_EXISTING=3,FILE_FLAG_BACKUP_SEMANTICS=0x02000000;
constexpr DWORD CREATE_NEW=1,GENERIC_WRITE=0x40000000;
constexpr DWORD FILE_ATTRIBUTE_NORMAL=0x80,FILE_ATTRIBUTE_DIRECTORY=0x10,FILE_ATTRIBUTE_REPARSE_POINT=0x400;
constexpr DWORD FILE_NAME_NORMALIZED=0;
constexpr DWORD PROCESS_QUERY_LIMITED_INFORMATION=0x1000;
constexpr DWORD SYNCHRONIZE=0x100000,PROCESS_TERMINATE=1;
constexpr DWORD ERROR_ALREADY_EXISTS=183,ERROR_TIMEOUT=1460;
constexpr DWORD WAIT_OBJECT_0=0,WAIT_ABANDONED=128,WAIT_TIMEOUT=258;
constexpr UINT MB_OK=0,MB_ICONERROR=0x10,MB_ICONWARNING=0x30,MB_ICONINFORMATION=0x40;
constexpr UINT MB_ICONQUESTION=0x20,MB_YESNO=4,MB_DEFBUTTON2=0x100;
constexpr int IDYES=6;
UINT RegisterWindowMessageW(LPCWSTR);
DWORD GetModuleFileNameW(HANDLE,wchar_t*,DWORD);
HANDLE CreateFileW(LPCWSTR,DWORD,DWORD,LPVOID,DWORD,DWORD,HANDLE);
DWORD GetFinalPathNameByHandleW(HANDLE,wchar_t*,DWORD,DWORD);
BOOL CloseHandle(HANDLE);
HANDLE OpenProcess(DWORD,BOOL,DWORD);
BOOL QueryFullProcessImageNameW(HANDLE,DWORD,wchar_t*,DWORD*);
HANDLE CreateMutexW(LPVOID,BOOL,LPCWSTR);
DWORD WaitForSingleObject(HANDLE,DWORD);
DWORD GetLastError();
void SetLastError(DWORD);
int MessageBoxW(HWND,LPCWSTR,LPCWSTR,UINT);
void Sleep(DWORD);
BOOL PostMessageW(HWND,UINT,ULONG_PTR,LPARAM);
BOOL TerminateProcess(HANDLE,UINT);
HANDLE GetCurrentProcess();
DWORD GetCurrentProcessId();
BOOL IsWindow(HWND);
BOOL SetPropW(HWND,LPCWSTR,HANDLE);
HANDLE RemovePropW(HWND,LPCWSTR);
HANDLE GetPropW(HWND,LPCWSTR);
DWORD GetWindowThreadProcessId(HWND,DWORD*);
BOOL EnumWindows(BOOL(CALLBACK*)(HWND,LPARAM),LPARAM);
BOOL ReleaseMutex(HANDLE);
HANDLE CreateThread(LPVOID,std::size_t,DWORD(CALLBACK*)(LPVOID),LPVOID,DWORD,DWORD*);
int _wcsicmp(const wchar_t*,const wchar_t*);

BOOL WriteFile(HANDLE,const void*,DWORD,DWORD*,LPVOID);
BOOL FlushFileBuffers(HANDLE);
DWORD GetFileAttributesW(LPCWSTR);

constexpr DWORD ERROR_FILE_NOT_FOUND=2,ERROR_PATH_NOT_FOUND=3;
BOOL CreateDirectoryW(LPCWSTR,LPVOID);

constexpr DWORD FILE_WRITE_ATTRIBUTES=0x100,FILE_READ_ATTRIBUTES=0x80,DELETE=0x10000;
constexpr DWORD FILE_FLAG_OPEN_REPARSE_POINT=0x00200000;
constexpr DWORD FILE_ATTRIBUTE_READONLY=1,FILE_ATTRIBUTE_SYSTEM=4,FILE_ATTRIBUTE_OFFLINE=0x1000,FILE_ATTRIBUTE_DEVICE=0x40;
constexpr DWORD ERROR_NO_MORE_FILES=18;
struct FILETIME { DWORD dwLowDateTime,dwHighDateTime; };
struct BY_HANDLE_FILE_INFORMATION { DWORD dwFileAttributes;FILETIME ftCreationTime,ftLastAccessTime,ftLastWriteTime;DWORD dwVolumeSerialNumber,nFileSizeHigh,nFileSizeLow,nNumberOfLinks,nFileIndexHigh,nFileIndexLow; };
struct WIN32_FIND_DATAW { DWORD dwFileAttributes;FILETIME ftCreationTime,ftLastAccessTime,ftLastWriteTime;DWORD nFileSizeHigh,nFileSizeLow;wchar_t cFileName[260]; };
struct FILE_DISPOSITION_INFO { BOOL DeleteFile; };
enum FILE_INFO_BY_HANDLE_CLASS { FileDispositionInfo };
void GetSystemTimeAsFileTime(FILETIME*);
BOOL GetFileInformationByHandle(HANDLE,BY_HANDLE_FILE_INFORMATION*);
BOOL SetFileTime(HANDLE,const FILETIME*,const FILETIME*,const FILETIME*);
BOOL SetFileInformationByHandle(HANDLE,FILE_INFO_BY_HANDLE_CLASS,LPVOID,DWORD);
HANDLE FindFirstFileW(LPCWSTR,WIN32_FIND_DATAW*);
BOOL FindNextFileW(HANDLE,WIN32_FIND_DATAW*);
BOOL FindClose(HANDLE);
constexpr int CSTR_EQUAL=2;
constexpr DWORD LCMAP_UPPERCASE=0x00000200;
#define LOCALE_NAME_INVARIANT L""
int CompareStringOrdinal(LPCWSTR,int,LPCWSTR,int,BOOL);
int LCMapStringEx(LPCWSTR,DWORD,LPCWSTR,int,wchar_t*,int,void*,void*,LPARAM);
DWORD GetLongPathNameW(LPCWSTR,wchar_t*,DWORD);
constexpr DWORD MAX_PATH=260;
DWORD GetTempPathW(DWORD,wchar_t*);

constexpr DWORD ERROR_DELETE_PENDING=303,ERROR_ACCESS_DENIED=5,ERROR_INVALID_DATA=13,GENERIC_READ=0x80000000;
constexpr DWORD CREATE_ALWAYS=2,FILE_FLAG_WRITE_THROUGH=0x80000000;
struct LARGE_INTEGER { std::int64_t QuadPart; };
struct WIN32_FILE_ATTRIBUTE_DATA { DWORD dwFileAttributes;FILETIME ftCreationTime,ftLastAccessTime,ftLastWriteTime;DWORD nFileSizeHigh,nFileSizeLow; };
struct SYSTEMTIME { unsigned short wYear,wMonth,wDayOfWeek,wDay,wHour,wMinute,wSecond,wMilliseconds; };
constexpr int GetFileExInfoStandard=0;
BOOL GetFileAttributesExW(LPCWSTR,int,WIN32_FILE_ATTRIBUTE_DATA*);
BOOL GetFileSizeEx(HANDLE,LARGE_INTEGER*);
BOOL ReadFile(HANDLE,void*,DWORD,DWORD*,LPVOID);
BOOL GetFileTime(HANDLE,FILETIME*,FILETIME*,FILETIME*);
void GetSystemTime(SYSTEMTIME*);
#include <cstdio>
template<std::size_t N, typename... Args>
int sprintf_s(char (&s)[N],const char* format,Args... args) {
    return std::snprintf(s,N,format,args...);
}
