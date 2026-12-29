#pragma once
// ClientSession.h — 1 thread / 1 client. Xử lý handshake, snapshot, event, chunk.
// Server engine sở hữu.

#include "Protocol.h"
#include "DirectorySync.h"
#include "SourceNote.h"
#include "ClientConnectionInfo.h"
#include "ExtensionFilter.h"
#include "SequentialTransferQueue.h"
#include "TransferProgress.h"
#include "SafeDeferredSyncPolicy.h"
#include "V5Wire.h"
#include "FileVersionStore.h"
#include "GlobalTransferControl.h"
#include "DiskSnapshotSpool.h"
#include "DistinctProgress.h"
#include "PerfDiagnostics.h"
#include "FastUnchangedPolicy.h"
#include "VerificationBenchmark.h"
#include "HostKeyPolicy.h"
#include "SourceHostIdentity.h"
#include "SessionActivity.h"
#include "ClientReportPolicy.h"
#include "Crypto.h"
#include "ExeCopyPolicy.h"
#include <shared_mutex>
#include <functional>
#include <array>
#include <windows.h>
#include <winsock2.h>
#include <string>
#include "OfflineInventory.h"
#include <thread>
#include <atomic>
#include <mutex>
#include <vector>
#include <deque>
#include <unordered_map>
#include <memory>
#include <chrono>

namespace fsyn {
class Logger;
enum class LogLevel;
class IUiCallbacks;
class FileIo;
class FrameCodec;
namespace retention_history {class History;}
namespace fast_unchanged {class VerifiedIndex;}

class ClientSession {
public:
    struct Params {
        SOCKET          sock;            // đã accept, blocking
        std::string     peerIp;
        std::wstring    serverRootUtf16; // root gốc, session sẽ tạo <root>\<hostKey>
        std::string     expectedToken;
        ExtensionFilter filter;          // bản sao (thread-safe)
        std::shared_ptr<GlobalTransferControl> transferControl;
        std::shared_ptr<HostKeyPolicy> hostKeyPolicy;
        bool latestOnlyRelay = false; // Copied from policy at connection admission.
        bool retentionEnabled = false;
        bool noResyncDeleted = false;
        std::shared_ptr<retention_history::History> deletionHistory;
        std::shared_ptr<fast_unchanged::VerifiedIndex> verifiedIndex;
        bool fastUnchangedEnabled=true;
        bool comparisonLogEnabled=false;
        std::function<void(const std::string&,bool)> inventoryConnection;
        std::shared_ptr<inventory::Coordinator> tracker;
        std::shared_ptr<inventory::LiveDeletes> expired;
    };

    ClientSession(Params params, IUiCallbacks* ui, Logger* log);
    ~ClientSession();

    void Start();
    void Stop();
    void RequestReconnect() { CancelSession(); }
    bool UsesLatestOnlyRelay() const { return params_.latestOnlyRelay; }
    // Bounded enqueue only; the owning session thread performs network I/O.
    bool EnqueueExitForCopy(const exe_copy::Record& request,std::string& error);

