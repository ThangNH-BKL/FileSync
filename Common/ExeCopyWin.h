#pragma once
// File primitives used by the copy transaction.
#include <windows.h>
#include <bcrypt.h>
#include <string>
#include <vector>
#include <utility>
#include "ExeCopyPolicy.h"
#include "Crypto.h"
#pragma comment(lib,"Bcrypt.lib")

namespace fsyn { namespace exe_copy {
struct Handle {
    HANDLE h=INVALID_HANDLE_VALUE;
    Handle()=default;explicit Handle(HANDLE value):h(value){}
    ~Handle(){reset();}
    Handle(const Handle&)=delete;Handle& operator=(const Handle&)=delete;
    Handle(Handle&& other) noexcept:h(other.release()){}
    Handle& operator=(Handle&& other) noexcept{if(this!=&other)reset(other.release());return *this;}
    explicit operator bool()const{return h&&h!=INVALID_HANDLE_VALUE;}
    HANDLE release(){auto value=h;h=INVALID_HANDLE_VALUE;return value;}
    void reset(HANDLE value=INVALID_HANDLE_VALUE){if(*this)CloseHandle(h);h=value;}
};
inline std::wstring Fold(const std::wstring& value) {
    if(value.empty()||value.size()>32767)return {};
    std::wstring result(value.size(),L'\0');
    const int n=LCMapStringEx(LOCALE_NAME_INVARIANT,LCMAP_UPPERCASE,value.data(),
        static_cast<int>(value.size()),&result[0],static_cast<int>(result.size()),nullptr,nullptr,0);
    return n==static_cast<int>(result.size())?result:std::wstring();
}
inline std::wstring Hex(const uint8_t* bytes,size_t size) {
    static const wchar_t digits[]=L"0123456789ABCDEF";
    std::wstring text;text.reserve(size*2);
    for(size_t i=0;i<size;++i){text+=digits[bytes[i]>>4];text+=digits[bytes[i]&15];}
    return text;
}
inline bool Random(Id& id) {
    return BCryptGenRandom(nullptr,id.data(),static_cast<ULONG>(id.size()),
                          BCRYPT_USE_SYSTEM_PREFERRED_RNG)==0&&Nonzero(id);
}
inline bool RootDigest(const std::wstring& input,Digest& digest) {
    const auto root=NormalizeRoot(input),folded=Fold(root);
    return !root.empty()&&!folded.empty()&&
           Sha256::HashBuffer(folded.data(),folded.size()*sizeof(wchar_t),digest.data());
}
inline bool PlainPath(const std::wstring& path,bool directory) {
    const DWORD attributes=GetFileAttributesW(path.c_str());
    return attributes!=INVALID_FILE_ATTRIBUTES&&!(attributes&FILE_ATTRIBUTE_REPARSE_POINT)&&
           ((attributes&FILE_ATTRIBUTE_DIRECTORY)!=0)==directory;
}
inline bool PlainRoot(const std::wstring& root) {
    size_t start=3;
    if(root.rfind(L"\\\\",0)==0) {
        const auto server=root.find(L'\\',2);
        if(server==std::wstring::npos)return false;
        const auto share=root.find(L'\\',server+1);
        if(share==std::wstring::npos||share+1>=root.size())return false;
        start=share+1;
    } else if(!SafeRoot(root)||!PlainPath(root.substr(0,3),true))return false;
    for(size_t i=start;i<root.size();++i)
        if(root[i]==L'\\'&&!PlainPath(root.substr(0,i),true))return false;
    return PlainPath(root,true);
}
inline bool PlainHandle(HANDLE handle) {
    BY_HANDLE_FILE_INFORMATION info{};
    return GetFileInformationByHandle(handle,&info)&&info.nNumberOfLinks==1&&
           !(info.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY));
}
inline Handle OpenRead(const std::wstring& path,DWORD share=FILE_SHARE_READ) {
    Handle handle(CreateFileW(path.c_str(),GENERIC_READ,share,nullptr,OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN,nullptr));
    if(handle&&!PlainHandle(handle.h))handle.reset();
    return handle;
}
inline Handle CreateNew(const std::wstring& path) {
    Handle handle(CreateFileW(path.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,
                             CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
    if(handle&&!PlainHandle(handle.h))handle.reset();
    return handle;
}
inline bool Rewind(HANDLE handle) {
    LARGE_INTEGER zero{};return SetFilePointerEx(handle,zero,nullptr,FILE_BEGIN)!=FALSE;
}
inline bool Hash(HANDLE handle,Digest& digest) {
    LARGE_INTEGER length{};
    if(!GetFileSizeEx(handle,&length)||length.QuadPart<=0||
       static_cast<uint64_t>(length.QuadPart)>MaxExeBytes||!Rewind(handle))return false;
    Sha256 sha;if(!sha.IsValid())return false;
    std::vector<uint8_t> bytes(128*1024);uint64_t readTotal=0;
    for(;;) {
        DWORD read=0;
        if(!ReadFile(handle,bytes.data(),static_cast<DWORD>(bytes.size()),&read,nullptr))return false;
        if(!read)break;
        readTotal+=read;
        if(readTotal>MaxExeBytes||!sha.Update(bytes.data(),read))return false;
    }
    return readTotal==static_cast<uint64_t>(length.QuadPart)&&sha.Final(digest.data());
}
inline bool CopyHandle(HANDLE from,HANDLE to) {
    if(!Rewind(from)||!Rewind(to))return false;
    std::vector<uint8_t> bytes(128*1024);uint64_t total=0;
    for(;;) {
        DWORD read=0;if(!ReadFile(from,bytes.data(),static_cast<DWORD>(bytes.size()),&read,nullptr))return false;
        if(!read)break;total+=read;if(total>MaxExeBytes)return false;
        DWORD done=0;
        while(done<read) {
            DWORD wrote=0;
            if(!WriteFile(to,bytes.data()+done,read-done,&wrote,nullptr)||!wrote)return false;
            done+=wrote;
        }
    }
    return total>0&&SetEndOfFile(to)&&FlushFileBuffers(to);
}
inline std::wstring GuardPath(const std::wstring& root){return root+L"\\Logs\\FileSync.ExeCopy.guard";}
inline std::wstring ExePath(const std::wstring& root){return root+L"\\FileClient.exe";}
inline std::wstring IntentPath(const std::wstring& root,const Id& job) {
    return root+L"\\Logs\\FileSync.ExeCopy."+Hex(job.data(),job.size())+L".request";
}
inline std::wstring StagePath(const std::wstring& root, const Id& job) {
    return root + L"\\Logs\\FileClient.copy." + Hex(job.data(), job.size()) + L".tmp";
}
inline bool ReadRecord(HANDLE handle,Record& record) {
    Wire wire{};LARGE_INTEGER length{};DWORD read=0;
    return GetFileSizeEx(handle,&length)&&length.QuadPart==static_cast<LONGLONG>(wire.size())&&
           Rewind(handle)&&ReadFile(handle,wire.data(),static_cast<DWORD>(wire.size()),&read,nullptr)&&
           read==wire.size()&&Decode(wire,record);
}
inline bool WriteRecord(HANDLE handle,const Record& record) {
    if(!ValidRecord(record))return false;
    const auto wire=Encode(record);DWORD written=0;
    return Rewind(handle)&&WriteFile(handle,wire.data(),static_cast<DWORD>(wire.size()),&written,nullptr)&&
           written==wire.size()&&SetEndOfFile(handle)&&FlushFileBuffers(handle);
}
}} // namespace fsyn::exe_copy
