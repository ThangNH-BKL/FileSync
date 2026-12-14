#pragma once
// Windows-only, per-machine Server / per-executable-directory Client guards.
// The first owner owns the named mutex for its *entire process lifetime*.
// A replacement requests a graceful tray Exit, waits for disk/network cleanup,
// then offers a SECOND consent before forcibly terminating a stuck old EXE.
#include <windows.h>
#include <string>
#include <vector>
#include <cstdint>
#include <cwchar>
#include "InstanceIdentity.h"

namespace fsyn { namespace win_instance {
inline UINT ExitMessage() {
    return ::RegisterWindowMessageW(L"FileSync.InstanceRequestExit.v1");
}
inline UINT OpenMessage() {
    return ::RegisterWindowMessageW(L"FileSync.InstanceRequestOpen.v1");
}
inline std::wstring ExecutableDirectory() {
    std::vector<wchar_t> buffer(512);
    for (;;) {
        const DWORD n=::GetModuleFileNameW(nullptr,buffer.data(),static_cast<DWORD>(buffer.size()));
        if (!n || buffer.size()>32768) return {};
        if (n<buffer.size()) {
            std::wstring full(buffer.data(),n);
            const auto sep=full.find_last_of(L"\\/");
            if (sep==std::wstring::npos) return {};
            std::wstring dir=full.substr(0,sep);
            // Resolve junctions/aliases when Windows permits, so two paths
            // to the same installation cannot silently bypass the guard.
            HANDLE h=::CreateFileW(dir.c_str(),0,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                    nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,nullptr);
            if (h!=INVALID_HANDLE_VALUE) {
                std::vector<wchar_t> target(32768);
                DWORD count=::GetFinalPathNameByHandleW(h,target.data(),static_cast<DWORD>(target.size()),FILE_NAME_NORMALIZED);
                ::CloseHandle(h);
                if (count && count<target.size()) dir.assign(target.data(),count);
            }
            return instance_identity::NormalizeDirectory(dir);
        }
        buffer.resize(buffer.size()*2);
    }
}
inline std::wstring CurrentExecutableBasename() {
    std::vector<wchar_t> buffer(32768);
    const DWORD n=::GetModuleFileNameW(nullptr,buffer.data(),static_cast<DWORD>(buffer.size()));
    if (!n || n>=buffer.size()) return {};
    std::wstring full(buffer.data(),n);
    const auto sep=full.find_last_of(L"\\/");
    return sep==std::wstring::npos ? full : full.substr(sep+1);
}
inline bool SameExecutableName(DWORD pid) {
    HANDLE process=::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    if (!process) return false;
    std::vector<wchar_t> buffer(32768);
    DWORD length=static_cast<DWORD>(buffer.size());
    const bool ok=::QueryFullProcessImageNameW(process,0,buffer.data(),&length)!=FALSE;
    ::CloseHandle(process);
    if (!ok) return false;
    const std::wstring name(buffer.data(),length);
    const auto sep=name.find_last_of(L"\\/");
    return _wcsicmp((sep==std::wstring::npos?name:name.substr(sep+1)).c_str(),
                    CurrentExecutableBasename().c_str())==0;
}

class Guard {
public:
    Guard()=default;
    ~Guard() { Release(); }
    Guard(const Guard&)=delete; Guard& operator=(const Guard&)=delete;

    bool AcquireOrReplace(const std::wstring& key, const wchar_t* displayName) {
        return Acquire(key, displayName, false);
    }

