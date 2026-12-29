#pragma once
// ClientEngine.h — Engine phía Client. Thread worker làm toàn bộ I/O mạng.
// UI chỉ nhận callback qua IUiCallbacks.

#include "Protocol.h"
#include "V5Wire.h"
#include "Callbacks.h"
#include <windows.h>
#include <winsock2.h>
#include <string>
#include <thread>
#include <atomic>
#include <memory>
#include <array>
#include <unordered_map>
#include <unordered_set>
#include "DirectorySync.h"
#include <chrono>
#include <functional>
#include "SourceRetryPolicy.h"
#include "SafeDeferredSyncPolicy.h"
#include "ClientHealth.h"
#include "ExtensionFilter.h"
#include <mutex>

namespace fsyn {
class Watcher;
class Logger;
class FrameCodec;
class SyncQueue;
class SegmentedEventLog;

class ClientEngine {
public:
    struct Config {
        // Kept at original enrollment spelling for WAL scope and server routing.
        // All file operations below use watchRootUtf16, the actual physical path.
        std::string  serverIp;
        uint16_t     port = 0;
        std::wstring watchRootUtf16;
        std::string  token;
        bool durableQueue = true; // production default; native duplicate-session test can opt out
        std::string  hostname;   // rỗng → tự lấy
        std::wstring queueDirectory; // optional service-owned WAL directory
        std::wstring logDirectory;   // optional service-owned diagnostics directory
        bool centralManaged = false; // membership in the shared service on this PC
        std::function<void(const std::string& code,const std::string& detail,const std::string& action,
                           uint32_t winError,uint32_t attempts)> reportProblem;
        std::wstring managedFolderId; // optional Manager-enrolled directory fingerprint
        std::wstring stableWatchRoot;
        std::function<bool()> publishReady; // per-worker local readiness, never a network command
        std::string sourceId; // existing service key (never derived from the new path)
    };

    ClientEngine(const Config& cfg, IUiCallbacks* ui);
    ~ClientEngine();
    ClientEngine(const ClientEngine&) = delete;
    ClientEngine& operator=(const ClientEngine&) = delete;

    bool Start();
    void Stop(const char* reason="explicit stop/destruction");
    bool IsRunning() const { return running_.load(); }
    bool IsWatcherMonitoring() const;
    // Read after Stop, before destroying the engine. A disconnect is not this proof.
    bool LastDurableStopHealthy() const { return lastDurableStopHealthy_.load(); }
    struct QueueStatus {uint64_t wal=0,ram=0,deferred=0,oldestSeconds=0,retries=0,walBytes=0,walFlushes=0,walReclaimed=0,walRejected=0;bool walHealthy=true,walPressure=false;};
    QueueStatus GetQueueStatus() const {std::lock_guard<std::mutex> g(queueStatusMu_);return queueStatus_;}

private:
    void WorkerThreadProc();
    bool CheckSourceRoot(bool confirmBinding=false);
    bool GuardTransferRoot();
    std::wstring watchedId_; // set before starting watcher and network threads
    void NoteDirectoryFailure(const std::wstring& path, DWORD error);
    source_retry::Issue directoryProblem_; // worker thread only
    void NoteConnectionFailure(client_health::ReconnectReason reason);
    void CancelConnection(client_health::ReconnectReason reason=client_health::ReconnectReason::TransferOrProtocol);
    client_health::Report HealthReport(uint64_t attempts,client_health::ReconnectReason reason) const;
    void CloseSocket();
    void PublishQueueStatus();
    void TrackSourceIdentity(const std::string& path, const std::string& identity);
    std::mutex sourceIdentitiesMu_;
    std::unordered_map<std::string, std::string> sourceIdentities_;
    std::unordered_set<std::string> sourceParents_;
    std::wstring moveJournal_;
    void OnWatcherEvent(const FileEventMsg& ev);

