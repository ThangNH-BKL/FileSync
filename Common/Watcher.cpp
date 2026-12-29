#include "pch.h"
#include "Watcher.h"
#include "Logger.h"
#include "Util.h"
#include "PathSanitizer.h"
#include "LogFolderPolicy.h"
#include "SourceRootGuard.h"
#include "DirectorySync.h"
#include <utility>

namespace fsyn {
namespace {
constexpr auto kDebounce = std::chrono::milliseconds(500);
constexpr DWORD kReopenDelayMs = 1000;
constexpr DWORD kNotifyFilter =
    FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
    FILE_NOTIFY_CHANGE_SIZE     | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_CREATION;
constexpr uint64_t kEpochFiletime = 116444736000000000ull;

int64_t FiletimeToUnixNs(ULARGE_INTEGER u) {
    return u.QuadPart > kEpochFiletime
        ? (int64_t)((u.QuadPart - kEpochFiletime) * 100ull)
        : 0;
}
} // namespace

Watcher::Watcher(const std::wstring& rootUtf16, EventFn onEvent, Logger* log, RecoveryFn onRecovery,
                 const std::wstring& expectedFolderId, RecoveryFn onRootLost, DirectoryFn onDirectory,
                 const std::string& sourceId, std::shared_ptr<void> pinned)
    : root_(rootUtf16), expectedFolderId_(expectedFolderId),
      onEvent_(std::move(onEvent)),
      onRecovery_(std::move(onRecovery)),
      onRootLost_(std::move(onRootLost)),
      onDirectory_(std::move(onDirectory)),
      sourceId_(sourceId), pinned_(std::move(pinned)),
      log_(log),
      buf_(64 * 1024) {
    PathSanitizer::NormalizeRoot(root_, rootNorm_);
}

Watcher::~Watcher() { Stop(); }

bool Watcher::Start() {
    if (th_.joinable()) return true;

    ovEvent_   = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ovEvent_ || !stopEvent_) {
        Stop();
        return false;
    }
    try {
        th_ = std::thread(&Watcher::ThreadProc, this);
    } catch (...) {
        Stop();
        throw;
    }
    return true;
}

void Watcher::Stop() {
    if (stopEvent_) SetEvent(stopEvent_);
    if (th_.joinable()) th_.join();
    pinned_.reset();
    if (ovEvent_)   { CloseHandle(ovEvent_);   ovEvent_ = nullptr; }
    if (stopEvent_) { CloseHandle(stopEvent_); stopEvent_ = nullptr; }
}

void Watcher::ThreadProc() {
    bool recovering = false;
    while (WaitForSingleObject(stopEvent_, 0) == WAIT_TIMEOUT) {
        const bool verify=!expectedFolderId_.empty();
        const HANDLE directory = CreateFileW(root_.c_str(), FILE_LIST_DIRECTORY|(verify?FILE_READ_ATTRIBUTES:0),
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED | (verify?FILE_FLAG_OPEN_REPARSE_POINT:0), nullptr);
        DWORD error = ERROR_SUCCESS;
        if (directory == INVALID_HANDLE_VALUE) {
            error = GetLastError();
        } else {
            // Validate the actual handle being armed; a pathname-only check
            // before CreateFile could attach this worker to a replacement.
            try{if(verify)error=source_retry::CheckHandle(directory,expectedFolderId_,root_,sourceId_,pinned_.get());}
            catch(...){error=ERROR_OUTOFMEMORY;}
            if(error==ERROR_SUCCESS)error=WatchDirectory(directory, recovering);
            CloseHandle(directory);
        }
        if (WaitForSingleObject(stopEvent_, 0) != WAIT_TIMEOUT) break;
        // A renamed folder can still have a perfectly readable old handle.
        // Interrupt only its socket, including a blocked delta transfer.
        if(verify&&onRootLost_&&source_retry::ProbeDirectory(root_,expectedFolderId_,sourceId_,pinned_.get())!=ERROR_SUCCESS){
            onRootLost_();
            pending_.clear();hasPending_.store(false);
        }
        if (!recovering && log_)
            log_->LogWin32(LogLevel::Warn, "Watcher: notifications unavailable; reopening folder", error);
        recovering = true;
        if (WaitForSingleObject(stopEvent_, kReopenDelayMs) != WAIT_TIMEOUT) break;
    }

    for(const auto& kv:pending_)if(onEvent_)onEvent_(kv.second.msg);
    pending_.clear();
}

