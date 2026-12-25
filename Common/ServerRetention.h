#pragma once
// Server-local retention. Never enumerate arbitrary ServerRoot content as data.
// A valid durable V8614 binding is the sole authority for a managed data root.
#include "RetentionPolicy.h"
#include "ServerFileTimes.h"
#include "VersionedFileNames.h"
#include "ServerLayoutBinding.h"
#include "FileIo.h"
#include "Logger.h"
#include "Util.h"
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <vector>
#include <functional>

namespace fsyn { namespace retention {
inline bool RealDirectory(DWORD attrs) noexcept {
    return attrs!=INVALID_FILE_ATTRIBUTES && (attrs&FILE_ATTRIBUTE_DIRECTORY) &&
        !(attrs&FILE_ATTRIBUTE_REPARSE_POINT);
}
inline bool CandidateAttributes(DWORD attrs) noexcept {
    return attrs!=INVALID_FILE_ATTRIBUTES &&
        !(attrs&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT|
                 FILE_ATTRIBUTE_READONLY|FILE_ATTRIBUTE_SYSTEM|FILE_ATTRIBUTE_OFFLINE|FILE_ATTRIBUTE_DEVICE));
}
// Directory handle denies renaming/deleting that directory while traversing.
// Reparse points are opened as themselves, then rejected by handle attributes.
inline UniqueHandle PinDirectory(const std::filesystem::path& path) {
    UniqueHandle h(::CreateFileW(path.wstring().c_str(),FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if(!h || h.get()==INVALID_HANDLE_VALUE ||
       !::GetFileInformationByHandle(h.get(),&info) || !RealDirectory(info.dwFileAttributes)) return {};
    return h;
}
// Must be called while all directory ancestors are pinned and the IP gate is
// exclusively held. File is opened exclusively (no sharing). Recheck age
// and attributes on the exact handle to avoid stale enumeration timestamps.
enum class DeleteResult { Deleted, NotEligible, Busy, Failed, Stopped };
using BeforeDelete=std::function<bool(const std::wstring&,const std::wstring&)>;
inline DeleteResult DeleteExpired(const std::filesystem::path& path,
                                  const std::string& ip, std::uint64_t now,
                                  const std::atomic<bool>& stop, std::uint64_t& bytes,
                                  const std::function<bool()>& record = {}) {
    bytes=0;
    if(stop.load()) return DeleteResult::Stopped;
    if(PrivateName(path.filename().wstring()) ||
        !server_data_layout::SafeComponent(path.filename().wstring())) return DeleteResult::NotEligible;
    std::unique_lock<std::shared_mutex> gate(TransferGates::ForIp(ip),std::try_to_lock);
    if(!gate.owns_lock()) return DeleteResult::Busy;
    UniqueHandle h(::CreateFileW(path.wstring().c_str(),DELETE|FILE_READ_ATTRIBUTES,
        0,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!h || h.get()==INVALID_HANDLE_VALUE) return DeleteResult::Failed;
    BY_HANDLE_FILE_INFORMATION info{};
    if(!::GetFileInformationByHandle(h.get(),&info)) return DeleteResult::Failed;
    if(!CandidateAttributes(info.dwFileAttributes) || info.nNumberOfLinks!=1 ||
       !Eligible(path.wstring(),Ticks(info.ftCreationTime),Ticks(info.ftLastWriteTime),now)) return DeleteResult::NotEligible;
    if(stop.load()) return DeleteResult::Stopped;
    // A durable positive history record MUST precede deletion. If recording
    // fails, preserve Data. A crash/failed disposition leaves the file present,
    // so the no-resync rule cannot suppress it while it still exists.
    if(record && !record())return DeleteResult::Failed;
    if(stop.load())return DeleteResult::Stopped;
    FILE_DISPOSITION_INFO disposition{}; disposition.DeleteFile=TRUE;
    if(!::SetFileInformationByHandle(h.get(),FileDispositionInfo,&disposition,sizeof(disposition)))
        return DeleteResult::Failed;
    bytes=(static_cast<std::uint64_t>(info.nFileSizeHigh)<<32)|info.nFileSizeLow;
    h.reset(); // close the disposition handle; no forced unlock of other handles
    return DeleteResult::Deleted;
}
struct SweepStats {
    std::uint64_t visited=0,deleted=0,bytes=0,busy=0,failed=0,skipped=0;
};
struct FindGuard {
    HANDLE h=INVALID_HANDLE_VALUE;
    ~FindGuard(){if(h!=INVALID_HANDLE_VALUE) ::FindClose(h);}
};
using InventorySummary=std::function<void(const std::wstring&,HANDLE,uint64_t)>;
class Sweeper {
public:
    Sweeper(const std::wstring& root,const std::atomic<bool>& stop,Logger* log,
            BeforeDelete beforeDelete={}, BeforeDelete afterDelete={}, InventorySummary summary={},std::function<unsigned()> pause={})
        : root_(root),stop_(stop),log_(log),beforeDelete_(std::move(beforeDelete)),afterDelete_(std::move(afterDelete)),summary_(std::move(summary)),pause_(std::move(pause)) {
        while(root_.filename().empty() && root_.has_parent_path() && root_!=root_.root_path())
            root_=root_.parent_path();
    }
    SweepStats Run() {
        stats_={}; now_=Now();
        // Fail closed on bad layout, and pin the registry path before reading.
        std::string error;
        if(server_layout_binding::detail::InspectRoot(root_.wstring(),error)!=
            server_layout_binding::detail::RootState::Active) { ++stats_.failed; return stats_; }
        const auto state=root_/L".fsync_state",registry=state/L"layout_v8614";
        // Pin every ordinary ancestor of ServerRoot, not just its last
        // component, so an ancestor rename cannot redirect a later delete.
        std::vector<std::filesystem::path> ancestors;
        for(auto cur=root_; !cur.empty() && cur!=cur.root_path();cur=cur.parent_path())
            ancestors.push_back(cur);
        std::vector<UniqueHandle> rootPins;
        for(auto it=ancestors.rbegin();it!=ancestors.rend();++it) {
            auto pin=PinDirectory(*it);
            if(!pin){++stats_.failed;return stats_;}
            rootPins.push_back(std::move(pin));
        }
        auto statePin=PinDirectory(state);auto registryPin=PinDirectory(registry);
        if(rootPins.empty() || !statePin || !registryPin) {++stats_.failed;return stats_;}
        std::error_code ec;
        for(std::filesystem::directory_iterator it(registry,ec),end; !ec && it!=end && !stop_.load();it.increment(ec)) {
            const auto ip=WideToUtf8(it->path().filename().wstring());
            std::wstring probe;
            if(!server_data_layout::DataRelative(ip,L"D:\\RetentionProbe",probe))continue;
            auto ipPin=PinDirectory(it->path());
            if(!ipPin){++stats_.failed;continue;}
            ScanBindings(it->path(),ip);
        }
        if(ec) ++stats_.failed;
        return stats_;
    }
private:
    void ScanBindings(const std::filesystem::path& registry,const std::string& ip) {
        std::vector<std::wstring> roots;
        std::error_code ec;
        for(std::filesystem::directory_iterator it(registry,ec),end; !ec && it!=end && !stop_.load();it.increment(ec)) {
            if(!server_layout_binding::EqualPath(it->path().extension().wstring(),L".binding"))continue;
            const DWORD attr=::GetFileAttributesW(it->path().wstring().c_str());
            std::wstring relative,source,expected;
            if(attr==INVALID_FILE_ATTRIBUTES || (attr&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) ||
                !server_layout_binding::Read(it->path().wstring(),relative,source) ||
                !server_data_layout::DataRelative(ip,source,expected) ||
                !server_layout_binding::EqualPath(relative,expected) ||
                roots.size()>=4096) {++stats_.failed;return;} // skip this IP, not guess
            // Reject the entire IP if an old short-name alias could hide a
            // physical overlap with another bound source. No deletion on guess.
            const auto dataPath=(root_/expected).wstring();
            if(!server_layout_binding::IsSafeExistingParent(dataPath,root_.wstring()) ||
               !server_layout_binding::HasOrdinaryPathSpelling(dataPath,root_.wstring())) {
                ++stats_.failed;return;
            }
            // Use the recomputed canonical path, NEVER the text from the binding.
            for(const auto& previous:roots) if(server_layout_binding::OverlapsPath(previous,expected)) {
                ++stats_.failed;return;
            }
            roots.push_back(std::move(expected));
        }
        if(ec){++stats_.failed;return;}
        for(const auto& relative:roots) {
            if(stop_.load())break;
            // Pin IP, drive, and each WatchRoot component, refusing junctions,
            // reserved metadata names, and paths missing from the actual disk.
            std::vector<UniqueHandle> pins;
            auto dir=root_; bool safe=true;
            for(const auto& part:std::filesystem::path(relative)) {
                if(!server_data_layout::SafeComponent(part.wstring()) || PrivateName(part.wstring())) {safe=false;break;}
                dir/=part;
                auto pin=PinDirectory(dir);
                if(!pin){safe=false;break;}
                pins.push_back(std::move(pin));
            }
            if(safe && !pins.empty() && server_layout_binding::HasOrdinaryPathSpelling(dir.wstring(),root_.wstring()))
            {
                // Only pass on complete, unambiguous receipt-backed counts.
                // Do not open any additional file or alter deletion decisions.
                const auto before=stats_;
                simple_=bool(summary_);managed_=0;
                Walk(dir,ip,0,dir.wstring());
                if(simple_&&!stop_.load()&&before.failed==stats_.failed&&before.skipped==stats_.skipped&&
                   before.busy==stats_.busy&&managed_>=stats_.deleted-before.deleted){
                    try{summary_(dir.wstring(),pins.back().get(),managed_-(stats_.deleted-before.deleted));}
                    catch(...){}
                }
            }
            else ++stats_.skipped;
        }
    }
    void Walk(const std::filesystem::path& dir,const std::string& ip,unsigned depth,const std::wstring& sourceRoot) {
        if(stop_.load() || depth>256){simple_=false;return;}
        WIN32_FIND_DATAW fd{};
        FindGuard find{::FindFirstFileW((dir/L"*").wstring().c_str(),&fd)};
        if(find.h==INVALID_HANDLE_VALUE) {
            if(::GetLastError()!=ERROR_FILE_NOT_FOUND) ++stats_.failed;
            return;
        }
        do {
            if(stop_.load())break;
            const std::wstring name(fd.cFileName);
            if(name==L"." || name==L"..")continue;
            ++stats_.visited;
            // Bounded memory (DFS) and low duty cycle; no file content hashing.
            if(stats_.visited%128==0) ::Sleep(pause_?pause_():20);
            if(PrivateName(name) || !server_data_layout::SafeComponent(name) ||
               (fd.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)) {++stats_.skipped;continue;}
            const auto path=dir/name;
            if(fd.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) {
                auto pin=PinDirectory(path);
                if(pin) Walk(path,ip,depth+1,sourceRoot); else ++stats_.skipped;
                continue;
            }
            if(IsClientDeletedFileName(name))continue;
            if(!CandidateAttributes(fd.dwFileAttributes)){simple_=false;continue;}
            auto status=ReceiptStatus::Error;
            const bool eligible=Eligible(path.wstring(),Ticks(fd.ftCreationTime),Ticks(fd.ftLastWriteTime),now_,&status);
            if(simple_){
                if(status!=ReceiptStatus::Present||name.find(L" (")!=std::wstring::npos)simple_=false;
                else ++managed_;
            }
            if(!eligible)continue;
            std::uint64_t bytes=0;
            switch(DeleteExpired(path,ip,now_,stop_,bytes,[&]{
                return !beforeDelete_ || beforeDelete_(sourceRoot,path.wstring());
            })) {
            case DeleteResult::Deleted:
                ++stats_.deleted;stats_.bytes+=bytes;
                // Notification only, after the exclusive delete gate has been released.
                if(afterDelete_)try{afterDelete_(sourceRoot,path.wstring());}catch(...){}
                break;
            case DeleteResult::Busy: ++stats_.busy;break;
            case DeleteResult::Failed:
                if(++stats_.failed<=5 && log_)
                    log_->Log(LogLevel::Warn,"RETENTION_7D cannot delete (locked/access/history not durable or identity unknown): "+WideToUtf8(path.wstring()));
                break;
            case DeleteResult::NotEligible: ++stats_.skipped;break;
            case DeleteResult::Stopped: break;
            }
        } while(::FindNextFileW(find.h,&fd));
        if(!stop_.load() && ::GetLastError()!=ERROR_NO_MORE_FILES) ++stats_.failed;
    }
    std::filesystem::path root_;
    const std::atomic<bool>& stop_;
    Logger* log_;
    BeforeDelete beforeDelete_,afterDelete_;
    InventorySummary summary_;
    std::function<unsigned()> pause_;
    bool simple_=false;
    uint64_t managed_=0;
    SweepStats stats_{};
    std::uint64_t now_=0;
};
}} // namespace fsyn::retention
