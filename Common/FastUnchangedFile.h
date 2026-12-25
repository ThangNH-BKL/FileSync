#pragma once
// Strict, no-retry handle: never interpret an open/size error as empty content.
// Destination leases deny concurrent writes/deletes. Source opens share writes
// and deletes; callers require two matching hashes and stable identity to avoid
// introducing a sharing violation in the production writer.
#include "FastUnchangedPolicy.h"
#include "Crypto.h"
#include "DiskBudget.h"
#include "FileInstanceId.h"
#include "UsnJournalGuard.h"
#include <windows.h>
#include <winioctl.h>
#include <chrono>
#include <atomic>
#include <cwchar>
#include <cstddef>
#include <algorithm>
#include <limits>
#include <utility>
#include <cstring>
namespace fsyn { namespace fast_unchanged {
class ReadLease {
public:
private:
    uint64_t position_=0;
public:
    ReadLease()=default;
    ~ReadLease(){if(h_!=INVALID_HANDLE_VALUE)CloseHandle(h_);}
    ReadLease(const ReadLease&)=delete;
    ReadLease& operator=(const ReadLease&)=delete;
    bool Open(const std::wstring& path,bool sharedSource=false){
        if(h_!=INVALID_HANDLE_VALUE)return false;
        const DWORD share=sharedSource?(FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE):FILE_SHARE_READ;
        h_=CreateFileW(path.c_str(),GENERIC_READ,share,nullptr,OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN,nullptr);
        if(h_==INVALID_HANDLE_VALUE)return false;
        if(!GetFileInformationByHandle(h_,&info_)||
            (info_.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)))return false;
        // Reject aliases/junctions in the fast path; ordinary sync retains its existing policy.
        wchar_t finalPath[32768]{};
        const DWORD n=GetFinalPathNameByHandleW(h_,finalPath,32768,FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
        if(!n||n>=32768)return false;
        std::wstring actual(finalPath,n),expected=path;
        if(actual.compare(0,4,L"\\\\?\\")==0)actual.erase(0,4);
        if(expected.compare(0,4,L"\\\\?\\")==0)expected.erase(0,4);
        if(_wcsicmp(actual.c_str(),expected.c_str())!=0)return false;
        path_=std::move(actual);return true;
    }
    // Only for a fresh destination lease opened with FILE_SHARE_READ.
    // Signature generation visits every byte in increasing order.
    uint64_t Next(uint64_t offset,void* out,DWORD n){
        if(offset!=position_)return 0;
        disk::Permit permit(n);DWORD got=0;
        if(!ReadFile(h_,out,n,&got,nullptr))return 0;
        position_+=got;return got;
    }
    SourceFileTimes Times()const{
        return {SourceFileTimes::Value(info_.ftCreationTime),SourceFileTimes::Value(info_.ftLastWriteTime)};
    }
    uint64_t Size()const{return (uint64_t(info_.nFileSizeHigh)<<32)|info_.nFileSizeLow;}
    // Additional invalidation signal for a shared source. A matching change
    // time never replaces a content hash or a fresh file identity check.
    bool ChangeStamp(int64_t& value)const{
        FILE_BASIC_INFO basic{};
        if(!GetFileInformationByHandleEx(h_,FileBasicInfo,&basic,sizeof(basic)))return false;
        value=basic.ChangeTime.QuadPart;
        return true;
    }
    int64_t MtimeNs()const{
        const uint64_t t=(uint64_t(info_.ftLastWriteTime.dwHighDateTime)<<32)|info_.ftLastWriteTime.dwLowDateTime;
        constexpr uint64_t epoch=116444736000000000ull;
        if(t<epoch||t-epoch>uint64_t((std::numeric_limits<int64_t>::max)())/100)return -1;
        return int64_t((t-epoch)*100);
    }
    std::string Identity()const{
        const auto index=(static_cast<unsigned long long>(info_.nFileIndexHigh)<<32)|info_.nFileIndexLow;
        const auto created=(static_cast<unsigned long long>(info_.ftCreationTime.dwHighDateTime)<<32)|info_.ftCreationTime.dwLowDateTime;
        if(!index&&!created)return {};
        char id[64]{};sprintf_s(id,sizeof(id),"%08x%016llx%016llx",static_cast<unsigned>(info_.dwVolumeSerialNumber),index,created);
        return id;
    }
    bool StillSame()const{
        BY_HANDLE_FILE_INFORMATION now{};
        return GetFileInformationByHandle(h_,&now)&&now.dwVolumeSerialNumber==info_.dwVolumeSerialNumber&&
            now.nFileIndexHigh==info_.nFileIndexHigh&&now.nFileIndexLow==info_.nFileIndexLow&&
            now.nFileSizeHigh==info_.nFileSizeHigh&&now.nFileSizeLow==info_.nFileSizeLow&&
            CompareFileTime(&now.ftCreationTime,&info_.ftCreationTime)==0&&
            CompareFileTime(&now.ftLastWriteTime,&info_.ftLastWriteTime)==0;
    }
    bool StillAtPath()const{
        if(path_.empty()||!StillSame())return false;
        wchar_t name[32768]{};const DWORD n=GetFinalPathNameByHandleW(h_,name,32768,FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
        if(!n||n>=32768)return false;
        std::wstring actual(name,n);if(actual.compare(0,4,L"\\\\?\\")==0)actual.erase(0,4);
        return _wcsicmp(actual.c_str(),path_.c_str())==0;
    }
    HashResult Hash(const std::atomic<bool>& stop,std::chrono::steady_clock::time_point deadline){
        HashResult r;if(path_.empty()||Size()>kMaxFileBytes||stop.load()||std::chrono::steady_clock::now()>=deadline)return r;
        LARGE_INTEGER zero{};if(!SetFilePointerEx(h_,zero,nullptr,FILE_BEGIN))return r;
        Sha256 sha;if(!sha.IsValid())return r;
        std::array<uint8_t,65536> buf;uint64_t left=Size();
        while(left){if(stop.load()||std::chrono::steady_clock::now()>=deadline)return r;
            DWORD n=static_cast<DWORD>((std::min)(left,uint64_t(buf.size()))),got=0;
            {disk::Permit permit(n);if(!ReadFile(h_,buf.data(),n,&got,nullptr)||got!=n)return r;}
            if(!sha.Update(buf.data(),got))return r;
            left-=got;}
        r.times=Times();r.available=sha.Final(r.sha.data())&&StillAtPath()&&r.times.Valid();return r;
    }
    // Optional cache proof: only local NTFS with a currently valid per-file USN.
    // Cache is NOT a disk integrity scrub. Disabled by default pending Windows qualification.
    bool Token(std::string& out)const{
        out.clear();if(path_.size()<3||path_[1]!=L':'||!StillSame())return false;
        wchar_t volumePath[MAX_PATH]{};DWORD serial=0;
        // Never use the journal of a different volume mounted under a drive.
        if(!GetVolumePathNameW(path_.c_str(),volumePath,MAX_PATH)||wcslen(volumePath)!=3||
           _wcsnicmp(volumePath,path_.c_str(),3)!=0||
           !GetVolumeInformationW(volumePath,nullptr,0,&serial,nullptr,nullptr,nullptr,0)||
           serial!=info_.dwVolumeSerialNumber)return false;
        UsnState before{},after{};DWORD error=0;
        if(!QueryNtfsUsnState(path_,before,error)||!before.journalId)return false;
        FILE_BASIC_INFO basic{};
        if(!GetFileInformationByHandleEx(h_,FileBasicInfo,&basic,sizeof(basic)))return false;
        alignas(8) uint8_t buffer[4096]{};DWORD got=0;
        if(!DeviceIoControl(h_,FSCTL_READ_FILE_USN_DATA,nullptr,0,buffer,sizeof(buffer),&got,nullptr)||
            got<offsetof(USN_RECORD_V2,FileName))return false;
        USN_RECORD_V2 rec{};
        std::memcpy(&rec,buffer,offsetof(USN_RECORD_V2,FileName));
        if(rec.MajorVersion!=2||rec.RecordLength>got||rec.RecordLength<offsetof(USN_RECORD_V2,FileName))return false;
        const uint64_t index=(uint64_t(info_.nFileIndexHigh)<<32)|info_.nFileIndexLow;
        if(rec.FileReferenceNumber!=index||!QueryNtfsUsnState(path_,after,error)||before.journalId!=after.journalId||
            rec.Usn<=0||!IsUsnCursorUsable(before,{before.journalId,rec.Usn})||
            !IsUsnCursorUsable(after,{after.journalId,rec.Usn})||rec.Usn>=after.next||!StillSame())return false;
        const auto identity=Identity();if(identity.empty())return false;
        out=identity+":"+std::to_string(Size())+":"+std::to_string(MtimeNs())+":"+
            std::to_string(basic.ChangeTime.QuadPart)+":"+std::to_string(after.journalId)+":"+std::to_string(rec.Usn);
        return true;
    }
private:
    HANDLE h_=INVALID_HANDLE_VALUE;
    BY_HANDLE_FILE_INFORMATION info_{};
    std::wstring path_;
};
// Digest of an unambiguous tuple, not a truncated path or a 32-bit key.
inline std::wstring EvidenceKey(const std::wstring& path,const std::string& id,
                                const std::string& token,const HashResult& hash){
    if(!hash.available||token.empty()||!IsValidFileInstanceId(id))return {};
    Sha256 sha;uint8_t digest[32]{};
    const uint8_t separator=0;
    if(!sha.IsValid()||!sha.Update(path.data(),path.size()*sizeof(wchar_t))||!sha.Update(&separator,1)||
       !sha.Update(id.data(),id.size())||!sha.Update(&separator,1)||!sha.Update(token.data(),token.size())||
       !sha.Update(&separator,1)||!sha.Update(hash.sha.data(),hash.sha.size())||!sha.Final(digest))return {};
    const auto hex=Sha256ToHex(digest);return std::wstring(hex.begin(),hex.end());
}
}} // namespace