DWORD Watcher::WatchDirectory(HANDLE directory, bool& recovering) {
    if (WaitForSingleObject(stopEvent_, 0) != WAIT_TIMEOUT) return ERROR_SUCCESS;
    OVERLAPPED request{};
    bool outstanding = false;
    const auto arm = [&]() -> DWORD {
        if (!ResetEvent(ovEvent_)) return GetLastError();
        request = {};
        request.hEvent = ovEvent_;
        if (!ReadDirectoryChangesW(directory, buf_.data(), static_cast<DWORD>(buf_.size()),
                                   TRUE, kNotifyFilter, nullptr, &request, nullptr)) {
            const auto error = GetLastError();
            if (error != ERROR_IO_PENDING) return error;
        }
        outstanding = true;
        return ERROR_SUCCESS;
    };

    DWORD error = arm();
    if (error != ERROR_SUCCESS) return error;
    const bool resumed = std::exchange(recovering, false);
    try {
        if (resumed && log_)
            log_->Log(LogLevel::Info, "Watcher: monitoring restored; requesting full inventory");
        // The first inventory may have started while this thread opened the
        // directory. Signal only after the notification request is armed.
        if ((resumed || onRecovery_) && WaitForSingleObject(stopEvent_, 0) == WAIT_TIMEOUT)
            RequestRecovery();
        monitoring_.store(true);

        const HANDLE waits[] = { stopEvent_, ovEvent_ };
        auto nextCheck=std::chrono::steady_clock::now()+std::chrono::seconds(1);
        while (true) {
            const auto wait = WaitForMultipleObjects(2, waits, FALSE, 100);
            if (wait == WAIT_OBJECT_0) break;
            if(!expectedFolderId_.empty() && std::chrono::steady_clock::now()>=nextCheck){
                // A renamed directory can remain valid on the old handle for
                // hours. Cancel and drain pending I/O before any new watch.
                error=source_retry::ProbeDirectory(root_,expectedFolderId_,sourceId_,pinned_.get());
                if(error!=ERROR_SUCCESS)break;
                nextCheck=std::chrono::steady_clock::now()+std::chrono::seconds(1);
            }
            if (wait == WAIT_OBJECT_0 + 1) {
                DWORD bytes = 0;
                if (!GetOverlappedResult(directory, &request, &bytes, FALSE)) {
                    error = GetLastError();
                    outstanding = error == ERROR_IO_INCOMPLETE;
                    if (error != ERROR_NOTIFY_ENUM_DIR) break;
                    bytes = 0;
                } else {
                    outstanding = false;
                }
                if (bytes > 0) ProcessBuffer(bytes);
                error = arm();
                if (error != ERROR_SUCCESS) break;
                if (bytes == 0) {
                    if (log_) log_->Log(LogLevel::Warn, "Watcher: notification overflow; requesting full inventory");
                    RequestRecovery();
                }
            } else if (wait != WAIT_TIMEOUT) {
                error = GetLastError();
                break;
            }
            FlushMatured();
            hasPending_.store(!pending_.empty());
        }
    } catch (...) {
        error = ERROR_UNHANDLED_EXCEPTION;
    }
    monitoring_.store(false);
    if (outstanding) {
        CancelIoEx(directory, &request);
        // CancelIoEx only requests cancellation. Keep the OVERLAPPED and
        // notification buffer alive until the kernel completes this read.
        DWORD ignored = 0;
        GetOverlappedResult(directory, &request, &ignored, TRUE);
    }
    return error;
}

void Watcher::ProcessBuffer(DWORD bytes) {
    const BYTE* p   = buf_.data();
    const BYTE* end = p + bytes;
    std::wstring pendingOld;
    bool         haveOld = false;

    while (p < end) {
        auto* fni = (const FILE_NOTIFY_INFORMATION*)p;
        std::wstring name(fni->FileName, fni->FileNameLength / sizeof(WCHAR));

        switch (fni->Action) {
            case FILE_ACTION_ADDED:
                AddPending(WideToUtf8(name), FileAction::Created);
                break;
            case FILE_ACTION_MODIFIED:
                AddPending(WideToUtf8(name), FileAction::Modified);
                break;
            case FILE_ACTION_REMOVED:
                AddPending(WideToUtf8(name), FileAction::Deleted);
                break;
            case FILE_ACTION_RENAMED_OLD_NAME:
                if (haveOld) RequestRecovery();
                pendingOld = name;
                haveOld = true;
                break;
            case FILE_ACTION_RENAMED_NEW_NAME:
                if (haveOld) {
                    AddPending(WideToUtf8(pendingOld), FileAction::Renamed, WideToUtf8(name));
                    haveOld = false;
                } else {
                    AddPending(WideToUtf8(name), FileAction::Created);
                }
                break;
            default: break;
        }

        if (fni->NextEntryOffset == 0) break;
        p += fni->NextEntryOffset;
    }
    if (haveOld) RequestRecovery(); // split or missing rename pair
}

