#pragma once
// ServerEngine.h — listen socket, accept thread, quản lý ClientSession*.

#include "Protocol.h"
#include "ClientConnectionInfo.h"
#include "Callbacks.h"
#include "TransferProgress.h"
#include "GlobalTransferControl.h"
#include "ExtensionFilter.h"
#include "Scheduler.h"
#include "HostKeyPolicy.h"
#include "LatestOnlyRelayPolicy.h"
#include "VerificationBenchmark.h"
#include "OfflineInventory.h"
#include "ExeCopyPolicy.h"
#include <windows.h>
#include <winsock2.h>
#include <string>
#include <thread>
#include <atomic>
#include <mutex>
#include <vector>
#include <memory>

namespace fsyn {
class Logger;
class ClientSession;
class SchedulerThread;
namespace retention_history {class History;}
namespace fast_unchanged {class VerifiedIndex;}

class ServerEngine {
public:
    struct Config {
        uint16_t     port = 0;
        std::string  token;
        std::wstring serverRootUtf16;
        bool         skipLogFiles = false; // independent of All (*)
        std::string  folderFilterSpec; // empty disables filtering by directory name
        std::string  excludedFolders, excludedFiles;
        std::string  extFilterSpec;   // "*.txt,*.log" hoặc "*"
        SchedConfig  sched;
        size_t       maxClients = 512;
        std::shared_ptr<inventory::Coordinator> inventory;
        unsigned     maxActiveTransfers = 12;
        // Explicit dialog values take precedence over legacy environment overrides.
        // False for non-UI/legacy callers, which retain FILESYNC_* compatibility.
        bool         limitsFromDialog = false;
        bool         autoDeleteAfter7Days = false; // explicit Server-only opt-in
        bool         noResyncDeleted = false;
        bool         verificationOptionsFromDialog = false;
        bool         fastUnchangedEnabled = true;
        bool         comparisonLogEnabled = false;
        std::shared_ptr<HostKeyPolicy> hostKeyPolicy; // shared live pause-list
        std::shared_ptr<LatestOnlyRelayPolicy> latestOnlyRelayPolicy;
        uint64_t     inboundBytesPerSecond = 4ull * 1024 * 1024;
        bool         adaptiveServerFlow = true;
        bool         autoDisk = true;
        uint64_t     adaptiveMaximumBytesPerSecond = 10ull * 1024 * 1024;
        uint64_t     maxInventorySpoolBytes = 64ull * 1024 * 1024 * 1024; // Admission limit; NOT proof of load capacity.
    };

    ServerEngine(const Config& cfg, IUiCallbacks* ui);
    ~ServerEngine();
    ServerEngine(const ServerEngine&) = delete;
    ServerEngine& operator=(const ServerEngine&) = delete;

    bool Start();
    void Stop();
    bool IsRunning() const { return running_.load(); }

    // UI có thể gọi để biết danh sách client
    std::vector<std::pair<std::string, std::string>> ClientList() const; // <hostKey, peerIp>
    std::vector<ClientConnectionInfo> ClientListDetails() const; // UI only, includes original WatchRoot
    void ReconnectLatestOnlyRelayIp(const std::string& ip);
    // True means queued on one matching live session, never that Client exited.
    bool RequestClientExitForCopy(const std::string& hostKey,const std::string& peerIp,
        const std::string& watchRoot,const exe_copy::Record& request,std::string& error);
    disk::Status DiskStatus() const {return transferControl_?transferControl_->Status():disk::Status{};}
    TransferProgress GetProgress() const; // aggregate of currently connected sessions

private:
    void AcceptThreadProc();
    void FlowMonitorProc();
    void RetentionThreadProc();
    void AdmitSocket(SOCKET client, const sockaddr_in& peer);
    void OnSessionDead(ClientSession* s);
    void OnSchedulerFlip(bool inWindow);

    Config                        cfg_;
    verification_benchmark::Options verificationOptions_;
    IUiCallbacks*                 ui_;
    std::unique_ptr<Logger>       log_;
    ExtensionFilter               filter_;
    std::unique_ptr<Scheduler>    sched_;
    std::unique_ptr<SchedulerThread> schedThread_;

    SOCKET                        listenSock_ = INVALID_SOCKET;
    std::thread                   acceptThread_;
    std::thread                   flowMonitorThread_;
    std::thread                   retentionThread_,inventoryThread_;
    std::atomic<bool>             stop_{false};
    std::atomic<bool>             running_{false};

    mutable std::mutex            sessionsMu_;
    std::vector<std::unique_ptr<ClientSession>> sessions_;
    std::shared_ptr<GlobalTransferControl> transferControl_;
    std::shared_ptr<retention_history::History> deletionHistory_;
    std::shared_ptr<fast_unchanged::VerifiedIndex> verifiedIndex_;
};

} // namespace fsyn