    bool IsInWindow() const       { return inWindow_.load(); }
    void SetInWindow(bool inWin);   // gọi từ SchedulerThread
    bool IsAlive() const            { return !dead_.load(); }
    std::string HostKey() const    { std::lock_guard<std::mutex> g(metaMu_); return hostKey_; }
    std::string PeerIp() const     { std::lock_guard<std::mutex> g(metaMu_); return peerIp_; }
    ClientConnectionInfo ConnectionInfo() const {
        std::lock_guard<std::mutex> g(metaMu_);
        std::lock_guard<std::mutex> p(progressMu_);
        auto health=publishedHealth_;
        if(health.connected){
            const auto now=client_health::NowMs();
            health.uptimeSeconds=client_health::Elapsed(now,health.connectedMs)/1000;
            health.rxAgeSeconds=sessionActivity_.RxAge(now)/1000;
        }
        return {hostKey_, peerIp_, clientWatchRoot_, publishedSyncState_,
                publishedFiles_,publishedQueue_,health,centralManaged_,relocatedRoot_};
    }
    // Thread-safe snapshot; never expose the session-owned transfer queue to MFC.
    TransferProgress GetProgress() const {
        std::lock_guard<std::mutex> g(progressMu_);
        return publishedProgress_;
    }

private:
    void LogSession(LogLevel level,const std::string& message);
    void LogSessionWin32(LogLevel level,const std::string& message,DWORD error);
    void ThreadProc();
    bool SendPendingExitForCopy(FrameCodec& codec);
    void CancelSession();
    void PublishQueueStats();
    bool DoHandshake();
    void PostNote(SourceNote note) noexcept;
    void StatusNote(const char* code,const char* action,const std::string& detail,DWORD error=0) noexcept;
    bool clearedNote_=false;
    void HandleFrame(MsgType type, const std::vector<uint8_t>& payload);
    void ObserveHeartbeat(const std::vector<uint8_t>& payload,bool allowReport);
    void HandleTreeSnapshot(const std::vector<uint8_t>& payload);
    void MaybeRequestClientReport();
    void HandleClientReport(MsgType type,const std::vector<uint8_t>& payload);
    void ResetClientReport();
    bool reportRequested_=false, reportFinished_=false, reportSlot_=false, reportFailed_=false;
    uint64_t reportBytes_=0;
    std::chrono::steady_clock::time_point reportNext_{}, reportDeadline_{};
    HANDLE reportHandle_=INVALID_HANDLE_VALUE;
    std::unique_ptr<Sha256> reportHash_;
    std::wstring reportStage_, reportDestination_;
    void HandleDirTimes(const std::vector<uint8_t>& payload);
    void HandleTreeEnd(const std::vector<uint8_t>& payload);
    void HandleSourceStatus(const std::vector<uint8_t>& payload);
    void HandleFileEvent(const std::vector<uint8_t>& payload);
    bool PrepareTransferStage(const std::wstring& destination, bool delta, std::wstring& stage) const;
    bool PublishTransferStage(const std::wstring& stage, std::wstring& destination,
                              bool replace, const uint8_t expectedSha[32], SourceFileTimes times, bool v5 = false);
    bool sourceTimes_=false;
    directory_sync::Manifest directories_;
    std::chrono::steady_clock::time_point retryDirectories_{};
    void InvalidateParents(const std::wstring& fullPath);
    void ApplyDirectoryChanges();
    bool RestoreTimes(const std::wstring& path,const FileDoneMsg& done);
    void HandleBlockHashes(const std::vector<uint8_t>& payload);
    void HandleFileChunk(const std::vector<uint8_t>& payload);
    void HandleFileDone(const std::vector<uint8_t>& payload);
    void HandleFileDeferred(const std::vector<uint8_t>& payload);
    bool ProcessClientDeletion();
    bool ResolveDestination(const std::wstring& logical, const std::string& id, VersionPlan& plan) const;
    std::deque<FileEventMsg> clientDeletions_;
    std::unordered_map<std::string, std::string> deletedGenerations_;
    bool SendV5Signatures(const std::string& path);
    bool SendRetentionSkip(const std::string& path,const std::string& id);
    bool RememberVerified(const std::wstring& destination,const std::string& id,uint64_t size,const uint8_t* sha);
    bool supportsProof_=false,skipIdentical_=false,digestWarned_=false;
    std::string deletionProof_;
    void HandleV5Begin(const std::vector<uint8_t>&);
    void HandleV5Copy(const std::vector<uint8_t>&);
    void HandleV5Check(const std::vector<uint8_t>&);
    void HandleV5Bytes(const std::vector<uint8_t>&);
    void HandleV5Finish(const std::vector<uint8_t>&);
    void HandleV5Unchanged(const std::vector<uint8_t>&);
    void FailV5(const std::string& message);
    void RetryBadReconstruction(const std::string& path);
    void TryStartNextFile();
    bool SendCommitted(const FileDoneMsg& committed, bool changed = true);
    void PublishProgress(); // called only on ThreadProc/session thread
    void FlushPendingEvents();
    void SendError(ErrorCode code, const std::string& msg);
    void SendHeartbeatAckIfNeeded(MsgType type);

