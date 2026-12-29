// Exercises the real DeleteExpired/StampStage control flow with fake Win32
// declarations. This is not an NTFS, sharing-mode or Windows runtime test.
#include "../../Common/ServerRetention.h"
#include <cassert>
#include <iostream>
#include <thread>
#include <cstring>
namespace {
using namespace fsyn::retention;
constexpr std::uint64_t t=100*kSevenDays;
FILETIME Ft(std::uint64_t ticks) {return {static_cast<DWORD>(ticks&0xffffffffu),static_cast<DWORD>(ticks>>32)};}
BY_HANDLE_FILE_INFORMATION info{};
int opens=0,closes=0,deletes=0,stamps=0;
bool denyOpen=false,denyInfo=false,denyDelete=false,denyStamp=false;
DWORD accessFlags=0,shareFlags=0,openFlags=0;
int token=0,stream=0;
Receipt receipt{};
bool hasReceipt=false,roundTime=false;
DWORD lastError=0;
void Setup() {
    hasReceipt=roundTime=false;lastError=0;
    info={};info.dwFileAttributes=FILE_ATTRIBUTE_NORMAL;info.nNumberOfLinks=1;
    info.ftCreationTime=Ft(t-kSevenDays);info.ftLastWriteTime=Ft(t-kSevenDays);
    info.nFileSizeLow=1234;opens=closes=deletes=stamps=0;
    denyOpen=denyInfo=denyDelete=denyStamp=false;
}
}
DWORD GetLastError(){return lastError;}
void SetLastError(DWORD code){lastError=code;}
BOOL GetFileSizeEx(HANDLE h,LARGE_INTEGER* size){assert(h==&stream);size->QuadPart=sizeof(receipt);return TRUE;}
BOOL ReadFile(HANDLE h,void* bytes,DWORD length,DWORD* n,LPVOID){
    assert(h==&stream && length==sizeof(receipt));
    std::memcpy(bytes,&receipt,length);*n=length;return TRUE;
}
BOOL WriteFile(HANDLE h,const void* bytes,DWORD length,DWORD* n,LPVOID){
    assert(h==&stream && length==sizeof(receipt));
    std::memcpy(&receipt,bytes,length);hasReceipt=true;*n=length;return TRUE;
}
BOOL FlushFileBuffers(HANDLE h){assert(h==&stream);return TRUE;}
HANDLE CreateFileW(LPCWSTR path,DWORD access,DWORD share,LPVOID,DWORD,DWORD flags,HANDLE) {
    if(std::wcsstr(path,receiptStream)){
        if(access==GENERIC_READ&&!hasReceipt){lastError=ERROR_FILE_NOT_FOUND;return INVALID_HANDLE_VALUE;}
        return &stream;
    }
    ++opens;accessFlags=access;shareFlags=share;openFlags=flags;
    return denyOpen?INVALID_HANDLE_VALUE:static_cast<HANDLE>(&token);
}
BOOL CloseHandle(HANDLE h) {if(h==&stream)return TRUE;assert(h==&token);++closes;return TRUE;}
BOOL GetFileInformationByHandle(HANDLE h,BY_HANDLE_FILE_INFORMATION* out) {
    assert(h==&token);*out=info;return denyInfo?FALSE:TRUE;
}
BOOL SetFileInformationByHandle(HANDLE h,FILE_INFO_BY_HANDLE_CLASS which,LPVOID value,DWORD size) {
    assert(h==&token && which==FileDispositionInfo && size==sizeof(FILE_DISPOSITION_INFO));
    assert(static_cast<FILE_DISPOSITION_INFO*>(value)->DeleteFile==TRUE);
    ++deletes;return denyDelete?FALSE:TRUE;
}
void GetSystemTimeAsFileTime(FILETIME* out){*out=Ft(t);}
BOOL SetFileTime(HANDLE h,const FILETIME* creation,const FILETIME* access,const FILETIME* write) {
    assert(h==&token && creation && !access && write);
    ++stamps;
    if(denyStamp)return FALSE;
    info.ftCreationTime=*creation;info.ftLastWriteTime=*write;
    if(roundTime)info.ftLastWriteTime.dwLowDateTime&=~DWORD(1);
    return TRUE;
}
int main() {
    using namespace fsyn::retention;
    const std::string ip="192.168.0.97";
    std::atomic<bool> stop{false};std::uint64_t bytes=0;
    const auto run=[&]{return DeleteExpired(std::filesystem::path("sample.rtf"),ip,t,stop,bytes);};
    Setup();assert(run()==DeleteResult::Deleted && bytes==1234 && deletes==1 && closes==1);
    assert(accessFlags==(DELETE|FILE_READ_ATTRIBUTES) && shareFlags==0 && (openFlags&FILE_FLAG_OPEN_REPARSE_POINT));
    Setup();info.ftLastWriteTime=Ft(t-kSevenDays+1);assert(run()==DeleteResult::NotEligible && !deletes && closes==1);
    Setup();info.ftCreationTime=Ft(t+1);assert(run()==DeleteResult::NotEligible && !deletes);
    Setup();info.nNumberOfLinks=2;assert(run()==DeleteResult::NotEligible && !deletes);
    for(const DWORD attr:{FILE_ATTRIBUTE_REPARSE_POINT,FILE_ATTRIBUTE_DIRECTORY,FILE_ATTRIBUTE_READONLY,FILE_ATTRIBUTE_SYSTEM,FILE_ATTRIBUTE_OFFLINE}) {
        Setup();info.dwFileAttributes=attr;assert(run()==DeleteResult::NotEligible && !deletes);
    }
    Setup();denyOpen=true;assert(run()==DeleteResult::Failed && !deletes && !closes);
    Setup();denyInfo=true;assert(run()==DeleteResult::Failed && !deletes && closes==1);
    Setup();denyDelete=true;assert(run()==DeleteResult::Failed && bytes==0 && closes==1);
    Setup();stop=true;assert(run()==DeleteResult::Stopped && !opens);stop=false;
    Setup();assert(DeleteExpired(std::filesystem::path("x.fsync.v5.tmp"),ip,t,stop,bytes)==DeleteResult::NotEligible && !opens);
    Setup();std::shared_lock<std::shared_mutex> active(TransferGates::ForIp(ip));
    std::thread worker([&]{assert(run()==DeleteResult::Busy);});worker.join();assert(!opens);active.unlock();
    Setup();bool recorded=false;
    assert(DeleteExpired(std::filesystem::path("sample.rtf"),ip,t,stop,bytes,[&]{
        assert(opens==1 && deletes==0);recorded=true;return false;
    })==DeleteResult::Failed && recorded && !deletes && closes==1);
    Setup();recorded=false;
    assert(DeleteExpired(std::filesystem::path("sample.rtf"),ip,t,stop,bytes,[&]{
        assert(opens==1 && deletes==0);recorded=true;return true;
    })==DeleteResult::Deleted && recorded && deletes==1);
    Setup();recorded=false;denyDelete=true;
    assert(DeleteExpired(std::filesystem::path("sample.rtf"),ip,t,stop,bytes,[&]{
        recorded=true;return true;
    })==DeleteResult::Failed && recorded && bytes==0);
    Setup();assert(StampStage(L"file.fsync.v5.tmp") && stamps==1 && closes==1);
    assert(hasReceipt && receipt.received==t && Ticks(info.ftCreationTime)==t && Ticks(info.ftLastWriteTime)==t);
    // Restoring a client timestamp must never refresh or inherit the receipt clock.
    receipt.received=t-99;receipt.check=~receipt.received;
    assert(SetOriginalTimes(L"old",{t-700,t-300},false) && receipt.received==t-99);
    assert(Ticks(info.ftCreationTime)==t-700 && Ticks(info.ftLastWriteTime)==t-300);
    Setup();info.dwFileAttributes=FILE_ATTRIBUTE_DIRECTORY;
    assert(SetDirectoryTimes(L"dir",{t-1,t-3}) && !hasReceipt && stamps==1);
    assert(SetDirectoryTimes(L"dir",{t-1,t-3}) && stamps==1);
    roundTime=true;assert(!SetDirectoryTimes(L"dir",{t-5,t-7}) && lastError==ERROR_INVALID_DATA);
    info.dwFileAttributes|=FILE_ATTRIBUTE_REPARSE_POINT;
    assert(!SetDirectoryTimes(L"dir",{t-1,t-3}) && stamps==2);
    Setup();info.nNumberOfLinks=2;assert(!StampStage(L"file.fsync.v5.tmp") && !stamps);
    Setup();denyStamp=true;assert(!StampStage(L"file.fsync.v5.tmp") && stamps==1 && closes==1);
    std::cout<<"PASS V8.6.19 Win32 mock: deletion eligibility, exclusive open, hardlinks, active transfer, denied operations, commit time stamp\n";
}
