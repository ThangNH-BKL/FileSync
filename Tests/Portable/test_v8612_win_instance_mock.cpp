// Behavioral simulation for the real Windows single-instance header.
// Fake Win32 API: does not replace testing on actual Windows.
#include "../../Common/WinSingleInstance.h"
#include <map>
#include <vector>
#include <string>
#include <cassert>
#include <iostream>
#include <cstring>
#include <algorithm>
#include <cwctype>

namespace {
struct Mutex { bool owned=false; DWORD pid=0; };
std::map<std::wstring,Mutex> mutexes;
std::map<HWND,std::map<std::wstring,HANDLE>> properties;
std::map<DWORD,bool> alive;
DWORD currentPid=100,lastError=0;
int messageChoice=IDYES,dialogCount=0,postCount=0,openCount=0,terminateCount=0;
bool automaticExit=true;
fsyn::win_instance::Guard* oldGuard=nullptr;
const HWND oldWindow=reinterpret_cast<HWND>(static_cast<ULONG_PTR>(0x777));
HANDLE processHandle(DWORD pid) {return reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(pid+10000));}
} // namespace

UINT RegisterWindowMessageW(LPCWSTR name) {
    return wcscmp(name,L"FileSync.InstanceRequestOpen.v1")==0 ? 0xc402 : 0xc401;
}
DWORD GetModuleFileNameW(HANDLE,wchar_t* buffer,DWORD capacity) {
    const wchar_t path[]=L"D:\\Folder\\FileServer.exe";
    const size_t size=wcslen(path);
    if(size+1>capacity) return capacity;
    wcscpy(buffer,path);return static_cast<DWORD>(size);
}
HANDLE CreateFileW(LPCWSTR,DWORD,DWORD,LPVOID,DWORD,DWORD,HANDLE) {return INVALID_HANDLE_VALUE;}
DWORD GetFinalPathNameByHandleW(HANDLE,wchar_t*,DWORD,DWORD) {return 0;}
BOOL CloseHandle(HANDLE) {return TRUE;}
HANDLE OpenProcess(DWORD,BOOL,DWORD pid) {return alive[pid]?processHandle(pid):nullptr;}
BOOL QueryFullProcessImageNameW(HANDLE process,DWORD,wchar_t* buffer,DWORD* length) {
    const DWORD pid=static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(process)-10000);
    if (!alive[pid]) return FALSE;
    const wchar_t path[]=L"D:\\Folder\\FileServer.exe";
    if(*length<wcslen(path)+1) return FALSE;
    wcscpy(buffer,path);*length=static_cast<DWORD>(wcslen(path));return TRUE;
}
HANDLE CreateMutexW(LPVOID,BOOL,LPCWSTR name) {
    auto& state=mutexes[name];
    lastError=state.owned?ERROR_ALREADY_EXISTS:0;
    return reinterpret_cast<HANDLE>(&state);
}
DWORD WaitForSingleObject(HANDLE handle,DWORD /*timeout*/) {
    if (reinterpret_cast<ULONG_PTR>(handle)<50000) {
        const auto pid=static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(handle)-10000);
        return alive[pid]?WAIT_TIMEOUT:WAIT_OBJECT_0;
    }
    auto& state=*reinterpret_cast<Mutex*>(handle);
    if (state.owned) return WAIT_TIMEOUT;
    state.owned=true;state.pid=currentPid;return WAIT_OBJECT_0;
}
DWORD GetLastError(){return lastError;}
void SetLastError(DWORD code){lastError=code;}
int MessageBoxW(HWND,LPCWSTR,LPCWSTR,UINT){++dialogCount;return messageChoice;}
void Sleep(DWORD){}
BOOL PostMessageW(HWND hwnd,UINT message,ULONG_PTR,LPARAM) {
    if(hwnd!=oldWindow) return FALSE;
    if(message==fsyn::win_instance::OpenMessage()) { ++openCount; return TRUE; }
    if(message!=fsyn::win_instance::ExitMessage()) return FALSE;
    ++postCount;
    if(automaticExit) {
        if(oldGuard) oldGuard->Release();
        alive[100]=false;
    }
    return TRUE;
}
BOOL TerminateProcess(HANDLE handle,UINT) {
    const DWORD pid=static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(handle)-10000);
    ++terminateCount;
    alive[pid]=false;
    if(oldGuard) oldGuard->Release();
    return TRUE;
}
HANDLE GetCurrentProcess(){return processHandle(currentPid);}
DWORD GetCurrentProcessId(){return currentPid;}
BOOL IsWindow(HWND hwnd){return hwnd==oldWindow;}
BOOL SetPropW(HWND hwnd,LPCWSTR key,HANDLE value){properties[hwnd][key]=value;return TRUE;}
HANDLE RemovePropW(HWND hwnd,LPCWSTR key){
    auto& props=properties[hwnd];
    const auto it=props.find(key);
    if(it==props.end()) return nullptr;
    HANDLE value=it->second;props.erase(it);return value;
}
HANDLE GetPropW(HWND hwnd,LPCWSTR key){
    const auto it=properties[hwnd].find(key);
    return it==properties[hwnd].end()?nullptr:it->second;
}
DWORD GetWindowThreadProcessId(HWND hwnd,DWORD* pid){if(pid)*pid=hwnd==oldWindow?100:0;return 0;}
BOOL EnumWindows(BOOL(CALLBACK*cb)(HWND,LPARAM),LPARAM param) {cb(oldWindow,param);return TRUE;}
BOOL ReleaseMutex(HANDLE handle) {auto& state=*reinterpret_cast<Mutex*>(handle);state.owned=false;return TRUE;}
HANDLE CreateThread(LPVOID,std::size_t,DWORD(CALLBACK*)(LPVOID),LPVOID,DWORD,DWORD*) {return nullptr;}
int _wcsicmp(const wchar_t* a,const wchar_t* b){
    while(*a&&*b) {
        const wchar_t x=static_cast<wchar_t>(towlower(*a++));
        const wchar_t y=static_cast<wchar_t>(towlower(*b++));
        if(x!=y)return x<y?-1:1;
    }
    return *a==*b?0:(*a?1:-1);
}

