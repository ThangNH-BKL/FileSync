#pragma once
#include "SourceFileTimes.h"
#include "FileIo.h"
#include "RetentionPolicy.h"
#include <string>
namespace fsyn::retention {
inline uint64_t Ticks(const FILETIME& t) noexcept {return SourceFileTimes::Value(t);}
inline uint64_t Now() noexcept {FILETIME t{};GetSystemTimeAsFileTime(&t);return Ticks(t);}
inline FILETIME AsFileTime(uint64_t t){return {DWORD(t),DWORD(t>>32)};}
inline SourceFileTimes OriginalTimes(const BY_HANDLE_FILE_INFORMATION& info){
    return {Ticks(info.ftCreationTime),Ticks(info.ftLastWriteTime)};
}
// An NTFS stream moves and is removed atomically with its own generation.
// No source-supplied receipt is ever accepted over the sync protocol.
inline constexpr wchar_t receiptStream[]=L":FileSync.Received.v1";
inline std::wstring ReceiptPath(const std::wstring& file){
    // A valid destination can be just below MAX_PATH before adding the stream.
    auto path=file;
    for(auto& c:path)if(c==L'/')c=L'\\';
    if(path.compare(0,4,L"\\\\?\\")!=0){
        if(path.size()>2&&path[1]==L':'&&path[2]==L'\\')path=L"\\\\?\\"+path;
        else if(path.compare(0,2,L"\\\\")==0)path=L"\\\\?\\UNC\\"+path.substr(2);
    }
    return path+receiptStream;
}
struct Receipt {
    uint64_t magic=0x3156434552534646ULL;
    uint64_t received=0;
    uint64_t check=0;
};
enum class ReceiptStatus { Present, Legacy, Error };
inline ReceiptStatus ReadReceipt(const std::wstring& file,uint64_t& received){
    received=0;
    UniqueHandle stream(CreateFileW(ReceiptPath(file).c_str(),GENERIC_READ,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!stream||stream.get()==INVALID_HANDLE_VALUE){
        const auto error=GetLastError();
        return error==ERROR_FILE_NOT_FOUND?ReceiptStatus::Legacy:ReceiptStatus::Error;
    }
    Receipt record{};
    DWORD n=0;
    LARGE_INTEGER size{};
    if(!GetFileSizeEx(stream.get(),&size)||size.QuadPart!=sizeof(record)||
       !ReadFile(stream.get(),&record,sizeof(record),&n,nullptr)||n!=sizeof(record)||
       record.magic!=Receipt{}.magic||!record.received||record.check!=~record.received)
        return ReceiptStatus::Error;
    received=record.received;
    return ReceiptStatus::Present;
}
inline bool WriteReceipt(const std::wstring& file,uint64_t now){
    UniqueHandle stream(CreateFileW(ReceiptPath(file).c_str(),GENERIC_WRITE,
        FILE_SHARE_READ|FILE_SHARE_DELETE,nullptr,CREATE_ALWAYS,
        FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_WRITE_THROUGH,nullptr));
    if(!stream||stream.get()==INVALID_HANDLE_VALUE)return false;
    Receipt record{};
    record.received=now;record.check=~now;
    DWORD n=0;
    return WriteFile(stream.get(),&record,sizeof(record),&n,nullptr)&&n==sizeof(record)&&FlushFileBuffers(stream.get());
}
inline bool Eligible(const std::wstring& path,uint64_t created,uint64_t written,uint64_t now,
                     ReceiptStatus* observed=nullptr){
    uint64_t received=0;
    auto status=ReadReceipt(path,received);
    if(observed)*observed=status;
    switch(status){
    case ReceiptStatus::Present:return Expired(received,received,now);
    case ReceiptStatus::Legacy:return Expired(created,written,now);
    default:return false; // unreadable / partial record must not authorize deletion
    }
}
inline bool SetOpenFileTimes(HANDLE file,const std::wstring& path,SourceFileTimes times,bool publish){
    BY_HANDLE_FILE_INFORMATION info{};
    if(!file||file==INVALID_HANDLE_VALUE||!GetFileInformationByHandle(file,&info)||
       (info.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY))||
       info.nNumberOfLinks!=1)return false;
    const auto now=Now();
    if(!times.Valid())times={now,now};
    if(!publish&&OriginalTimes(info)==times)return true;
    uint64_t received=0;
    const auto prior=publish?ReceiptStatus::Legacy:ReadReceipt(path,received);
    if(prior==ReceiptStatus::Error)return false;
    // An old destination being corrected gets a conservative first receipt.
    // Future metadata-only repairs must never renew a valid retention clock.
    if(prior==ReceiptStatus::Legacy&&!WriteReceipt(path,now))return false;
    const FILETIME created=AsFileTime(times.created),written=AsFileTime(times.written);
    return SetFileTime(file,&created,nullptr,&written)&&
        GetFileInformationByHandle(file,&info)&&OriginalTimes(info)==times;
}
inline bool SetOriginalTimes(const std::wstring& path,SourceFileTimes times,bool publish){
    if(!publish&&!times.Valid())return true; // legacy client and unchanged content
    UniqueHandle file(CreateFileW(path.c_str(),FILE_READ_ATTRIBUTES|FILE_WRITE_ATTRIBUTES,
        FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    return SetOpenFileTimes(file.get(),path,times,publish);
}
inline bool StampStage(const std::wstring& stage,SourceFileTimes times={}){
    return SetOriginalTimes(stage,times,true);
}
inline bool GetDirectoryTimes(const std::wstring& dir,SourceFileTimes& out){
    out={};
    UniqueHandle handle(CreateFileW(dir.c_str(),FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if(!handle||handle.get()==INVALID_HANDLE_VALUE||!GetFileInformationByHandle(handle.get(),&info)||
       !(info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)||
       (info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT))return false;
    out=OriginalTimes(info);
    return out.Valid();
}
inline bool SetDirectoryTimes(const std::wstring& dir,SourceFileTimes times){
    if(!times.Valid())return false;
    UniqueHandle handle(CreateFileW(dir.c_str(),FILE_READ_ATTRIBUTES|FILE_WRITE_ATTRIBUTES,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if(!handle||handle.get()==INVALID_HANDLE_VALUE||!GetFileInformationByHandle(handle.get(),&info)||
       !(info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)||
       (info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT))return false;
    if(OriginalTimes(info)==times)return true;
    // Never write receipt ADS (:FileSync.Received.v1) on directories so ServerRetention is unaffected.
    const FILETIME created=AsFileTime(times.created),written=AsFileTime(times.written);
    if(!SetFileTime(handle.get(),&created,nullptr,&written) ||
       !GetFileInformationByHandle(handle.get(),&info))return false;
    if(OriginalTimes(info)==times)return true;
    SetLastError(ERROR_INVALID_DATA); // coarse filesystem resolution or a concurrent change
    return false;
}
inline bool CheckPublished(const std::wstring& path,SourceFileTimes times){
    if(!times.Valid())return true;
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if(!GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&a))return false;
    if(Ticks(a.ftCreationTime)==times.created&&Ticks(a.ftLastWriteTime)==times.written)return true;
    // NTFS name tunneling can substitute the prior creation time on rename.
    return SetOriginalTimes(path,times,false);
}
inline std::string CompletionUtc(){
    SYSTEMTIME t{};GetSystemTime(&t);
    char s[64]{};
    sprintf_s(s," received_utc=%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",
        unsigned(t.wYear),unsigned(t.wMonth),unsigned(t.wDay),unsigned(t.wHour),
        unsigned(t.wMinute),unsigned(t.wSecond),unsigned(t.wMilliseconds));
    return s;
}
}
