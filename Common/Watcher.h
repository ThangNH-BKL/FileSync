#pragma once
// Watcher.h — ReadDirectoryChangesW (overlapped, bWatchSubtree, 64KB buffer).
// Debounce 500ms theo relPath. Phát event qua callback.
// Buffer overflow → signal recovery; Client reconnects for a new inventory.

#include "Protocol.h"
#include <windows.h>
#include <functional>
#include <memory>
#include <string>
#include <atomic>
#include <thread>
#include <chrono>
#include <unordered_map>
#include <vector>

namespace fsyn {
class Logger;

class Watcher {
public:
    using EventFn = std::function<void(const FileEventMsg&)>;
    using DirectoryFn = std::function<void(const std::string&)>;
    using RecoveryFn = std::function<void()>;

    Watcher(const std::wstring& rootUtf16, EventFn onEvent, Logger* log, RecoveryFn onRecovery = {},
            const std::wstring& expectedFolderId = {}, RecoveryFn onRootLost = {},
            DirectoryFn onDirectory = {}, const std::string& sourceId = {},
            std::shared_ptr<void> pinned = {});
    ~Watcher();
    Watcher(const Watcher&) = delete;
    Watcher& operator=(const Watcher&) = delete;

    bool Start();
    void Stop();
    bool IsMonitoring() const { return monitoring_.load(); }
    bool HasPending() const { return hasPending_.load(); }

private:
    void ThreadProc();
    DWORD WatchDirectory(HANDLE directory, bool& recovering);
    void ProcessBuffer(DWORD bytes);
    void AddPending(const std::string& relPath, FileAction action,
                    const std::string& newRelPath = "");
    void FlushMatured();
    void QueueDirectoryContents(const std::wstring& full);
    void FullRescan(); // Legacy fallback if no recovery callback is provided.
    void RequestRecovery();
    bool StatFile(const std::wstring& path, uint64_t& size, int64_t& mtimeNs);

    std::wstring    root_;
    std::wstring    rootNorm_;
    std::wstring    expectedFolderId_;
    EventFn         onEvent_;
    RecoveryFn      onRecovery_;
    RecoveryFn      onRootLost_;
    DirectoryFn     onDirectory_;
    std::string     sourceId_;
    std::shared_ptr<void> pinned_;
    Logger*         log_;

    HANDLE          ovEvent_   = nullptr;
    HANDLE          stopEvent_ = nullptr;
    std::atomic<bool> monitoring_{false};
    std::atomic<bool> hasPending_{false};
    std::vector<BYTE> buf_;
    std::thread     th_;

    struct Pending {
        FileEventMsg                          msg;
        std::chrono::steady_clock::time_point lastChange;
        std::chrono::steady_clock::time_point firstChange{};
    };
    std::unordered_map<std::string, Pending> pending_;  // chỉ watcher thread dùng
};

} // namespace fsyn