int main(){
  {
    const auto clientKey=fsyn::instance_identity::ClientKeyForDirectory(L"D:\\Folder");
    fsyn::win_instance::Guard client,duplicate;
    alive[100]=true;
    currentPid=100;
    assert(client.AcquireOrShow(clientKey,L"FileClient"));
    assert(client.AttachWindow(oldWindow));
    currentPid=200;
    assert(!duplicate.AcquireOrShow(clientKey,L"FileClient"));
    assert(openCount==1 && dialogCount==0 && postCount==0 && terminateCount==0 && alive[100]);
    assert(!duplicate.WasReplacement());
    client.DetachWindow(oldWindow);
  }
  const auto key=fsyn::instance_identity::ServerKey();
  alive[100]=true;alive[200]=true;
  fsyn::win_instance::Guard first,second;
  oldGuard=&first;
  currentPid=100;
  assert(first.AcquireOrReplace(key,L"FileServer"));
  assert(first.AttachWindow(oldWindow));
  currentPid=200;
  // No leaves the prior instance untouched.
  messageChoice=0;
  assert(!second.AcquireOrReplace(key,L"FileServer"));
  assert(alive[100] && postCount==0 && terminateCount==0);
  // Yes requests graceful Exit and waits until the mutex is available.
  messageChoice=IDYES;
  assert(second.AcquireOrReplace(key,L"FileServer"));
  assert(!alive[100] && postCount==1 && terminateCount==0);
  assert(second.WasReplacement());
  first.DetachWindow(oldWindow);
  second.Release();
  // A hung old instance is force-terminated after the original informed Yes prompt.
  alive[100]=true;
  fsyn::win_instance::Guard hungOwner,forcedReplacement;
  oldGuard=&hungOwner;
  currentPid=100;
  assert(hungOwner.AcquireOrReplace(key,L"FileServer"));
  assert(hungOwner.AttachWindow(oldWindow));
  currentPid=200;
  automaticExit=false;
  messageChoice=IDYES;
  const auto previousDialogs=dialogCount;
  assert(forcedReplacement.AcquireOrReplace(key,L"FileServer"));
  assert(dialogCount==previousDialogs+1); // one explicit informed consent
  assert(terminateCount==1 && !alive[100]);
  hungOwner.DetachWindow(oldWindow);
  forcedReplacement.Release();
  std::cout<<"PASS instance mock: Client reopen and Server takeover with bounded forced termination\n";
}
