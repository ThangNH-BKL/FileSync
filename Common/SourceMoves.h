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
        if(split==std::string::npos||tail.size()<split+4)return false;
        auto last=tail.substr(split+1,tail.size()-split-3);
        if(!Valid(last))return false;
        current=std::move(last);
        return true;
    }
};
inline std::string Latest(const std::wstring& root,const std::string& key){
    Log file;std::string path;
    if(file.Open(root,key,false))file.Last(path);
    return path;
}
// The Server already holds the exclusive source lease at this point.
inline bool Observe(const std::wstring& root,const std::string& key,const std::string& original,
                    const std::string& actual,std::string& display,std::string& change){
    display.clear();change.clear();
    if(!Valid(actual)||!Valid(original))return false;
    std::string prior=original;
    const bool away=!server_layout_binding::EqualPath(Utf8ToWide(actual),Utf8ToWide(original));
    Log file;
    if(!file.Open(root,key,true,away)||!file.Last(prior))return false;
    if(away||file.size)display=actual;
    if(server_layout_binding::EqualPath(Utf8ToWide(prior),Utf8ToWide(actual)))return true;
    SYSTEMTIME now{};GetSystemTime(&now);
    char stamp[48]{};
    sprintf_s(stamp,"%04u-%02u-%02u %02u:%02u:%02u.%03uZ",now.wYear,now.wMonth,now.wDay,
        now.wHour,now.wMinute,now.wSecond,now.wMilliseconds);
    const std::string line=std::string(stamp)+"\t"+prior+"\t"+actual+"\r\n";
    DWORD bytes=0;
    if(!file.Seek(file.size))return false;
    if(!WriteFile(file.h,line.data(),static_cast<DWORD>(line.size()),&bytes,nullptr)||bytes!=line.size()){
        if(file.Seek(file.size))SetEndOfFile(file.h);
        return false;
    }
    if(!FlushFileBuffers(file.h))return false;
    change="Folder change [OLD] "+prior+" -> [NEW FOLDER] "+actual;
    return true;
}
}