void Watcher::AddPending(const std::string& relPath, FileAction action,
                         const std::string& newRelPath) {
    if (relPath.empty()) return;

    // Removing or moving a file also modifies its former parent.
    if (onDirectory_) {
        onDirectory_(directory_sync::Parent(relPath));
        if (!newRelPath.empty()) onDirectory_(directory_sync::Parent(newRelPath));
    }
    FileEventMsg msg;
    msg.action     = action;
    msg.relPath    = relPath;
    msg.newRelPath = newRelPath;
    msg.size       = 0;
    msg.mtimeNs    = 0;

    // A directory rename only reports the two parent names, not removals
    // for every descendant. Reconcile once through the existing bounded
    // recovery path. Never synthesize delete intents for a renamed tree.
    if (action == FileAction::Renamed && !newRelPath.empty() && onRecovery_ &&
        !log_folder::ExcludedSyncDirectory(relPath)) {
        const auto destination = JoinPath(rootNorm_, Utf8ToWide(newRelPath));
        const DWORD attributes = GetFileAttributesW(destination.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)
            && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
            RequestRecovery();
        }
    }
    if (!log_folder::NormalizeEvent(msg)) return;
    // Stat target cua event (deleted: file may already be absent).
    std::wstring targetRel = Utf8ToWide(log_folder::Target(msg));
    std::wstring full = JoinPath(rootNorm_, targetRel);
    // A renamed excluded directory can become eligible at its new path.
    const bool targetExcluded=log_folder::ExcludedSyncDirectory(targetRel);
    const bool fromExcludedDirectory=action==FileAction::Renamed &&
        log_folder::ExcludedSyncDirectory(relPath);
    if(targetExcluded || fromExcludedDirectory) {
        const DWORD attrs=GetFileAttributesW(full.c_str());
        if(attrs!=INVALID_FILE_ATTRIBUTES && (attrs&FILE_ATTRIBUTE_DIRECTORY)) {
            if(targetExcluded) return;
            QueueDirectoryContents(full); return;
        }
        // Preserve deletion notifications for files with a marker in their basename.
        if(attrs==INVALID_FILE_ATTRIBUTES && log_folder::ExcludedDirectory(targetRel)) return;
    }

    const DWORD attrs=GetFileAttributesW(full.c_str());
    if(attrs!=INVALID_FILE_ATTRIBUTES && (attrs&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))) {
        pending_.erase(log_folder::Target(msg));
        if (onDirectory_ && !(attrs & FILE_ATTRIBUTE_REPARSE_POINT) && !targetExcluded)
            onDirectory_(log_folder::Target(msg));
        if(!(attrs&FILE_ATTRIBUTE_REPARSE_POINT) && !targetExcluded &&
           (action==FileAction::Created || action==FileAction::Renamed)) QueueDirectoryContents(full);
        return;
    }
    if (action == FileAction::Deleted) {
        const auto pending = pending_.find(msg.relPath);
        if (pending != pending_.end()) {
            // A file can disappear before the debounce window completes.
            // Let the worker report that observed file if it is now missing.
            if (onEvent_) onEvent_(pending->second.msg);
            pending_.erase(pending);
        }
        if (onEvent_) onEvent_(msg);
        return;
    }
    uint64_t sz = 0;
    int64_t  mt = 0;
    if (StatFile(full, sz, mt)) {
        msg.size    = sz;
        msg.mtimeNs = mt;
    }

    const auto& key = log_folder::Target(msg);
    if(pending_.size()>=10000 && pending_.find(key)==pending_.end()){RequestRecovery();return;}
    hasPending_.store(true);
    auto& slot = pending_[key];
    if(slot.firstChange==std::chrono::steady_clock::time_point{})slot.firstChange=std::chrono::steady_clock::now();
    slot.msg        = msg;
    slot.lastChange = std::chrono::steady_clock::now();
}