    bool AcquireOrShow(const std::wstring& key, const wchar_t* displayName,
                       bool showAcrossElevation = false) {
        return Acquire(key, displayName, true, showAcrossElevation);
    }

private:
    bool Acquire(const std::wstring& key, const wchar_t* displayName, bool showExisting,
                 bool showAcrossElevation = false) {
        key_=key;
        mutexName_=L"Global\\"+key;
        // The window property has the same key as the named mutex; its value
        // stores the owner PID. Verify it with GetWindowThreadProcessId.
        propertyName_=key;
        if (TryAcquire()) return true;
        const DWORD acquireError = ::GetLastError();
        if (acquireError != ERROR_ALREADY_EXISTS &&
            !(showAcrossElevation && acquireError == ERROR_ACCESS_DENIED)) {
            ::MessageBoxW(nullptr,L"Cannot acquire FileSync's single-instance mutex. Check permissions.",
                           displayName,MB_OK|MB_ICONERROR);
            return false;
        }
        HWND existing=nullptr;
        for (int i=0;i<30 && !existing;++i) { existing=FindWindow(); if(!existing) ::Sleep(100); }
        if (!existing) {
            ::MessageBoxW(nullptr,L"Another FileSync instance already owns this scope, but its window could not be found.\n"
                                   L"It may still be starting or running at another privilege level. No process was terminated.",
                          displayName,MB_OK|MB_ICONWARNING);
            return false;
        }
        if (showExisting) {
            const UINT open = OpenMessage();
            if (!open || !::PostMessageW(existing, open, 0, 0))
                ::MessageBoxW(nullptr, L"Open the running FileClient from its notification icon.",
                              displayName, MB_OK | MB_ICONINFORMATION);
            return false;
        }
        if (::MessageBoxW(nullptr,L"An instance is already running.\n\n"
                L"Close it and OPEN the new program now?\n\n"
                L"The old instance gets 5 seconds for a clean stop. If it is still hung,"
                L" it will be forcibly terminated (as in Task Manager)."
                L" Interrupted writes may require WAL recovery.\n\nProceed?",
                displayName,MB_YESNO|MB_ICONWARNING|MB_DEFBUTTON2)!=IDYES) return false;
        DWORD pid=0;
        ::GetWindowThreadProcessId(existing,&pid);
        if (!pid || pid==::GetCurrentProcessId() || !SameExecutableName(pid)) {
            ::MessageBoxW(nullptr,L"The existing process could not be verified. Replacement cancelled.",
                          displayName,MB_OK|MB_ICONERROR);
            return false;
        }
        HANDLE process=::OpenProcess(SYNCHRONIZE|PROCESS_TERMINATE,FALSE,pid);
        if (!process) {
            ::MessageBoxW(nullptr,L"Cannot access the running instance. Try running both with the same privileges.",
                          displayName,MB_OK|MB_ICONERROR);
            return false;
        }
        if (!::PostMessageW(existing,ExitMessage(),0,0)) {
            ::CloseHandle(process);
            ::MessageBoxW(nullptr,L"Could not send Exit to the existing instance. No process was terminated.",
                          displayName,MB_OK|MB_ICONERROR);
            return false;
        }
        DWORD wait=::WaitForSingleObject(process,5000);
        // The first dialog explicitly authorized forced shutdown after 5s.
        // Never terminate another executable; pid/image were verified above.
        if (wait==WAIT_TIMEOUT && ::TerminateProcess(process,ERROR_TIMEOUT))
            wait=::WaitForSingleObject(process,5000);
        ::CloseHandle(process);
        if (wait!=WAIT_OBJECT_0) return false;
        for (int i=0;i<25;++i) {
            if (TryAcquire()) { replaced_=true; return true; }
            if (::GetLastError()!=ERROR_ALREADY_EXISTS) break;
            ::Sleep(100);
        }
        ::MessageBoxW(nullptr,L"The previous instance exited but its mutex could not be acquired.",
                      displayName,MB_OK|MB_ICONERROR);
        return false;
    }
public:
    bool WasReplacement() const { return replaced_; }
    bool AttachWindow(HWND hwnd) const {
        if (!mutex_ || !::IsWindow(hwnd)) return false;
        return ::SetPropW(hwnd,propertyName_.c_str(),
                          reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(::GetCurrentProcessId())))!=FALSE;
    }
    void DetachWindow(HWND hwnd) const {
        if (::IsWindow(hwnd) && !propertyName_.empty())
            ::RemovePropW(hwnd,propertyName_.c_str());
    }
    void Release() {
        if(mutex_) { ::ReleaseMutex(mutex_); ::CloseHandle(mutex_); mutex_=nullptr; }
    }
private:
    struct Search {
        const std::wstring* property;
        HWND found=nullptr;
    };
    static BOOL CALLBACK Inspect(HWND hwnd, LPARAM param) {
        auto* state=reinterpret_cast<Search*>(param);
        const auto value=::GetPropW(hwnd,state->property->c_str());
        if(!value) return TRUE;
        DWORD pid=0;
        ::GetWindowThreadProcessId(hwnd,&pid);
        if(pid && pid==static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(value))) {
            state->found=hwnd;
            return FALSE;
        }
        return TRUE;
    }
    HWND FindWindow() const {
        Search state{&propertyName_,nullptr};
        ::EnumWindows(&Guard::Inspect,reinterpret_cast<LPARAM>(&state));
        return state.found;
    }
    bool TryAcquire() {
        HANDLE h=::CreateMutexW(nullptr,FALSE,mutexName_.c_str());
        if (!h) return false;
        const DWORD wait=::WaitForSingleObject(h,0);
        if (wait==WAIT_OBJECT_0 || wait==WAIT_ABANDONED) {
            mutex_=h;
            return true;
        }
        const DWORD error=wait==WAIT_TIMEOUT ? ERROR_ALREADY_EXISTS : ::GetLastError();
        ::CloseHandle(h);
        ::SetLastError(error);
        return false;
    }
    HANDLE mutex_=nullptr;
    bool replaced_=false;
    std::wstring key_,mutexName_,propertyName_;
};
inline Guard& ServerGuard() {static Guard g;return g;}
inline Guard& ClientGuard() {static Guard g;return g;}

inline void ArmExitWatchdog() {
    // An explicit Exit must not leave an invisible process permanently stuck
    // in a worker join. Try clean Stop first; only hard-stop THIS process after
    // a long timeout. Existing committed data remains protected by checksums.
    HANDLE thread=::CreateThread(nullptr,0,[](LPVOID)->DWORD {
        ::Sleep(10000); // bounded explicit Exit, not an indefinite hidden process
        ::TerminateProcess(::GetCurrentProcess(),ERROR_TIMEOUT);
        return 0;
    },nullptr,0,nullptr);
    if(thread) ::CloseHandle(thread);
}
}} // namespace fsyn::win_instance