    // Chuyển 1 file trong snapshot / event sang sync nếu cần
    void ScheduleSyncIfNeeded(const std::string& relPathUtf8,
                              uint64_t clientSize, int64_t mtimeNs,
                              const std::string& instanceId);

    // Tiện ích
    std::wstring FullPathOf(const std::string& relPathUtf8) const;
    void         NotifyTreeUpdate(const std::string& relPath);
    void         CloseSession();

    Params           params_;
    IUiCallbacks*    ui_;
    Logger*          log_;

    std::thread      thread_;
    std::atomic<bool> stop_{false};
    std::mutex socketMu_;
    SessionActivity sessionActivity_;
    std::atomic<bool> dead_{false};
    std::atomic<bool> inWindow_{true};
    std::atomic<bool> exitCopyReady_{false};
    std::mutex exitCopyMu_;
    exe_copy::Record exitCopyRequest_{};
    bool exitCopyPending_=false,exitCopyOutstanding_=false;
    std::chrono::steady_clock::time_point exitCopyDeadline_{};

    mutable std::mutex metaMu_;
    std::string        hostKey_;
    source_host::SessionLease sourceLease_;
    std::string        relocatedRoot_;
    std::string        clientWatchRoot_; // From authenticated HELLO, never used for server paths
    bool               centralManaged_ = false; // protected by metaMu_
    std::string        peerIp_;
    std::wstring       clientRoot_;   // V8.6.14 physical: <serverRoot>\IP\Drive\ClientPath
    std::wstring       metadataRoot_; // V8.6.14 metadata: <serverRoot>\.fsync_state\IP\Drive\ClientPath

    // Hàng đợi khi OUT_OF_WINDOW
    std::mutex                 pendingMu_;
    std::vector<FileEventMsg>  pendingEvents_;
    bool pendingOverflow_ = false;