// For an added/renamed directory, queue existing children instead of
// disconnecting a healthy transfer for an ordinary folder notification.
void Watcher::QueueDirectoryContents(const std::wstring& first){
    std::vector<std::wstring> stack{first};size_t visited=0;
    while(!stack.empty()){
        if(stopEvent_&&WaitForSingleObject(stopEvent_,0)==WAIT_OBJECT_0)return;
        auto dir=std::move(stack.back());stack.pop_back();
        if (onDirectory_) {
            auto relative = dir.substr(rootNorm_.size());
            if (!relative.empty() && (relative.front()==L'\\' || relative.front()==L'/')) relative.erase(0,1);
            onDirectory_(WideToUtf8(relative)); // includes empty descendants
        }
        WIN32_FIND_DATAW fd{};HANDLE h=FindFirstFileW(JoinPath(dir,L"*").c_str(),&fd);
        if(h==INVALID_HANDLE_VALUE){const DWORD code=GetLastError();if(code!=ERROR_FILE_NOT_FOUND&&code!=ERROR_PATH_NOT_FOUND)RequestRecovery();continue;}
        bool overflow=false;
        do {
            if(wcscmp(fd.cFileName,L".")==0||wcscmp(fd.cFileName,L"..")==0)continue;
            if(++visited>2048){overflow=true;break;}
            if(fd.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)continue;
            auto full=JoinPath(dir,fd.cFileName);
            if(fd.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY){
                if(!log_folder::ExcludedSyncDirectory(fd.cFileName)) stack.push_back(std::move(full));
                continue;
            }
            auto rel=full.substr(rootNorm_.size());
            if(!rel.empty()&&(rel[0]==L'\\'||rel[0]==L'/'))rel.erase(0,1);
            AddPending(WideToUtf8(rel),FileAction::Created);
        }while(FindNextFileW(h,&fd));
        const auto code=GetLastError();FindClose(h);
        if(overflow||code!=ERROR_NO_MORE_FILES){RequestRecovery();return;}
    }
}
void Watcher::FlushMatured() {
    auto now = std::chrono::steady_clock::now();
    std::vector<std::string> ready;
    for (const auto& kv : pending_) {
        if (now - kv.second.lastChange >= kDebounce || now-kv.second.firstChange>=std::chrono::seconds(5)) ready.push_back(kv.first);
    }
    for (const auto& k : ready) {
        auto it = pending_.find(k);
        if (it != pending_.end()) {
            if (onEvent_) onEvent_(it->second.msg);
            pending_.erase(it);
        }
    }
}

void Watcher::RequestRecovery() {
    if (onRecovery_) {
        // Do not enumerate millions of paths in watcher memory on overflow.
        // The worker reconnects and streams a fresh inventory in bounded batches.
        onRecovery_();
    } else {
        FullRescan();
    }
}

void Watcher::FullRescan() {
    // Chỉ gọi khi buffer overflow. Emit Created cho mọi file hiện có.
    std::vector<std::wstring> stack{ rootNorm_ };
    while (!stack.empty()) {
        if (WaitForSingleObject(stopEvent_, 0) != WAIT_TIMEOUT) return;
        std::wstring dir = stack.back(); stack.pop_back();
        std::wstring pat = JoinPath(dir, L"*");
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(pat.c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            std::wstring full = JoinPath(dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if(!(fd.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) &&
                   !log_folder::ExcludedSyncDirectory(fd.cFileName)) stack.push_back(full);
            } else {
                if(fd.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) continue;
                std::wstring rel = full.substr(rootNorm_.size());
                if (!rel.empty() && (rel[0] == L'\\' || rel[0] == L'/')) rel = rel.substr(1);
                FileEventMsg ev;
                ev.action  = FileAction::Created;
                ev.relPath = WideToUtf8(rel);
                if(log_folder::ExcludedFile(ev.relPath)) continue;
                ULARGE_INTEGER u; u.LowPart = fd.ftLastWriteTime.dwLowDateTime;
                u.HighPart = fd.ftLastWriteTime.dwHighDateTime;
                ev.mtimeNs = FiletimeToUnixNs(u);
                ev.size    = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                pending_[ev.relPath] = { ev, std::chrono::steady_clock::now(), std::chrono::steady_clock::now() };
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
}

bool Watcher::StatFile(const std::wstring& path, uint64_t& size, int64_t& mtimeNs) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return false;
    if (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return false;
    size = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
    ULARGE_INTEGER u; u.LowPart = fad.ftLastWriteTime.dwLowDateTime;
    u.HighPart = fad.ftLastWriteTime.dwHighDateTime;
    mtimeNs = FiletimeToUnixNs(u);
    return true;
}

} // namespace fsyn