    bool DoConnect(std::string& err);
    bool DoHandshake(FrameCodec& fc, std::string& err);
    bool SendSnapshot(FrameCodec& fc);
    void HandleFrame(FrameCodec& fc, MsgType type, const std::vector<uint8_t>& payload);
    void HandleExitForCopy(const std::vector<uint8_t>& payload);
    bool PublishSourceStatus(FrameCodec& fc);
    void SendCompletedReport(FrameCodec& fc);
    bool SendFileEvent(FrameCodec& fc, const FileEventMsg& ev, bool* sentOnWire = nullptr, std::string* wireIdentity = nullptr);
    void HandleSyncRequestInit(FrameCodec& fc, const SyncRequestInitMsg& m);
    void HandleVerifyRequest(FrameCodec& fc,const std::vector<uint8_t>& payload);
    size_t verifyAckCount_=0;
    int lastSourceStatus_ = -1;
    void HandleV5SignaturePage(FrameCodec& fc, const std::vector<uint8_t>& payload);
    void SendV5Delta(FrameCodec& fc);
    void HandleSyncRequestBlocks(FrameCodec& fc, const SyncRequestBlocksMsg& m);
    void DeferFile(FrameCodec& fc, const std::string& relPath, const std::string& reason);
    bool SourceMissing(const std::wstring& path) const;
    bool ReportMissingGeneration(FrameCodec& fc, const std::string& path, const std::string& id);
    void QueueSourceRetry(const FileEventMsg& event, const std::string& reason);
    void ProcessSourceRetries(FrameCodec& fc);
    bool IsSourceStable(int64_t modifiedNs) const;
    struct SourceRetry {
        FileEventMsg event;
        std::chrono::steady_clock::time_point eligibleAt{};
        uint32_t attempts = 0;
        std::chrono::steady_clock::time_point firstQueued{};
    };

    void SetState(ConnStateUi s);

    Config             cfg_;
    std::shared_ptr<void> pinnedRoot_;
    IUiCallbacks*      ui_;
    std::unique_ptr<Logger>    log_;
    std::unique_ptr<SyncQueue> queue_;
    std::unique_ptr<SegmentedEventLog> durableQueue_; // default durable watcher/deferred intents
    HANDLE durableLock_ = INVALID_HANDLE_VALUE;
    OVERLAPPED durableLockOv_{};
    std::unique_ptr<Watcher>   watcher_;

    std::thread           worker_;
    std::atomic<bool>     stop_{false};
    std::atomic<bool>     running_{false};
    std::atomic<bool>     inventoryStarted_{false};
    std::atomic<bool>     lastDurableStopHealthy_{false};
    std::atomic<bool>     skipLogFiles_{false}; // last authenticated Server policy
    std::atomic<ConnStateUi> state_{ConnStateUi::Idle};

    // Worker owns socket lifetime; Stop/heartbeat cancellation serialized against close.
    SOCKET sock_ = INVALID_SOCKET;
    std::mutex socketMu_;
    std::atomic<bool> connectionStop_{false},walHealthy_{true};
    std::atomic<client_health::ReconnectReason> connectionFailure_{client_health::ReconnectReason::None};
    bool sourceTimes_=false;
    directory_sync::Changes directoryChanges_;
    SourceFileTimes lastRootTimes_{};
    std::chrono::steady_clock::time_point nextRootSample_{};
    bool incompleteInventory_ = false;
    bool SendDirectoryChanges(FrameCodec& fc);
    ExtensionFilter serverFilter_; // worker only, authenticated handshake policy
    mutable std::mutex queueStatusMu_;
    QueueStatus queueStatus_{};
    uint64_t retryCount_=0, commitThrough_=0, walOfferSeq_=0;
    bool walOfferDeferred_=false;
    std::chrono::steady_clock::time_point nextReconcile_{};
    std::chrono::steady_clock::time_point nextQueueStatus_{},nextLongWarning_{},nextDeferLog_{};
    struct V5Context {
        std::string path;
        std::string expectedInstanceId;
        uint64_t baseSize = 0;
        uint32_t blockSize = 0;
        std::array<uint8_t,32> baseSha{};
        std::vector<uint8_t> prefix;
        std::vector<ByteSignature> signatures;
    } v5_;
    std::chrono::steady_clock::time_point commitDeadline_{};
    std::string awaitingCommit_; // Only Server FILE_COMMITTED means success.
    bool awaitingUnchanged_ = false; // Suppress unchanged-file success logs on restart.
    uint64_t awaitingSize_ = 0;
    uint8_t awaitingSha_[32] = {};
    std::unordered_map<std::string, SourceRetry> sourceRetries_; // worker thread only
    std::unordered_set<std::string> fullLiteralPaths_;           // after server SHA NACK
    std::chrono::steady_clock::time_point nextRetrySweep_{};
};

} // namespace fsyn