    // Trạng thái sync đang dở, theo relPath
    struct FileSyncState {
        std::unique_ptr<FileIo> tmpFile;
        bool                    isOpen = false;
        std::wstring            journalPath;
        std::unordered_map<uint64_t, uint32_t> expectedLengths;
        std::unordered_map<uint64_t, uint32_t> expectedCrcs;
        std::unordered_map<uint64_t, bool> received;
        std::vector<uint64_t> requestedOffsets;
        uint64_t totalBytes = 0;
        uint64_t transferredBytes = 0;
        uint64_t reusedBytes = 0;
    };
    // Owned by ThreadProc only. Snapshot queues files, the server dispatches
    // just one SYNC_REQUEST_INIT at a time, and advances on FILE_COMMITTED.
    struct V5SessionState {
        bool active = false;
        std::string path;
        std::wstring destination, basePath, stagePath;
        bool destinationExistedAtStart = false;
        std::unique_ptr<FileIo> stage,copyReader;
        std::vector<uint8_t> copyBuffer;
        uint64_t dirty=0,window=0,copyWindow=0,dirtySinceMs=0;
        uint64_t baseSize = 0;
        uint64_t finalSize = 0;
        uint64_t cursor = 0;
        uint64_t transferredBytes = 0;
        uint64_t copyBytes = 0;
        uint64_t stagedBytes = 0;
        std::array<uint8_t,32> baseSha{};
        std::array<uint8_t,32> finalSha{};
        bool awaitingLiteral = false;
        uint64_t unflushedLiteralBytes = 0;
        V5Check literal;
    } v5_;
    bool FlushDeltaWindow();
    std::string v5AdvertisedPath_;
    std::wstring v5AdvertisedBasePath_, v5AdvertisedDestination_;
    bool v5AdvertisedDestinationExisted_ = false;
    bool v5AdvertisedLegacyAdoption_ = false;
    std::string v5AdvertisedInstanceId_;
    std::unordered_map<std::string, std::string> fileInstances_;
    uint32_t physicalIndex_=0;
    uint64_t v5AdvertisedSize_ = 0;
    std::array<uint8_t,32> v5AdvertisedSha_{};
    SequentialTransferQueue                       transferQueue_;
    safe_defer::RetryTracker                      retryDelays_;
    std::atomic<bool>                             fatalSession_{false};
    DiskSnapshotSpool                             snapshotSpool_;
    bool                                          snapshotSpoolFinished_ = false;
    uint64_t                                      snapshotSpoolRemaining_ = 0;
    uint64_t                                      snapshotSpoolReservedBytes_ = 0;
    void ReleaseSnapshotSpoolBudget();
    bool LoadSnapshotBatch();
    void HandleVerifyBatch(const std::vector<uint8_t>& payload);
    std::deque<TreeEntry> snapshotCandidates_;
    std::vector<TreeEntry> verifyBatch_;
    std::vector<std::wstring> verifyPaths_;
    std::vector<fast_unchanged::HashResult> verifyHashes_;
    void TryFinishVerification();
    bool waitingProbe_=false,waitingMetadata_=false,waitingTransfer_=false;
    fast_unchanged::BatchBudget batchBudget_;
    std::chrono::steady_clock::time_point hashesReceived_{};
    uint64_t probeWaitUs_=0,metadataUs_=0,diskWaitUs_=0,diskReadUs_=0,remoteUs_=0;
    std::chrono::steady_clock::time_point verifyDeadline_{},verifyStarted_{};
    uint64_t fastVerified_=0,fastCacheHits_=0,fastFallback_=0,fastBatches_=0,fastWallUs_=0;
    bool verifiedCacheWarned_=false;
    verification_benchmark::SessionReport comparisonReport_;
    void ReportComparison(HostSyncState state, bool closing, bool inventoryComplete);
    bool                                          activeTransferSlot_ = false;
    bool                                          activeVerificationSlot_ = false;
    std::shared_lock<std::shared_mutex> retentionLease_;
    void ReleaseTransferSlot();
    // Only session thread mutates these; UI reads the published copy under lock.
    TransferProgress                             progressCounters_;
    DistinctProgress distinct_;
    HostFileProgress publishedFiles_ = HostFileProgress::Loading();
    uint64_t activeTicket_=0,batchTicket_=0;
    bool countWarning_=false;
    mutable std::mutex                           progressMu_;
    TransferProgress                             publishedProgress_;
    QueueInfo publishedQueue_{};
    client_health::Snapshot publishedHealth_{};
    uint64_t retryCount_=0;
    unsigned normalSinceInventory_=0;
    bool preferNormalAfterInventory_=false;
    std::chrono::steady_clock::time_point nextQueueStats_{},nextLongWarning_{},inventoryQueuedAt_{};
    HostSyncState                                 publishedSyncState_ = HostSyncState::Syncing;
    bool                                          publishedFileInventoryComplete_ = false;
    // Session-thread-only flags; UI reads only the locked published state.
    bool                                          uiDrainingEvents_ = false;
    bool                                          uiRejectedEvent_ = false;
    bool                                          snapshotComplete_ = false;
    bool                                          sourceReady_ = false;
    perf::Clock::time_point perfSnapshotStart_{}, perfActiveStart_{};
    uint64_t perfInventoryFiles_=0,perfInventoryFrames_=0,perfSpoolWriteUs_=0;
    uint64_t perfSpoolReadUs_=0,perfFileCompleted_=0,perfFileChanged_=0;
    uint64_t perfFileWallUs_=0,perfFilePayloadBytes_=0;
    uint64_t perfMetaResolveUs_=0,perfSignatureBuildUs_=0;
    uint64_t perfStageFlushUs_=0,perfStageFlushCount_=0;
    uint64_t perfFinalShaUs_=0,perfCommitUs_=0;
    bool perfActive_=false,perfSnapshotSeen_=false;
    std::mutex                                    syncMu_;
    std::unordered_map<std::string, FileSyncState> syncState_;
};

} // namespace fsyn
