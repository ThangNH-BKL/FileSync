#pragma once
#include "ServerLayoutBinding.h"
#include "ServerDataLayout.h"
#include "Util.h"
#include <cstdio>
#include <string>
#include <vector>

namespace fsyn::moves {
// The name is derived exclusively from the established binding, never from a
// reported client directory. A record is UTC, old path, new path (UTF-8 TSV).
inline std::wstring File(const std::wstring& root,const std::string& key){
    const auto sep=key.find('\\');
    if(sep==std::string::npos||!sep||sep+1==key.size())return {};
    return server_layout_binding::BindingPath(root,key.substr(0,sep),key.substr(sep+1))+L".paths.log";
}
inline bool Valid(const std::string& path){
    std::vector<std::wstring> parts;
    const auto wide=Utf8ToWide(path);
    return !path.empty() && path.size()<=4096 && WideToUtf8(wide)==path &&
        server_data_layout::ParseWatchRoot(wide,parts);
}
struct Log {
    HANDLE h=INVALID_HANDLE_VALUE;
    LONGLONG size=0;
    Log()=default;
    Log(const Log&)=delete;
    ~Log(){if(h!=INVALID_HANDLE_VALUE)CloseHandle(h);}
    bool Open(const std::wstring& root,const std::string& key,bool write,bool create=false){
        const auto name=File(root,key);
        if(name.empty()||!server_layout_binding::IsSafeExistingParent(name,root))return false;
        h=CreateFileW(name.c_str(),GENERIC_READ|(write?GENERIC_WRITE:0),
            FILE_SHARE_READ|(write?0:FILE_SHARE_WRITE),nullptr,create?OPEN_ALWAYS:OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        if(h==INVALID_HANDLE_VALUE)return !create&&GetLastError()==ERROR_FILE_NOT_FOUND;
        BY_HANDLE_FILE_INFORMATION info{};
        LARGE_INTEGER len{};
        if(!GetFileInformationByHandle(h,&info)||info.nNumberOfLinks!=1||
           (info.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY))||
           !GetFileSizeEx(h,&len))return false;
        size=len.QuadPart;
        return true;
    }
    bool Seek(LONGLONG pos){
        LARGE_INTEGER off{};off.QuadPart=pos;
        return SetFilePointerEx(h,off,nullptr,FILE_BEGIN)!=FALSE;
    }
    // Page boundaries are complete records. Keep UTF-8 paths intact.
    bool Read(LONGLONG end,std::string& page,LONGLONG& start,DWORD limit=48000){
        if(end<=0||end>size||h==INVALID_HANDLE_VALUE)return false;
        const DWORD n=end>limit?limit:static_cast<DWORD>(end);
        start=end-n;page.resize(n);
        DWORD read=0;
        if(!Seek(start)||!ReadFile(h,page.data(),n,&read,nullptr)||read!=n||page.back()!='\n')return false;
        if(start){
            const auto cut=page.find('\n');
            if(cut==std::string::npos||cut+1>=n)return false;
            start+=cut+1;page.erase(0,cut+1);
        }
        return true;
    }
    bool Last(std::string& current){
        if(!size)return true;
        std::string tail;LONGLONG pos;
        if(!Read(size,tail,pos,16384))return false;
        const auto split=tail.rfind('\t');
        if(split==std::string::npos||tail.size()<split+3)return false;
        auto end=tail.size()-1;
        if(tail[end-1]=='\r')--end;
        auto last=tail.substr(split+1,end-split-1);
        if(!Valid(last))return false;
        current=std::move(last);
        return true;
    }
};
inline std::string LocalStamp(const std::string& utc){
    unsigned y,m,d,h,min,s,ms;
    if(utc.size()!=24||utc.back()!='Z'||sscanf_s(utc.c_str(),"%u-%u-%u %u:%u:%u.%uZ",&y,&m,&d,&h,&min,&s,&ms)!=7)return utc;
    SYSTEMTIME t{WORD(y),WORD(m),0,WORD(d),WORD(h),WORD(min),WORD(s),WORD(ms)},local{};
    if(!SystemTimeToTzSpecificLocalTime(nullptr,&t,&local))return utc;
    char buf[48]{};
    sprintf_s(buf,"%04u-%02u-%02u %02u:%02u:%02u.%03u",local.wYear,local.wMonth,local.wDay,
        local.wHour,local.wMinute,local.wSecond,local.wMilliseconds);
    return buf;
}
inline std::string CleanPath(const std::string& path){
    return WideToUtf8(server_layout_binding::SlashNormalized(Utf8ToWide(path)));
}
inline bool AtRegistration(const std::string& original,const std::string& location){
    return !original.empty()&&server_layout_binding::EqualPath(Utf8ToWide(original),Utf8ToWide(location));
}
// Show each consecutive physical step. The stable anchor is only a binding key.
inline std::string Message(const std::string& key,const std::string& original,
                           const std::string& prior,const std::string& actual){
    const bool returned=AtRegistration(original,actual);
    return "ip="+key.substr(0,key.find('\\'))+"  Folder change [OLD] "+
        CleanPath(prior)+" -> [NEW FOLDER] "+
        CleanPath(returned?original:actual);
}
// Access is serialized by the per-source WAL lock. Only observed location
// changes write to this small outbox. Replace atomically after each server ACK.
struct Outbox {
    std::string last,queue;
    static constexpr DWORD limit=4*1024*1024;
    bool Load(const std::wstring& path){
        last.clear();queue.clear();
        Log f;
        f.h=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        if(f.h==INVALID_HANDLE_VALUE)return GetLastError()==ERROR_FILE_NOT_FOUND;
        BY_HANDLE_FILE_INFORMATION info{};
        if(!GetFileInformationByHandle(f.h,&info)||info.nNumberOfLinks!=1||
           (info.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY))||
           info.nFileSizeHigh||!info.nFileSizeLow||info.nFileSizeLow>limit)return false;
        std::string data(info.nFileSizeLow,0);DWORD n=0;
        if(!ReadFile(f.h,data.data(),info.nFileSizeLow,&n,nullptr)||n!=data.size()||data.back()!='\n')return false;
        auto first=data.find('\n');
        last=data.substr(0,first);queue=data.substr(first+1);
        if(!Valid(last))return false;
        for(size_t pos=0;pos<queue.size();){
            auto end=queue.find('\n',pos);
            if(end==std::string::npos||end-pos<26||queue[pos+24]!='\t'||
               LocalStamp(queue.substr(pos,24)).size()!=23||!Valid(queue.substr(pos+25,end-pos-25)))return false;
            pos=end+1;
        }
        return true;
    }
    bool Save(const std::wstring& path)const{
        const auto data=last+"\n"+queue;
        if(data.size()>limit)return false;
        const auto tmp=path+L".new."+std::to_wstring(GetCurrentProcessId())+L"."+std::to_wstring(GetTickCount64());
        HANDLE f=CreateFileW(tmp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_HIDDEN,nullptr);
        if(f==INVALID_HANDLE_VALUE)return false;
        DWORD n=0;
        const bool ok=WriteFile(f,data.data(),static_cast<DWORD>(data.size()),&n,nullptr)&&n==data.size()&&FlushFileBuffers(f);
        CloseHandle(f);
        if(ok&&MoveFileExW(tmp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))return true;
        DeleteFileW(tmp.c_str());return false;
    }
    bool Record(const std::wstring& path,const std::string& actual){
        if(!Valid(actual)||!Load(path))return false;
        if(!last.empty()&&AtRegistration(last,actual))return true;
        SYSTEMTIME now{};GetSystemTime(&now);
        char stamp[48]{};
        sprintf_s(stamp,"%04u-%02u-%02u %02u:%02u:%02u.%03uZ",now.wYear,now.wMonth,now.wDay,
            now.wHour,now.wMinute,now.wSecond,now.wMilliseconds);
        last=actual;queue+=std::string(stamp)+"\t"+actual+"\n";
        return Save(path);
    }
};
// A source binding already stores the original folder. Keep just the last
// confirmed location of a moved source independently of the pageable log.
// This is display metadata only. Never use it to open or select client data.
inline std::wstring CurrentFile(const std::wstring& root,const std::string& key){
    auto name=File(root,key);
    if(name.empty()||!server_layout_binding::IsSafeExistingParent(name,root))return {};
    return name+L".current";
}
inline std::string SavedLocation(const std::wstring& root,const std::string& key){
    const auto path=CurrentFile(root,key);
    Outbox saved;
    if(!path.empty()&&saved.Load(path)&&saved.queue.empty())return saved.last;
    return {};
}
inline std::string Latest(const std::wstring& root,const std::string& key){
    Log file;std::string path;
    if(file.Open(root,key,false)&&file.Last(path)&&!path.empty())return path;
    return SavedLocation(root,key);
}
inline bool SaveLocation(const std::wstring& root,const std::string& key,const std::string& path){
    const auto name=CurrentFile(root,key);
    if(name.empty()||!Valid(path))return false;
    Outbox saved;
    if(!saved.Load(name)||!saved.queue.empty())return false;
    if(saved.last==path)return true;
    saved.last=path;
    return saved.Save(name);
}
// The Server already holds the exclusive source lease at this point.
inline bool Observe(const std::wstring& root,const std::string& key,const std::string& original,
                    const std::string& reported,std::string& display,std::string& change,std::string* time=nullptr,const std::string& observed={}){
    display.clear();change.clear();
    if(time)time->clear();
    if(!Valid(reported)||!Valid(original))return false;
    std::string prior=CleanPath(original);
    const bool away=!AtRegistration(original,reported);
    const auto actual=away?CleanPath(reported):prior;
    Log file;
    if(!file.Open(root,key,true,false)||!file.Last(prior))return false;
    bool saved=false;
    if(!file.size){
        auto confirmed=SavedLocation(root,key);
        if(!confirmed.empty()){prior=std::move(confirmed);saved=true;}
    }
    if(AtRegistration(prior,actual)){
        if(file.size||saved)display=away?CleanPath(prior):actual;
        // Backfill state for an existing log once. A normal unchanged
        // connection performs no metadata write.
        if(file.size)SaveLocation(root,key,actual);
        return true;
    }
    if(file.h==INVALID_HANDLE_VALUE && !file.Open(root,key,true,true))return false;
    display=actual;
    SYSTEMTIME now{};GetSystemTime(&now);
    char stamp[48]{};
    sprintf_s(stamp,"%04u-%02u-%02u %02u:%02u:%02u.%03uZ",now.wYear,now.wMonth,now.wDay,
        now.wHour,now.wMinute,now.wSecond,now.wMilliseconds);
    if(!observed.empty()){
        if(observed.size()!=24||LocalStamp(observed).size()!=23||
           observed.find_first_not_of("0123456789- :.Z")!=std::string::npos)return false;
        strcpy_s(stamp,observed.c_str());
    }
    const std::string line=std::string(stamp)+"\t"+prior+"\t"+actual+"\r\n";
    DWORD bytes=0;
    if(!file.Seek(file.size))return false;
    if(!WriteFile(file.h,line.data(),static_cast<DWORD>(line.size()),&bytes,nullptr)||bytes!=line.size()){
        if(file.Seek(file.size))SetEndOfFile(file.h);
        return false;
    }
    if(!FlushFileBuffers(file.h))return false;
    // The flushed log is authoritative even if the secondary copy fails.
    SaveLocation(root,key,actual);
    change=Message(key,original,prior,actual);
    if(time)*time=LocalStamp(stamp);
    return true;
}
}
