#include "pch.h"
#include "DiskSensor.h"
#include "ExitAuthorization.h"
#include "ClientEngine.h"
#include "SourceMoves.h"
#include "ReportTransport.h"
#include "Watcher.h"
#include "Logger.h"
#include "CompactSyncLog.h"
#include "FrameCodec.h"
#include "SyncQueue.h"
#include "SegmentedEventLog.h"
#include "UsnJournalGuard.h"
#include <filesystem>
#include "Util.h"
#include "PathSanitizer.h"
#include "FileIo.h"
#include "Crypto.h"
#include "DeltaSync.h"
#include "ByteRangeDelta.h"
#include "V5Wire.h"
#include "FileInstanceId.h"
#include "PerfDiagnostics.h"
#include "SafeDeferredSyncPolicy.h"
#include "LogFolderPolicy.h"
#include "FastUnchangedFile.h"
#include "AdaptiveVerification.h"
#include "SourceBatchVerification.h"
#include "SourceRootGuard.h"
#include "ServerDataLayout.h"
#include "ClientReportPolicy.h"
#include "ServerFileTimes.h"
#include <chrono>
#include <algorithm>

namespace fsyn {
namespace {
// Display data only. Never resolve a client path on the server, change HELLO's
// binding, move the WAL or replace the actual directory used by the watcher.
std::wstring LocationSpelling(std::wstring path){
    for(auto& c:path)if(c==L'/')c=L'\\';
    while(path.size()>3&&path.back()==L'\\')path.pop_back();
    return path;
}
bool SameSpelling(const std::wstring& a,const std::wstring& b){
    return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_EQUAL;
}
bool VerifiedLongName(const std::wstring& path,const std::wstring& folderId,std::wstring& result,const std::string& source){
    std::vector<std::wstring> parts;
    if(!server_data_layout::ParseWatchRoot(path,parts))return false;
    // Only the managed local directory is eligible. Check both spellings
    // against the registered NTFS identity, including marker proof if the creation time changed.
    if(source_retry::ProbeDirectory(path,folderId,source)!=ERROR_SUCCESS)return false;
    wchar_t buf[1025]{};
    const auto n=GetLongPathNameW(path.c_str(),buf,_countof(buf));
    if(!n||n>=_countof(buf))return false;
    std::wstring expanded(buf,n);
    if(!server_data_layout::ParseWatchRoot(expanded,parts)||
       (!SameSpelling(path,expanded)&&source_retry::ProbeDirectory(expanded,folderId,source)!=ERROR_SUCCESS))return false;
    result=std::move(expanded);
    return true;
}
std::string ReportLocation(const ClientEngine::Config& cfg,const std::string& fallback){
    try{
        const auto current=LocationSpelling(cfg.watchRootUtf16);
        const auto original=LocationSpelling(cfg.stableWatchRoot);
        if(SameSpelling(current,original))return WideToUtf8(original);
        std::wstring expanded,registered;
        if(!VerifiedLongName(current,cfg.managedFolderId,expanded,cfg.sourceId))return fallback;
        // The registered path can be missing or occupied by a different folder.
        // Only a verified alias can count as a return to the registered path.
        if(VerifiedLongName(original,cfg.managedFolderId,registered,cfg.sourceId)&&SameSpelling(registered,expanded))
            return WideToUtf8(original);
        auto result=WideToUtf8(expanded);
        if(!result.empty()&&result.size()<=4096&&Utf8ToWide(result)==expanded)return result;
    }catch(...){/* Optional spelling normalization must never block sync. */}
    return fallback;
}
constexpr uint32_t kWorkerRecvTimeoutMs = 500;
// Diagnostic deadline only: long waits with a live peer must not tear down TCP.
auto CommitDeadline(uint64_t size) {
    return std::chrono::steady_clock::now()+std::chrono::seconds((std::min)(uint64_t(7200),uint64_t(180)+size/(1024*1024)));
}
}

ClientEngine::ClientEngine(const Config& cfg, IUiCallbacks* ui)
    : cfg_(cfg), ui_(ui),
      log_(std::make_unique<Logger>()),
      queue_(std::make_unique<SyncQueue>()) {
    if(!cfg_.reportProblem){
        cfg_.reportProblem=[this,reporter=std::make_shared<diagnostic::Reporter>()](
                const std::string& code,const std::string& detail,const std::string& action,
                uint32_t error,uint32_t attempts){
            // No reason to add failed TCP attempts while Server is unreachable.
            // Authentication failures cannot authorize reports.
            if(code=="CONNECT_ERROR"||code=="AUTH_FAILED"||code=="SERVER_PAUSED"||
               code=="HOST_BUSY"||code=="HANDSHAKE_ERROR")return;
            SourceNote n;
            n.sourceId=cfg_.sourceId;
            n.watchRoot=WideToUtf8(cfg_.stableWatchRoot.empty()?cfg_.watchRootUtf16:cfg_.stableWatchRoot);
            n.code=code;n.detail=detail;n.action=action;n.error=error;n.attempts=attempts;
            reporter->Offer(cfg_.serverIp,cfg_.port,cfg_.token,std::move(n));
        };
    }
}

ClientEngine::~ClientEngine() { Stop(); }

bool ClientEngine::Start() {
    if (running_.load()) return true;
    lastDurableStopHealthy_.store(false);

    // Logger — client_conn.log cạnh exe
    wchar_t exe[MAX_PATH] = { 0 };
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir(exe);
    size_t slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) dir.resize(slash);
    if (!cfg_.logDirectory.empty()) dir = cfg_.logDirectory;
    log_->Open(JoinPath(dir, L"client_conn.log"),true);
    if (ui_) log_->SetSink(LoggerSinkToUi, ui_);
    log_->SetContext(compact_log::Context("",WideToUtf8(cfg_.watchRootUtf16)));
    log_->Log(LogLevel::Info, "ClientEngine: starting server="+cfg_.serverIp);
    std::wstring normalizedWatchRoot;
    if (PathSanitizer::NormalizeRoot(cfg_.watchRootUtf16, normalizedWatchRoot) &&
        log_folder::ExcludedDirectory(normalizedWatchRoot)) {
        log_->Log(LogLevel::Error,"WatchRoot is inside excluded Log/Logs folder; choose another source directory");
        log_->Close();
        return false;
    }
    log_->Log(LogLevel::Info,
        "FILTER: Log/Logs, subfolders containing _ME or .collector, and client diagnostic logs are excluded");

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        log_->Log(LogLevel::Error, "WSAStartup failed");
        return false;
    }

    durableQueue_.reset();
    durableLockOv_={};
    // Durable change intents by default, same scope as V8 experimental WAL.
    walHealthy_.store(true);retryCount_=0;nextQueueStatus_={};nextLongWarning_={};nextDeferLog_={};nextReconcile_={};walOfferSeq_=0;walOfferDeferred_=false;
    if(cfg_.durableQueue) {
        std::filesystem::path root(cfg_.queueDirectory);
        if (root.empty()) {
            wchar_t appData[32768]{};
            DWORD size=GetEnvironmentVariableW(L"LOCALAPPDATA",appData,32768);
            if(!size || size>=32768) {
                log_->Log(LogLevel::Error,"V8 durable queue requires LOCALAPPDATA");
                WSACleanup();return false;
            }
            root=std::filesystem::path(appData)/L"FileSync"/L"event_queues";
        }
        uint64_t hash=14695981039346656037ull;
        const std::wstring scope=(cfg_.stableWatchRoot.empty()?cfg_.watchRootUtf16:cfg_.stableWatchRoot)+L"|"+
            Utf8ToWide(cfg_.serverIp)+L"|"+std::to_wstring(cfg_.port); 
        for(wchar_t c:scope) {hash^=uint16_t(c);hash*=1099511628211ull;}
        std::wstring queueRoot,watchRoot;
        if(!PathSanitizer::NormalizeRoot(root.wstring(),queueRoot)||!PathSanitizer::NormalizeRoot(cfg_.watchRootUtf16,watchRoot)){
            log_->Log(LogLevel::Error,"WAL/source path normalization failed");WSACleanup();return false;
        }
        if(queueRoot.size()>=watchRoot.size()&&CompareStringOrdinal(queueRoot.c_str(),static_cast<int>(watchRoot.size()),watchRoot.c_str(),static_cast<int>(watchRoot.size()),TRUE)==CSTR_EQUAL&&
           (queueRoot.size()==watchRoot.size()||queueRoot[watchRoot.size()]==L'\\')){
            log_->Log(LogLevel::Error,"WAL directory is inside WatchRoot; choose a narrower source");WSACleanup();return false;
        }
        auto wal=root/(std::to_wstring(hash)+L".wal");
        std::error_code ec;
        std::filesystem::create_directories(root,ec);
        if(ec){log_->Log(LogLevel::Error,"V8 durable queue: cannot create state folder");
            WSACleanup();return false;}
        const auto lockFile=std::filesystem::path(wal.wstring()+L".lock");
        durableLock_=CreateFileW(lockFile.c_str(),GENERIC_READ|GENERIC_WRITE,
            FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_HIDDEN,nullptr);
        if(durableLock_==INVALID_HANDLE_VALUE ||
           !LockFileEx(durableLock_,LOCKFILE_EXCLUSIVE_LOCK|LOCKFILE_FAIL_IMMEDIATELY,
                       0,1,0,&durableLockOv_)) {
            if(durableLock_!=INVALID_HANDLE_VALUE)CloseHandle(durableLock_);
            durableLock_=INVALID_HANDLE_VALUE;
            log_->Log(LogLevel::Error,"V8 queue is locked by another running client");
            WSACleanup();return false;
        }
        if(!cfg_.stableWatchRoot.empty()&&!cfg_.managedFolderId.empty())
            moveJournal_=wal.wstring()+L".moves";
        durableQueue_=std::make_unique<SegmentedEventLog>(wal);
        if(!durableQueue_->Open()) {
            log_->Log(LogLevel::Error,"V8 durable queue WAL corrupt/unavailable; fail closed. Backup and investigate: "+WideToUtf8(wal.wstring()));
            durableQueue_.reset();
            UnlockFileEx(durableLock_,0,1,0,&durableLockOv_);
            CloseHandle(durableLock_);durableLock_=INVALID_HANDLE_VALUE;
            WSACleanup();return false;
        }
        if(durableQueue_->RecoveredTail())log_->Log(LogLevel::Warn,"WAL recovered incomplete tail; full inventory required");
        log_->Log(LogLevel::Info,"V8632 segmented WAL enabled; full snapshots remain mandatory; pending="+std::to_string(durableQueue_->Size()));
    }

    skipLogFiles_.store(false);
    stop_.store(false);
    running_.store(true);

    // USN preflight only. No implicit checkpoint advancement or snapshot skip.
    char usnFlag[8]{};
    if(GetEnvironmentVariableA("FILESYNC_EXPERIMENTAL_USN_PROBE",usnFlag,sizeof(usnFlag))==1 && usnFlag[0]=='1') {
        UsnState state{};DWORD error=ERROR_SUCCESS;
        if(QueryNtfsUsnState(cfg_.watchRootUtf16,state,error)) {
            log_->Log(LogLevel::Info,"USN probe: journal="+std::to_string(state.journalId)+
                " LowestValid="+std::to_string(state.lowestValid)+
                " Next="+std::to_string(state.next)+" (diagnostic only)");
        } else {
            log_->Log(LogLevel::Warn,"USN unsupported/unavailable, full scan required, Win32="+
                std::to_string(error));
        }
    }

    watchedId_=cfg_.managedFolderId.empty()?source_retry::SessionFolderId(cfg_.watchRootUtf16,&pinnedRoot_):cfg_.managedFolderId;
    // The watcher opens and retries the directory independently of TCP.
    inventoryStarted_.store(false);
    watcher_ = std::make_unique<Watcher>(
        cfg_.watchRootUtf16,
        [this](const FileEventMsg& ev) {
            try{OnWatcherEvent(ev);}catch(...){if(durableQueue_)durableQueue_->RequireReconciliation();queue_->RequireReconciliation();}
        },
        log_.get(),
        [this]() {
            // An inventory that has yet to start already covers this gap.
            if (inventoryStarted_.load()) queue_->RequireReconciliation();
        },watchedId_,[this]{
            // Keep the WAL and all other sources alive. A fresh connection
            // must validate the root and finish a complete inventory.
            CancelConnection(client_health::ReconnectReason::SnapshotError);
        },[this](const std::string& relative){
            if (inventoryStarted_.load() && !directoryChanges_.Mark(relative))
                queue_->RequireReconciliation();
        },cfg_.sourceId,pinnedRoot_);
    bool watcherStarted=false;
    try {watcherStarted=watcher_->Start();}catch(...){watcherStarted=false;}
    if (!watcherStarted) {
        log_->Log(LogLevel::Error, "Watcher start failed");
        running_.store(false);
        watcher_->Stop();durableQueue_.reset();
        if(durableLock_!=INVALID_HANDLE_VALUE) {
            UnlockFileEx(durableLock_,0,1,0,&durableLockOv_);
            CloseHandle(durableLock_);durableLock_=INVALID_HANDLE_VALUE;
        }
        WSACleanup();
        return false;
    }

    try {worker_ = std::thread(&ClientEngine::WorkerThreadProc, this);}
    catch(...){log_->Log(LogLevel::Error,"Cannot start worker");Stop();return false;}
    return true;
}

void ClientEngine::Stop(const char* reason) {
    if (!running_.load()) return;
    log_->Log(LogLevel::Info,std::string("CLIENT_STOP requested reason=")+reason);
    stop_.store(true);
    CancelConnection();
    if (watcher_) watcher_->Stop();
    if (worker_.joinable()) worker_.join();
    pinnedRoot_.reset();
    CloseSocket();
    WSACleanup();
    // A healthy durable Stop is required only for the new EXE-copy receipt.
    // Normal sync/Stop behavior is unchanged. RAM-only/test queues cannot
    // attest that pending events survived process exit.
    bool durableStopHealthy=false;
    if(durableQueue_){durableQueue_->Stop();const auto st=durableQueue_->GetStats();
        durableStopHealthy=walHealthy_.load()&&st.healthy;
        log_->Log(LogLevel::Info,"WAL_STOP pending="+std::to_string(st.pending)+" bytes="+std::to_string(st.bytes)+" flushes="+std::to_string(st.flushes)+" reclaimed="+std::to_string(st.reclaimed)+" rejected="+std::to_string(st.rejected)+" healthy="+(st.healthy?"yes":"no"));}
    durableQueue_.reset();
    if(durableLock_!=INVALID_HANDLE_VALUE) {
        UnlockFileEx(durableLock_,0,1,0,&durableLockOv_);
        CloseHandle(durableLock_);durableLock_=INVALID_HANDLE_VALUE;
    }
    lastDurableStopHealthy_.store(durableStopHealthy);
    SetState(ConnStateUi::Idle);
    if(perf::Enabled()) {
        const auto tx=ReadAdaptiveBandwidthStats();
        log_->Log(LogLevel::Info,"PERF client_adaptive_tx bytes="+std::to_string(tx.bytes)+
            " frames="+std::to_string(tx.frames)+" wait_us="+std::to_string(tx.waitUs));
    }
    log_->Log(LogLevel::Info, "ClientEngine: stopped");
    running_.store(false);
    log_->Close();
}

void ClientEngine::TrackSourceIdentity(const std::string& path, const std::string& identity) {
    std::lock_guard<std::mutex> guard(sourceIdentitiesMu_);
    sourceIdentities_[path] = identity;
    // Deleted directories arrive without attributes. Only recover for ancestors
    // of eligible files, never for arbitrary disappearing temporary files.
    auto pos=path.find_last_of("\\/");
    while(pos!=std::string::npos&&pos){
        if(!sourceParents_.insert(path.substr(0,pos)).second)break;
        pos=path.find_last_of("\\/",pos-1);
    }
}

void ClientEngine::OnWatcherEvent(const FileEventMsg& incoming) {
    if(!watchedId_.empty() &&
       source_retry::ProbeDirectory(cfg_.watchRootUtf16,watchedId_,cfg_.sourceId,pinnedRoot_.get())!=ERROR_SUCCESS){
        CancelConnection(client_health::ReconnectReason::SnapshotError);
        // Never queue a deletion from a directory that replaced this source.
        // Reconcile the original root in full as soon as it is available.
        if(durableQueue_)durableQueue_->RequireReconciliation();
        queue_->RequireReconciliation();
        return;
    }
    FileEventMsg ev=incoming;
    if(!log_folder::NormalizeEvent(ev, skipLogFiles_.load())) return;
    if (ev.action == FileAction::Deleted) {
        std::lock_guard<std::mutex> guard(sourceIdentitiesMu_);
        const auto id = sourceIdentities_.find(ev.relPath);
        if (id == sourceIdentities_.end()) {
            if(sourceParents_.erase(ev.relPath)&&inventoryStarted_.load())queue_->RequireReconciliation();
            return;
        }
        ev.instanceId = id->second;
        sourceIdentities_.erase(id);
    }
    if(durableQueue_) {
        if(!durableQueue_->Push(ev)) {
            if(walHealthy_.exchange(false))log_->Log(LogLevel::Error,"WAL degraded/full: retaining live event in RAM; full snapshot on restart; inspect disk/WAL");
            queue_->Push(ev);
        }
    } else queue_->Push(ev);
}

void ClientEngine::NoteConnectionFailure(client_health::ReconnectReason reason){
    if(stop_.load()||reason==client_health::ReconnectReason::None)return;
    auto expected=client_health::ReconnectReason::None;
    connectionFailure_.compare_exchange_strong(expected,reason);
}
client_health::Report ClientEngine::HealthReport(uint64_t attempts,client_health::ReconnectReason reason)const{
    using namespace client_health;
    Report r;r.reconnectAttempts=attempts;r.reason=reason;
    // Pointer lifetime is bounded by WorkerThreadProc/HeartbeatJoin; Stop joins
    // before destroying the WAL actor. GetStats is a cached read, never disk I/O.
    if(durableQueue_){
        const auto st=durableQueue_->GetStats();r.flags=kWalEnabled;
        if(st.healthy)r.flags|=kWalHealthy;
        if(st.pressure)r.flags|=kWalPressure;
        if(durableQueue_->NeedsReconciliation())r.flags|=kReconcile;
        r.walBytes=st.bytes;r.walLimit=SegmentedEventLog::kMaxLogBytes;
        r.pending=st.pending;r.pendingLimit=SegmentedEventLog::kMaxPending;
        if(st.diskKnown){r.flags|=kDiskKnown;r.diskFree=st.diskFree;r.diskReserve=st.diskReserve;}
    }
    return r;
}
void ClientEngine::CancelConnection(client_health::ReconnectReason reason){
    NoteConnectionFailure(reason);
    connectionStop_.store(true);
    std::lock_guard<std::mutex> g(socketMu_);
    if(sock_!=INVALID_SOCKET)::shutdown(sock_,SD_BOTH);
}
void ClientEngine::CloseSocket(){
    std::lock_guard<std::mutex> g(socketMu_);
    if(sock_!=INVALID_SOCKET){::closesocket(sock_);sock_=INVALID_SOCKET;}
}
bool ClientEngine::IsWatcherMonitoring() const {
    return watcher_ && watcher_->IsMonitoring();
}

void ClientEngine::PublishQueueStatus(){
    const auto now=std::chrono::steady_clock::now();
    if(now<nextQueueStatus_)return;
    nextQueueStatus_=now+std::chrono::seconds(1);
    QueueStatus q;q.ram=queue_->Size();q.deferred=sourceRetries_.size();q.retries=retryCount_;q.walHealthy=walHealthy_.load();
    if(durableQueue_){const auto st=durableQueue_->GetStats();q.wal=st.pending;q.ram+=st.hot+st.mailbox;q.deferred+=st.deferred;
        q.oldestSeconds=st.oldestSeconds;q.retries+=st.retries;q.walBytes=st.bytes;q.walFlushes=st.flushes;q.walReclaimed=st.reclaimed;q.walRejected=st.rejected;q.walPressure=st.pressure;
        q.walHealthy=st.healthy&&!st.pressure&&!durableQueue_->NeedsReconciliation();
        if(!st.healthy&&walHealthy_.exchange(false))log_->Log(LogLevel::Error,"WAL actor failed; existing records retained; inspect/restart Client; connection preserved");
        if(st.pressure&&walHealthy_.exchange(false))log_->Log(LogLevel::Warn,"WAL disk/capacity pressure; retained durable work, reconcile after drain");
    }
    for(const auto& kv:sourceRetries_)if(now>kv.second.firstQueued)
        q.oldestSeconds=(std::max)(q.oldestSeconds,static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(now-kv.second.firstQueued).count()));
    {std::lock_guard<std::mutex> g(queueStatusMu_);queueStatus_=q;}
    if((q.oldestSeconds>=1800||q.walPressure||!q.walHealthy)&&now>=nextLongWarning_){
        nextLongWarning_=now+std::chrono::minutes(5);
        log_->Log(LogLevel::Warn,"LONG_WAIT deferred="+std::to_string(q.deferred)+" oldest_s="+std::to_string(q.oldestSeconds)+" retries="+std::to_string(q.retries)+" pending="+std::to_string(q.wal)+" wal_bytes="+std::to_string(q.walBytes)+" flushes="+std::to_string(q.walFlushes)+" reclaimed="+std::to_string(q.walReclaimed)+" rejected="+std::to_string(q.walRejected));
    }
}
void ClientEngine::NoteDirectoryFailure(const std::wstring& path,DWORD error){
    const bool root=path==cfg_.watchRootUtf16;
    const char* code="SNAPSHOT_ERROR";
    if(error==ERROR_ACCESS_DENIED)code="ACCESS_DENIED";
    else if(root && (error==ERROR_FILE_NOT_FOUND || error==ERROR_PATH_NOT_FOUND))code="ROOT_MISSING";
    else if(root && (error==ERROR_DIRECTORY || error==ERROR_REPARSE_POINT_ENCOUNTERED))code="ROOT_INVALID";
    else if(root && error==ERROR_FILE_INVALID && !watchedId_.empty())code="ROOT_REPLACED";
    directoryProblem_={code,WideToUtf8(path),error};
}
bool ClientEngine::CheckSourceRoot(bool confirmBinding){
    DWORD e=source_retry::ProbeDirectory(cfg_.watchRootUtf16,watchedId_,cfg_.sourceId,pinnedRoot_.get());
    if(e==ERROR_SUCCESS&&confirmBinding&&!cfg_.managedFolderId.empty()&&!cfg_.sourceId.empty()){
        e=source_retry::CheckMarker(cfg_.watchRootUtf16,cfg_.sourceId);
        if(e!=ERROR_SUCCESS){
            directoryProblem_={"ROOT_REPLACED","Missing or mismatched .FileSyncIdentity",e};
            return false;
        }
    }
    if(e==ERROR_SUCCESS)return true;
    NoteDirectoryFailure(cfg_.watchRootUtf16,e);
    return false;
}
bool ClientEngine::GuardTransferRoot(){
    if(stop_.load()||connectionStop_.load())return false;
    if(watchedId_.empty()||CheckSourceRoot())return true;
    CancelConnection(client_health::ReconnectReason::SnapshotError);
    return false;
}
void ClientEngine::WorkerThreadProc() {
    disk::Relay relay(cfg_.watchRootUtf16);
    disk::Scope io(&relay,&disk::Relay::ReadBudget);
    using client_health::ReconnectReason;
    uint32_t backoffMs = 1000;
    uint64_t reconnectAttempts=0;bool attempted=false;
    bool recorded=false;
    auto lastReason=ReconnectReason::None;
    std::string err;
    source_retry::Policy policy;
    const auto failure=[&](const source_retry::Issue& issue){
        if(stop_.load())return;
        const auto decision=policy.Fail(issue);
        if(!decision.report)return;
        log_->Log(LogLevel::Warn,"SOURCE "+issue.code+" action="+decision.action+
            " attempts="+std::to_string(decision.attempts)+" Win32="+std::to_string(issue.winError)+
            " detail="+compact_log::Quote(issue.detail));
        if(cfg_.reportProblem){
            try{cfg_.reportProblem(issue.code,issue.detail,decision.action,issue.winError,decision.attempts);}
            catch(...){log_->Log(LogLevel::Warn,"Source diagnostic unavailable");}
        }
    };
    // All reconnect paths (connect/handshake/snapshot/transfer) share one
    // bounded backoff; never spin against a permission-denied directory.
    const auto pauseAfterFailure = [&]() {
        const uint32_t jitterMs=static_cast<uint32_t>(
            (GetTickCount64()+uint64_t(GetCurrentThreadId())*7919ull)%1200ull);
        // Only the failed source's connection worker sleeps. The watcher and
        // WAL stay active. Operator Stop still interrupts the wait promptly.
        const uint32_t pauseMs=policy.Paused()?source_retry::Policy::RecheckMs:backoffMs+jitterMs;
        for(uint32_t elapsed=0;elapsed<pauseMs && !stop_.load();elapsed+=100)
            std::this_thread::sleep_for(std::chrono::milliseconds(
                (std::min)(100u,pauseMs-elapsed)));
        backoffMs=(std::min)(backoffMs*2u,30000u);
    };

    while (!stop_.load()) {
        if (state_.load() == ConnStateUi::AuthFail) {
            PublishQueueStatus();
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }

        connectionStop_.store(false);
        if(stop_.load())break;
        try {
        PublishQueueStatus();
        const auto previous=std::move(directoryProblem_);
        directoryProblem_={};
        if(!CheckSourceRoot(true)){
            failure(directoryProblem_);
            SetState(ConnStateUi::ReconnectWait);
            pauseAfterFailure();
            continue;
        }
        if(!recorded&&!moveJournal_.empty()){
            recorded=moves::Outbox{}.Record(moveJournal_,ReportLocation(cfg_,WideToUtf8(cfg_.watchRootUtf16)));
            if(!recorded)log_->Log(LogLevel::Warn,"Cannot persist folder history. Sync continues.");
        }
        if(cfg_.publishReady && cfg_.publishReady())cfg_.publishReady={};
        // A persistently denied subfolder is rechecked locally before any
        // new TCP handshake. A removed subfolder requires a fresh inventory.
        if(policy.Paused() && previous.code=="ACCESS_DENIED"){
            const auto path=Utf8ToWide(previous.detail);
            if(path!=cfg_.watchRootUtf16 &&
               source_retry::ProbeDirectory(path,{})==ERROR_ACCESS_DENIED){
                directoryProblem_=previous;
                failure(directoryProblem_);
                pauseAfterFailure();
                continue;
            }
        }
        if(attempted){
            if(reconnectAttempts!=UINT64_MAX)++reconnectAttempts;
            lastReason=connectionFailure_.load();
            if(lastReason==ReconnectReason::None)lastReason=ReconnectReason::TransferOrProtocol;
        }
        attempted=true;connectionFailure_.store(ReconnectReason::None);
        SetState(ConnStateUi::Connecting);
        if (!DoConnect(err)) {
            NoteConnectionFailure(err=="connect timeout"?ReconnectReason::ConnectTimeout:ReconnectReason::ConnectError);
            failure({"CONNECT_ERROR",err=="connect timeout"?"Connection timeout":"TCP connection failed"});
            log_->Log(LogLevel::Warn, "Connect failed server="+cfg_.serverIp+": "+err);
            SetState(ConnStateUi::ReconnectWait);
            pauseAfterFailure();
            continue;
        }

        SessionActivity activity;
        FrameCodec fc(sock_,&activity);
        if (!DoHandshake(fc, err)) {
            NoteConnectionFailure(err.find("HostKey already has an active session")!=std::string::npos?ReconnectReason::HostKeyBusy:ReconnectReason::HandshakeRejected);
            log_->Log(LogLevel::Warn, "Handshake failed server="+cfg_.serverIp+": "+err);
            CloseSocket();
            failure(source_retry::Handshake(err));
            if(err == "auth failed") {
                SetState(ConnStateUi::AuthFail); // Explicit server Auth error only.
            } else {
                SetState(ConnStateUi::ReconnectWait);
                pauseAfterFailure();
            }
            continue;
        }

        // Dedicated heartbeat sender: remains active during SendSnapshot and
        // long file transfers. FILE_CHUNK bandwidth waiting never owns send lock.
        std::atomic<bool> heartbeatDone{false};
        std::atomic<bool> heartbeatFailed{false};
        std::thread heartbeatThread([&]() {
            try {
            FrameCodec control(sock_,&activity);
            client_health::Schedule reportSchedule;
            bool first=true;
            while (!heartbeatDone.load() && !stop_.load() && !connectionStop_.load()) {
                if(!first)for (uint32_t i=0;i<kHeartbeatIntervalMs/100&&!heartbeatDone.load()&&!stop_.load()&&!connectionStop_.load();++i)
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                first=false;
                if (heartbeatDone.load() || stop_.load() || connectionStop_.load()) break;
                const auto report=HealthReport(reconnectAttempts,lastReason);
                const auto tick=client_health::NowMs();
                client_health::Wire wire{};
                const bool publish=reportSchedule.Due(report,tick)&&client_health::Encode(report,wire);
                // Health is due even during sustained transfers. Piggyback on
                // the same control frame; no extra round-trip or disk read.
                if (!publish && control.RecentlyActive(15000)) continue;
                std::string hbErr;
                if (!control.SendFrame(MsgType::HEARTBEAT,publish?wire.data():nullptr,
                    publish?static_cast<uint32_t>(wire.size()):0u,5000,connectionStop_,hbErr)) {
                    log_->Log(LogLevel::Warn, "Heartbeat send failed: " + hbErr);
                    heartbeatFailed.store(true);
                    CancelConnection(ReconnectReason::HeartbeatSend);
                    break;
                }
                if(publish)reportSchedule.Sent(report,client_health::NowMs());
            }
            }catch(...){heartbeatFailed.store(true);CancelConnection(ReconnectReason::WorkerException);}
        });
        HeartbeatJoin heartbeatJoin(heartbeatThread,heartbeatDone,[this]{CancelConnection(client_health::ReconnectReason::None);});
        awaitingCommit_.clear();
        verifyAckCount_=0;commitThrough_=0;
        lastSourceStatus_ = -1;
        awaitingUnchanged_ = false;
        v5_ = V5Context{};
        awaitingSize_ = 0;
        std::memset(awaitingSha_, 0, sizeof(awaitingSha_));
        SetState(ConnStateUi::Syncing);
        if(durableQueue_) durableQueue_->ResetInflight();
        walOfferSeq_=0;walOfferDeferred_=false;
        // A new full inventory rebuilds locked-file retry candidates.
        nextRetrySweep_ = {};
        // The fresh full inventory reconciles any watcher events lost earlier.
        // Do not clear events here: changes DURING traversal still need delivery.
        {
            std::lock_guard<std::mutex> guard(sourceIdentitiesMu_);
            sourceParents_.clear();
        }
        directoryChanges_.Reset();
        lastRootTimes_ = {};
        nextRootSample_ = {};
        incompleteInventory_ = false;
        inventoryStarted_.store(true);
        if (queue_->ConsumeOverflow())
            log_->Log(LogLevel::Info, "Watcher requested reconciliation by full snapshot");
        if(durableQueue_)durableQueue_->BeginInventory();
        const bool snapshotOk=SendSnapshot(fc)&&GuardTransferRoot();
        auto reconcileDeadline=std::chrono::steady_clock::time_point::max();
        const auto retryIncomplete=std::chrono::steady_clock::now()+std::chrono::minutes(5);
        if (!snapshotOk) {
            log_->Log(LogLevel::Warn, "Snapshot send failed; reconnect after backoff");
            CancelConnection(ReconnectReason::SnapshotError);
        } else {
            policy.Reset();
            SetState(ConnStateUi::ConnectedIdle);
            if(durableQueue_)durableQueue_->EnableDelivery();
        }

        const auto connectedAt=std::chrono::steady_clock::now();
        auto nextRootCheck=connectedAt+std::chrono::seconds(5);
        activity.ReadyToRead();

        while (snapshotOk && !stop_.load() && !connectionStop_.load()) {
            auto now = std::chrono::steady_clock::now();
            if (heartbeatFailed.load()) break;
            if(now>=nextRootCheck){
                if(!CheckSourceRoot(true)){CancelConnection(ReconnectReason::SnapshotError);break;}
                nextRootCheck=now+std::chrono::seconds(5);
            }
            if(!awaitingCommit_.empty() && now>=commitDeadline_){
                log_->Log(LogLevel::Warn,"LONG_COMMIT_WAIT: awaiting verified ACK; keep live session file="+compact_log::Quote(awaitingCommit_));
                commitDeadline_=now+std::chrono::minutes(5);
            }
            PublishQueueStatus();
            if (!PublishSourceStatus(fc)) break;
            if(incompleteInventory_ && now>=retryIncomplete && awaitingCommit_.empty()){
                log_->Log(LogLevel::Warn,"Recheck paths that exceeded supported limits");
                CancelConnection(ReconnectReason::Reconcile);break;
            }
            if(now-connectedAt>=std::chrono::minutes(2))backoffMs=1000;
            if(durableQueue_){
                if(queue_->ConsumeOverflow())durableQueue_->RequireReconciliation();
                // A full inventory is a protocol boundary, not a periodic heartbeat.
                // Only reconcile lost notifications when backlog has drained and
                // no local commit is outstanding, with a minimum retry interval.
                if(!durableQueue_->NeedsReconciliation()) reconcileDeadline=decltype(reconcileDeadline)::max();
                else if(reconcileDeadline==decltype(reconcileDeadline)::max())
                    reconcileDeadline=now+std::chrono::minutes(5);
                // A permanently deferred path must not suppress recovery of
                // unrelated missed notifications. BeginInventory retains WAL data.
                if(awaitingCommit_.empty()&&queue_->Size()==0&&now>=nextReconcile_&&
                   (durableQueue_->ConsumeReconcileReady() || now>=reconcileDeadline)){
                    nextReconcile_=now+std::chrono::minutes(5);
                    log_->Log(LogLevel::Warn,"RECONCILE: capacity recovered; controlled full inventory");CancelConnection(ReconnectReason::Reconcile);break;
                }
                // A poisoned disk queue cannot drain until restart. Retain
                // existing records, use RAM fallback and reconcile at most every
                // five minutes if events overflow, never a hot reconnect loop.
                if(!durableQueue_->Healthy()&&durableQueue_->NeedsReconciliation()&&awaitingCommit_.empty()&&now>=nextReconcile_){
                    nextReconcile_=now+std::chrono::minutes(5);
                    log_->Log(LogLevel::Warn,"RECONCILE: WAL unavailable; controlled inventory; inspect disk");CancelConnection(ReconnectReason::Reconcile);break;
                }
            }else if(queue_->Overflowed()){
                log_->Log(LogLevel::Warn,"Event queue overflow; full inventory required");CancelConnection(ReconnectReason::Reconcile);break;
            }

            // Send at most 32 watcher events before returning to receive ACKs.
            // A million-entry disk backlog must not monopolize the TCP send path.
            if(awaitingCommit_.empty() && durableQueue_) {
                const auto pending=durableQueue_->UnsentBatch(32);
                for(const auto& item:pending) {
                    if(stop_.load()||connectionStop_.load())break;
                    bool sent=false;std::string wireIdentity;
                    walOfferSeq_=item.seq;walOfferDeferred_=false;
                    const bool ok=SendFileEvent(fc,item.event,&sent,&wireIdentity);
                    walOfferSeq_=0;
                    if(!ok){durableQueue_->RequireReconciliation();CancelConnection();break;}
                    if(sent)durableQueue_->MarkSent(item.seq,wireIdentity);
                    else if(!walOfferDeferred_&&!durableQueue_->AckMissing(item.seq)){
                        if(walHealthy_.exchange(false))log_->Log(LogLevel::Error,"WAL cleanup failed; retaining record for replay");
                    }
                }
            }
            if(awaitingCommit_.empty()) {
                std::vector<FileEventMsg> pending;
                if(queue_->PopBatch(32,pending)) {
                    for(const auto& ev:pending){
                        if(connectionStop_.load()||stop_.load()){if(durableQueue_)durableQueue_->RequireReconciliation();break;}
                        auto retry=sourceRetries_.find(log_folder::Target(ev));
                        if(retry!=sourceRetries_.end()&&retry->second.eligibleAt>std::chrono::steady_clock::now()){retry->second.event=ev;continue;}
                        if(!SendFileEvent(fc,ev))break;
                    }
                }
            }

            // A missing/locked file must not block normal queue traffic.
            // At most a small bounded number of deferred source probes per sweep.
            if(awaitingCommit_.empty())ProcessSourceRetries(fc);
            if(connectionStop_.load())break;

            // Recv
            MsgType type;
            std::vector<uint8_t> payload;
            if (fc.RecvFrame(type, payload, kWorkerRecvTimeoutMs, connectionStop_, err)) {
                HandleFrame(fc, type, payload);
                activity.ReadyToRead();
            } else {
                if (err == "recv timeout") {
                    if (activity.ReceiveIdleExpired(SessionActivity::NowMs(),kHeartbeatTimeoutMs)) {
                        log_->Log(LogLevel::Warn, "Heartbeat timeout: no RX while ready to read; rx_age_ms="+std::to_string(activity.RxAge())+" tx_age_ms="+std::to_string(activity.TxAge()));
                        NoteConnectionFailure(ReconnectReason::HeartbeatTimeout);
                        break;
                    }
                    continue;
                }
                if (err == "stopped") break;
                NoteConnectionFailure(err=="peer closed"?ReconnectReason::PeerClosed:ReconnectReason::ReceiveError);
                log_->Log(LogLevel::Warn, "Recv failed: " + err + (awaitingCommit_.empty()?std::string{}:" file="+compact_log::Quote(awaitingCommit_)));
                break;
            }
        }

        heartbeatJoin.Finish();
        CloseSocket();
        if(durableQueue_)durableQueue_->ResetInflight();
        if(!stop_.load())log_->Log(LogLevel::Info,"RECONNECT: previous session closed; durable intents retained");
        if (!stop_.load() && state_.load() != ConnStateUi::AuthFail) {
            if(!directoryProblem_.code.empty())failure(directoryProblem_);
            else if(!snapshotOk)failure({"SNAPSHOT_ERROR","Inventory transmission interrupted"});
            else if(connectionFailure_.load()!=ReconnectReason::Reconcile)
                failure({"TRANSFER_ERROR",client_health::ReasonLabel(connectionFailure_.load())});
            SetState(ConnStateUi::ReconnectWait);
            pauseAfterFailure();
        }
        } catch(const std::exception& e){
            policy.Reset();
            CancelConnection(ReconnectReason::WorkerException);CloseSocket();
            if(durableQueue_)durableQueue_->ResetInflight();
            log_->Log(LogLevel::Error,std::string("Worker exception; reconnect: ")+e.what());
            if(!stop_.load()){SetState(ConnStateUi::ReconnectWait);pauseAfterFailure();}
        } catch(...){
            policy.Reset();
            CancelConnection(ReconnectReason::WorkerException);CloseSocket();
            if(durableQueue_)durableQueue_->ResetInflight();
            log_->Log(LogLevel::Error,"Worker exception; reconnect");
            if(!stop_.load()){SetState(ConnStateUi::ReconnectWait);pauseAfterFailure();}
        }
    }
    SetState(ConnStateUi::Stopping);
}

bool ClientEngine::DoConnect(std::string& err) {
    log_->SetContext(compact_log::Context("",WideToUtf8(cfg_.watchRootUtf16)));
    {std::lock_guard<std::mutex> g(socketMu_);sock_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);}
    if (sock_ == INVALID_SOCKET) { err = "socket()"; return false; }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port   = htons(cfg_.port);
    if (inet_pton(AF_INET, cfg_.serverIp.c_str(), &addr.sin_addr) != 1) {
        err = "bad IP";
        CloseSocket();
        return false;
    }

    if(!SetSocketNonBlocking(sock_, true)){CloseSocket();err="nonblocking setup failed";return false;}
    int r = ::connect(sock_, (sockaddr*)&addr, sizeof(addr));
    if (r == SOCKET_ERROR) {
        int e = WSAGetLastError();
        if (e != WSAEWOULDBLOCK) {
            err = "connect: " + ErrStr(e);
            CloseSocket();
            return false;
        }
        bool connected = false;
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < deadline && !stop_.load()) {
            fd_set wset; FD_ZERO(&wset); FD_SET(sock_, &wset);
            timeval tv{ 0, 200000 };
            int sr = ::select(0, nullptr, &wset, nullptr, &tv);
            if(sr==SOCKET_ERROR){err="connect select: "+ErrStr(WSAGetLastError());CloseSocket();return false;}
            if (sr > 0) {
                int so = 0, slen = sizeof(so);
                ::getsockopt(sock_, SOL_SOCKET, SO_ERROR, (char*)&so, &slen);
                if (so != 0) {
                    err = "connect: " + ErrStr((DWORD)so);
                    CloseSocket();
                    return false;
                }
                connected = true;
                break;
            }
        }
        if (!connected) {
            err = "connect timeout";
            CloseSocket();
            return false;
        }
    }
    // Remain nonblocking: select-based timeout must not enter a blocking send/recv.
    if(connectionStop_.load()){CloseSocket();err="stopped";return false;}
    sockaddr_in local{};
    int localLen=sizeof(local);
    char localIp[INET_ADDRSTRLEN]{};
    if(::getsockname(sock_,reinterpret_cast<sockaddr*>(&local),&localLen)==0 &&
       ::inet_ntop(AF_INET,&local.sin_addr,localIp,sizeof(localIp))) {
        log_->SetContext(compact_log::Context(localIp,WideToUtf8(cfg_.watchRootUtf16)));
    }
    return true;
}

bool ClientEngine::DoHandshake(FrameCodec& fc, std::string& err) {
    HelloMsg hello;
    hello.hostname  = cfg_.hostname.empty() ? GetLocalHostname() : cfg_.hostname;
    const auto actual=WideToUtf8(cfg_.watchRootUtf16);
    const bool reportLocation=!cfg_.stableWatchRoot.empty() && !cfg_.managedFolderId.empty() &&
        !actual.empty() && actual.size()<=4096;
    const std::string offer=std::string(reportLocation?kLocationOffer:kTimeOffer)+"|VP2|";
    hello.hostname=offer+hello.hostname.substr(0,kMaxHostnameLen-offer.size());
    hello.ip        = kNamedExclusionsCapability;
    hello.watchRoot = WideToUtf8(cfg_.stableWatchRoot.empty()?cfg_.watchRootUtf16:cfg_.stableWatchRoot);
    hello.token     = cfg_.token;
    // Legacy advisory field only. V8.6.30 Server identifies full WatchRoot.
    wchar_t modulePath[MAX_PATH] = {};
    DWORD chars = GetModuleFileNameW(nullptr, modulePath, MAX_PATH);
    if (chars > 0 && chars < MAX_PATH) {
        std::wstring path(modulePath, chars);
        const auto sep = path.find_last_of(L"\\/");
        if (sep != std::wstring::npos) {
            path.resize(sep);
            const auto parentSep = path.find_last_of(L"\\/");
            const std::wstring folder = (parentSep == std::wstring::npos)
                ? path : path.substr(parentSep + 1);
            hello.exeFolder = WideToUtf8(folder);
        }
    }

    if(cfg_.centralManaged) hello.exeFolder=kManagedSourceMarker;
    else if(hello.exeFolder.size()>kMaxHostnameLen)hello.exeFolder="source";
    std::vector<uint8_t> payload;
    if (!Marshal(hello, payload)) { err = "marshal HELLO"; return false; }
    if (!fc.SendFrame(MsgType::HELLO, payload.data(), (uint32_t)payload.size(),
                      5000, connectionStop_, err)) return false;

    MsgType type; std::vector<uint8_t> resp;
    if (!fc.RecvFrame(type, resp, 10000, connectionStop_, err)) return false;

    if (type == MsgType::ERROR_MSG) {
        ErrorMsg em;
        if (Unmarshal(resp.data(), (uint32_t)resp.size(), em)) {
            err = em.code == ErrorCode::Auth ? "auth failed" :
                  "server rejected handshake: " + em.message;
        } else {
            err = "malformed server error";
        }
        return false;
    }
    if (type != MsgType::HELLO_ACK) { err = "expected HELLO_ACK"; return false; }
    HelloAckMsg ack;
    if (!Unmarshal(resp.data(), (uint32_t)resp.size(), ack) || ack.ok != 1) {
        err = "bad HELLO_ACK";
        return false;
    }
    if(ack.sourceLocation){
        if(!reportLocation||!CheckSourceRoot(true)){err="Watch folder identity unavailable";return false;}
        const auto display=ReportLocation(cfg_,actual);
        moves::Outbox outbox;
        if(ack.moveHistory&&!moveJournal_.empty()&&outbox.Load(moveJournal_)){
            while(!outbox.queue.empty()){
                auto end=outbox.queue.find('\n');
                if(!fc.SendFrame(MsgType::SOURCE_LOCATION,reinterpret_cast<const uint8_t*>(outbox.queue.data()),
                        static_cast<uint32_t>(end),5000,connectionStop_,err)||
                   !fc.RecvFrame(type,resp,10000,connectionStop_,err,8)||type!=MsgType::SOURCE_LOCATION||resp.size()!=1)return false;
                if(resp.front()!=1){log_->Log(LogLevel::Warn,"Folder history pending on Server");break;}
                outbox.queue.erase(0,end+1);
                if(!outbox.Save(moveJournal_)){log_->Log(LogLevel::Warn,"Cannot save folder history ACK");break;}
            }
        }
        if(!GuardTransferRoot()){err="Watch folder changed during handshake";return false;}
        if(!fc.SendFrame(MsgType::SOURCE_LOCATION,reinterpret_cast<const uint8_t*>(display.data()),
            static_cast<uint32_t>(display.size()),5000,connectionStop_,err))return false;
    }
    sourceTimes_=ack.sourceTimes;
    if(!sourceTimes_)log_->Log(LogLevel::Warn,"Legacy Server: source timestamps are not preserved");
    if (!serverFilter_.SetFolderSpec(ack.folderSpec) ||
        !serverFilter_.SetExclusionSpecs(ack.excludedFolders, ack.excludedFiles)) {
        err = "invalid server folder filter";
        return false;
    }
    serverFilter_.Parse(ack.extensionSpec);
    serverFilter_.SetSkipLog(ack.skipLogFiles!=0);
    const bool skipLog = ack.skipLogFiles != 0;
    if (skipLogFiles_.exchange(skipLog) != skipLog)
        log_->Log(LogLevel::Info, skipLog ? "FILTER: Skip .log ON" : "FILTER: Skip .log OFF");
    return true;
}

bool ClientEngine::IsSourceStable(int64_t modifiedNs) const {
    return safe_defer::HasStableAge(modifiedNs, safe_defer::SystemNowNs());
}

void ClientEngine::QueueSourceRetry(const FileEventMsg& incoming, const std::string& reason) {
    FileEventMsg event=incoming;
    if(!log_folder::NormalizeEvent(event, skipLogFiles_.load())) return;
    if (event.relPath.empty()) return;
    const std::string& path = event.action==FileAction::Renamed && !event.newRelPath.empty()
        ? event.newRelPath : event.relPath;
    if(durableQueue_){
        const bool stored=walOfferSeq_?durableQueue_->Defer(walOfferSeq_):durableQueue_->EnsureDeferred(event);
        if(walOfferSeq_)walOfferDeferred_=true; // never ACK a failed deferral as missing
        if(stored){
            // Rate-limit per-file diagnostics; the actor persists all attempts.
            const auto now=std::chrono::steady_clock::now();
            if(now>=nextDeferLog_){nextDeferLog_=now+std::chrono::seconds(10);
                log_->Log(LogLevel::Info,"WAITING_STABLE "+compact_log::Quote(path)+" ("+reason+") durable retry queued");}
            return;
        }
        durableQueue_->RequireReconciliation();
        if(walHealthy_.exchange(false))log_->Log(LogLevel::Warn,"WAL defer unavailable; RAM fallback/reconciliation required");
    }
    auto it = sourceRetries_.find(path);
    if (it == sourceRetries_.end()) {
        if (sourceRetries_.size() >= 10000) {
            // Never silently forget a file: the next full reconciliation is mandatory.
            queue_->RequireReconciliation();
            log_->Log(LogLevel::Error, "deferred source capacity exceeded; reconcile required");
            return;
        }
        it = sourceRetries_.emplace(path, SourceRetry{}).first;
        it->second.firstQueued=std::chrono::steady_clock::now();
    }
    it->second.event = event;
    if(it->second.eligibleAt>std::chrono::steady_clock::now())return;
    if (it->second.attempts < safe_defer::kMaxAttempts) ++it->second.attempts;
    ++retryCount_;
    const auto delay = safe_defer::RetrySeconds(it->second.attempts);
    it->second.eligibleAt = std::chrono::steady_clock::now()+std::chrono::seconds(delay);
    if (it->second.attempts == 1 || it->second.attempts == 6)
        log_->Log(LogLevel::Info,"WAITING_STABLE " + path + " (" + reason +
            ") retry_in=" + std::to_string(delay) + "s");
}

void ClientEngine::ProcessSourceRetries(FrameCodec& fc) {
    const auto now = std::chrono::steady_clock::now();
    if (now < nextRetrySweep_) return;
    nextRetrySweep_ = now + std::chrono::milliseconds(500);
    std::vector<std::string> ready;
    ready.reserve(16);
    for (const auto& item : sourceRetries_) {
        if (item.second.eligibleAt <= now) {
            ready.push_back(item.first);
        }
    }
    const auto earlier=[&](const std::string& a,const std::string& b){
        const auto& x=sourceRetries_.at(a);const auto& y=sourceRetries_.at(b);
        if(x.eligibleAt!=y.eligibleAt)return x.eligibleAt<y.eligibleAt;
        if(x.firstQueued!=y.firstQueued)return x.firstQueued<y.firstQueued;
        return a<b;
    };
    const auto n=(std::min)(size_t(16),ready.size());
    std::partial_sort(ready.begin(),ready.begin()+n,ready.end(),earlier);ready.resize(n);
    for (const auto& path : ready) {
        const auto it = sourceRetries_.find(path);
        if (it == sourceRetries_.end()) continue;
        const FileEventMsg event = it->second.event;
        bool sent = false;
        if (!SendFileEvent(fc, event, &sent)) {
            CancelConnection();
            return;
        }

    }
}

bool ClientEngine::SendSnapshot(FrameCodec& fc) {
    // V6.3: bounded-memory snapshot: send each 500-entry batch immediately.
    constexpr size_t kSnapshotBatch = 500;
    const bool trace = perf::Enabled();
    const auto started = perf::Clock::now();
    uint64_t dirs=0, files=0, skipped=0, sent=0, frames=0;
    uint64_t identityUs=0, sendUs=0;
    const auto report = [&](bool success) {
        if (!trace) return;
        log_->Log(success ? LogLevel::Info : LogLevel::Warn,
            "PERF client_snapshot result=" + std::string(success ? "ok" : "fail") +
            " directories=" + std::to_string(dirs) +
            " files=" + std::to_string(files) +
            " ignored=" + std::to_string(skipped) +
            " sent=" + std::to_string(sent) +
            " frames=" + std::to_string(frames) +
            " identity_us=" + std::to_string(identityUs) +
            " network_send_us=" + std::to_string(sendUs) +
            " wall_us=" + std::to_string(perf::Us(started,perf::Clock::now())));
    };
    std::vector<TreeEntry> entries;
    entries.reserve(kSnapshotBatch);
    std::string err;
    auto flush = [&]() -> bool {
        if (entries.empty()) return true;
        std::vector<uint8_t> payload;
        if (!Marshal(entries, payload)) return false;
        if(!GuardTransferRoot())return false;
        if(disk::current.relay){
            auto* relay=static_cast<disk::Relay*>(disk::current.relay);
            disk::Relay::ReadBudget(relay,0);
            if(relay->Delay())Sleep(relay->Delay());
        }
        const auto startSend=perf::Clock::now();
        const bool ok=fc.SendFrame(MsgType::TREE_SNAPSHOT, payload.data(),
                          static_cast<uint32_t>(payload.size()), 10000, connectionStop_, err);
        if(trace) sendUs+=perf::Us(startSend,perf::Clock::now());
        if(!ok) return false;
        sent+=entries.size(); ++frames;
        entries.clear();
        return true;
    };
    constexpr size_t kDirTimesBatchBytes = 56u * 1024u;
    DirTimesMsg dirTimesBatch;
    size_t dirTimesBytes = 4;
    auto flushDirTimes = [&]() -> bool {
        if (dirTimesBatch.entries.empty()) return true;
        std::vector<uint8_t> payload;
        if (!Marshal(dirTimesBatch, payload)) return false;
        if (!GuardTransferRoot()) return false;
        const auto startSend = perf::Clock::now();
        const bool ok = fc.SendFrame(MsgType::DIR_TIMES, payload.data(),
                          static_cast<uint32_t>(payload.size()), 10000, connectionStop_, err);
        if (trace) sendUs += perf::Us(startSend, perf::Clock::now());
        if (!ok) {
            log_->Log(LogLevel::Warn, "Snapshot DIR_TIMES failed: " + err);
            return false;
        }
        dirTimesBatch.entries.clear();
        dirTimesBytes = 4;
        return true;
    };
    auto captureDirTimes = [&](const std::wstring& dirPath) -> bool {
        if (!sourceTimes_) return true;
        SourceFileTimes dt{};
        if (!retention::GetDirectoryTimes(dirPath, dt)) {
            if (dirPath != cfg_.watchRootUtf16 && SourceMissing(dirPath)) return true;
            log_->LogWin32(LogLevel::Error,"Cannot inventory directory times " + WideToUtf8(dirPath),GetLastError());
            return false;
        }
        if (dirPath == cfg_.watchRootUtf16) lastRootTimes_ = dt;
        std::wstring relW;
        if (dirPath.size() > cfg_.watchRootUtf16.size()) {
            relW = dirPath.substr(cfg_.watchRootUtf16.size());
            if (!relW.empty() && (relW[0] == L'\\' || relW[0] == L'/')) relW.erase(0, 1);
        }
        std::string relUtf8 = WideToUtf8(relW);
        std::wstring checked;
        if (!relW.empty() && (Utf8ToWide(relUtf8) != relW ||
            !PathSanitizer::Validate(cfg_.watchRootUtf16,relUtf8,checked))) {
            incompleteInventory_ = true;
            log_->Log(LogLevel::Error,"Directory outside supported path limits " + compact_log::Quote(relUtf8));
            return true;
        }
        const size_t entrySize = 2u + relUtf8.size() + 16u;
        if (!dirTimesBatch.entries.empty() && dirTimesBytes + entrySize > kDirTimesBatchBytes) {
            if (!flushDirTimes()) return false;
        }
        dirTimesBatch.entries.push_back({std::move(relUtf8), dt});
        dirTimesBytes += entrySize;
        return true;
    };
    std::vector<std::wstring> stack{ cfg_.watchRootUtf16 };
    while (!stack.empty() && !stop_.load() && !connectionStop_.load()) {
        std::wstring dir = std::move(stack.back()); stack.pop_back();
        ++dirs;
        if (!captureDirTimes(dir)) { report(false); return false; }
        const std::wstring pat = JoinPath(dir, L"*");
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(pat.c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) {
            // Fail closed for access-denied / I/O errors: silently skipping a
            // subtree would falsely mark an incomplete inventory as complete.
            const DWORD e = GetLastError();
            if (e == ERROR_FILE_NOT_FOUND) {
                const DWORD attrs = GetFileAttributesW(dir.c_str());
                if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY))
                    continue; // an existing empty directory
            }
            if (dir != cfg_.watchRootUtf16 &&
                (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND || e == ERROR_DELETE_PENDING) &&
                SourceMissing(dir)) {
                ++skipped;
                log_->Log(LogLevel::Info, "Snapshot: source directory removed " +
                    compact_log::Quote(WideToUtf8(dir)));
                continue;
            }
            log_->LogWin32(LogLevel::Warn, "Snapshot: FindFirstFileW at " + WideToUtf8(dir), e);
            NoteDirectoryFailure(dir,e);
            report(false);
            return false;
        }
        bool ok = true;
        do {
            if (stop_.load() || connectionStop_.load()) { ok = false; break; }
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            const std::wstring full = JoinPath(dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                // Do not recursively enter links/junctions pointing outside Watch.
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
                    !log_folder::ExcludedSyncDirectory(fd.cFileName) &&
                    !serverFilter_.IsExcludedFolderName(fd.cFileName)) stack.push_back(full);
                else ++skipped;
                continue;
            }
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) { ++skipped; continue; }
            ++files;
            std::wstring rel = full.substr(cfg_.watchRootUtf16.size());
            if (!rel.empty() && (rel[0] == L'\\' || rel[0] == L'/')) rel.erase(0,1);
            TreeEntry e;
            e.relPath = WideToUtf8(rel);
            if(!serverFilter_.Accept(e.relPath)){++skipped;continue;}
            std::wstring checked;
            if (Utf8ToWide(e.relPath) != rel || !PathSanitizer::Validate(cfg_.watchRootUtf16,e.relPath,checked)) {
                ++skipped;
                incompleteInventory_ = true;
                log_->Log(LogLevel::Error,"File outside supported path limits " + compact_log::Quote(e.relPath));
                continue;
            }
            ULARGE_INTEGER u{};
            u.LowPart = fd.ftLastWriteTime.dwLowDateTime;
            u.HighPart = fd.ftLastWriteTime.dwHighDateTime;
            constexpr uint64_t kEpoch = 116444736000000000ull;
            e.mtimeNs = u.QuadPart > kEpoch ? (int64_t)((u.QuadPart - kEpoch) * 100ull) : 0;
            e.size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            const auto beforeId=perf::Clock::now();
            e.instanceId = GetFileInstanceId(full);
            if(trace) identityUs+=perf::Us(beforeId,perf::Clock::now());
            if (IsValidFileInstanceId(e.instanceId)) {
                TrackSourceIdentity(e.relPath, e.instanceId);
                entries.push_back(std::move(e));
                if (entries.size() == kSnapshotBatch && !flush()) { ok = false; break; }
            } else {
                // A producer can hold a file with incompatible share flags.
                // Remember it for eventual FILE_EVENT after the handle is freed;
                // do not fail/restart the WHOLE inventory because of one file.
                ++skipped;
                FileEventMsg pending{};
                pending.action = FileAction::Created;
                pending.relPath = e.relPath;
                pending.size = e.size;
                pending.mtimeNs = e.mtimeNs;
                QueueSourceRetry(pending, "metadata locked during snapshot");
                if (!durableQueue_ && queue_->Overflowed()) {
                    log_->Log(LogLevel::Error,
                        "snapshot: deferred-source limit exceeded; full reconciliation required");
                    ok = false;
                    break;
                }
            }
        } while (FindNextFileW(h, &fd));
        const DWORD lastError = GetLastError();
        FindClose(h);
        if (!ok) { report(false); return false; }
        if (lastError != ERROR_NO_MORE_FILES) {
            log_->LogWin32(LogLevel::Warn, "Snapshot: FindNextFileW at " + WideToUtf8(dir), lastError);
            NoteDirectoryFailure(dir,lastError);
            report(false);
            return false;
        }
    }
    if (stop_.load() || connectionStop_.load() || !flush() || !flushDirTimes() || !CheckSourceRoot(true)) { report(false); return false; }
    const auto beginEnd=perf::Clock::now();
    const uint8_t sourceStatusSupported = 1;
    const bool done=fc.SendFrame(MsgType::TREE_END, &sourceStatusSupported, 1, 10000, connectionStop_, err);
    if(trace) sendUs+=perf::Us(beginEnd,perf::Clock::now());
    if(!done) log_->Log(LogLevel::Warn,"Snapshot TREE_END failed: " + err);
    report(done);
    return done;
}

bool ClientEngine::SendFileEvent(FrameCodec& fc, const FileEventMsg& ev, bool* sentOnWire, std::string* wireIdentity) {
    if(!GuardTransferRoot())return false;
    if(sentOnWire) *sentOnWire=false;
    if(wireIdentity)wireIdentity->clear();
    FileEventMsg current = ev;
    // Includes replay of an old durable WAL: a skipped event is not sent,
    // and the worker retires its WAL record using the existing AckMissing path.
    if (!log_folder::NormalizeEvent(current, skipLogFiles_.load()) || !serverFilter_.Accept(log_folder::Target(current))) {
        if(ev.action==FileAction::Renamed&&serverFilter_.Accept(ev.relPath))queue_->RequireReconciliation();
        sourceRetries_.erase(log_folder::Target(ev));
        return true;
    }
    if (current.action == FileAction::Deleted && !IsValidFileInstanceId(current.instanceId)) return true;
    if (current.action != FileAction::Deleted) {
        const std::string rel = log_folder::Target(current);
        std::wstring source;
        if (!PathSanitizer::ValidateSource(cfg_.watchRootUtf16, rel, source)) {
            // Never read an unsafe path, but do not reconnect indefinitely just
            // because an individual local source path cannot be represented.
            QueueSourceRetry(current,"source path rejected by safety policy");return true;
        }
        // Directory/reparse records from an old WAL never enter file identity retry.
        const DWORD attrs=GetFileAttributesW(source.c_str());
        if(attrs!=INVALID_FILE_ATTRIBUTES && (attrs&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))){
            sourceRetries_.erase(rel);return true;
        }
        current.instanceId = GetFileInstanceId(source);
        if (!IsValidFileInstanceId(current.instanceId)) {
            DWORD a=GetFileAttributesW(source.c_str());
            DWORD sourceError=a==INVALID_FILE_ATTRIBUTES?GetLastError():ERROR_SUCCESS;
            if(a!=INVALID_FILE_ATTRIBUTES&&(a&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))){sourceRetries_.erase(rel);return true;}
            if(a==INVALID_FILE_ATTRIBUTES &&
               (sourceError==ERROR_FILE_NOT_FOUND || sourceError==ERROR_PATH_NOT_FOUND ||
                sourceError==ERROR_DELETE_PENDING) && SourceMissing(source)) {
                sourceRetries_.erase(rel);
                // No transfer was offered for this event. Report the missing
                // path without giving the receiver permission to delete data.
                std::vector<uint8_t> notice;
                std::string error;
                return Marshal(ResyncMsg{rel}, notice) &&
                    fc.SendFrame(MsgType::SOURCE_MISSING_NOTICE, notice.data(),
                        static_cast<uint32_t>(notice.size()), 10000, connectionStop_, error);
            }
            QueueSourceRetry(current, "identity temporarily unavailable");
            return true; // not sent; caller retains durable record until FILE_COMMITTED
        }
        TrackSourceIdentity(rel, current.instanceId);
        WIN32_FILE_ATTRIBUTE_DATA stats{};
        if (GetFileAttributesExW(source.c_str(),GetFileExInfoStandard,&stats)) {
            current.size = (uint64_t(stats.nFileSizeHigh) << 32) | stats.nFileSizeLow;
            ULARGE_INTEGER timestamp{};
            timestamp.LowPart = stats.ftLastWriteTime.dwLowDateTime;
            timestamp.HighPart = stats.ftLastWriteTime.dwHighDateTime;
            constexpr uint64_t kEpoch100ns = 116444736000000000ull;
            current.mtimeNs = timestamp.QuadPart > kEpoch100ns
                ? int64_t((timestamp.QuadPart - kEpoch100ns) * 100ull) : 0;
        }
        if (!IsSourceStable(current.mtimeNs)) {
            QueueSourceRetry(current, "recently modified");
            return true;
        }
    }
    std::vector<uint8_t> payload;
    if (!Marshal(current, payload)) return false;
    std::string err;
    if (!fc.SendFrame(MsgType::FILE_EVENT, payload.data(),
                      (uint32_t)payload.size(), 10000, connectionStop_, err)) {
        log_->Log(LogLevel::Warn, "FILE_EVENT send failed: " + err);
        CancelConnection();
        return false;
    }
    lastSourceStatus_ = -1; // Server invalidates readiness when it receives a file event.
    if(sentOnWire) *sentOnWire=true;
    if(wireIdentity) *wireIdentity=current.instanceId;
    if (current.action != FileAction::Deleted) {
        const auto& path=(current.action==FileAction::Renamed && !current.newRelPath.empty())
            ? current.newRelPath : current.relPath;
        sourceRetries_.erase(path);
    }
    return true;
}

void ClientEngine::HandleVerifyRequest(FrameCodec& fc,const std::vector<uint8_t>& payload){
    using namespace fast_unchanged;
    std::vector<TreeEntry> entries;
    // Check count and wire cap before the legacy inventory decoder allocates.
    if(verifyAckCount_||!awaitingCommit_.empty()||payload.size()<4||payload.size()>kMaxRequestBytes||
       payload[2]||payload[3]||(unsigned(payload[0])+256u*payload[1])>kMaxFiles||
       !Unmarshal(payload.data(),static_cast<uint32_t>(payload.size()),entries)||entries.empty()){
        log_->Log(LogLevel::Warn,"VERIFY_BATCH invalid request");CancelConnection();return;
    }
    uint64_t bytes=0;
    for(const auto& e:entries){
        if(e.size>kMaxFileBytes||bytes>kMaxBatchBytes-e.size||!IsValidFileInstanceId(e.instanceId)||
           !serverFilter_.Accept(e.relPath)){
            log_->Log(LogLevel::Warn,"VERIFY_BATCH invalid entry");CancelConnection();return;
        }
        bytes+=e.size;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    // One dedicated WorkerThreadProc per source. Cache the storage hint only,
    // never an identity or digest, across batches and reconnections.
    using Drive = AdaptiveVerification::Drive;
    thread_local const auto drive = AdaptiveVerification::DetectDrive(cfg_.watchRootUtf16);
    auto* relay=static_cast<disk::Relay*>(disk::current.relay);
    if(relay)disk::Relay::ReadBudget(relay,0);
    const unsigned cap = relay&&relay->Delay()?1u:drive == Drive::NVMe ? 3u : drive == Drive::SSD ? 2u : 1u;
    const unsigned readers = (std::min)(cap, (std::max)(1u, std::thread::hardware_concurrency() / 2));
    auto hashes = SourceBatch(cfg_.watchRootUtf16, entries, stop_, connectionStop_, deadline).Run(readers);
    if (stop_.load() || connectionStop_.load()) return;
    if(!GuardTransferRoot())return;
    verifyAckCount_ = hashes.size();
    if (!PublishSourceStatus(fc)) return;
    auto wire=Encode(hashes,sourceTimes_);std::string error;
    if(wire.empty()||!fc.SendFrame(MsgType::VERIFY_BATCH_HASHES,wire.data(),static_cast<uint32_t>(wire.size()),10000,connectionStop_,error)){
        log_->Log(LogLevel::Warn,"VERIFY_BATCH send failed: "+error);CancelConnection();return;
    }
}

bool ClientEngine::SendDirectoryChanges(FrameCodec& fc) {
    if (!sourceTimes_) { directoryChanges_.Reset(); return true; }
    const auto now = std::chrono::steady_clock::now();
    // ReadDirectoryChangesW reports children. A time-only change on the
    // watched root itself may have no child notification.
    if (now >= nextRootSample_) {
        nextRootSample_ = now + std::chrono::seconds(5);
        SourceFileTimes sample;
        if (!retention::GetDirectoryTimes(cfg_.watchRootUtf16,sample)) {
            log_->LogWin32(LogLevel::Error,"Cannot refresh source root times",GetLastError());
            return false;
        }
        if (!(sample == lastRootTimes_) && !directoryChanges_.Mark("")) queue_->RequireReconciliation();
    }
    DirTimesMsg batch;
    for (const auto& path : directoryChanges_.Take(now)) {
        if (!serverFilter_.AcceptDirectory(path,false)) continue;
        std::wstring full = cfg_.watchRootUtf16;
        if (!path.empty() && !PathSanitizer::ValidateSource(cfg_.watchRootUtf16,path,full)) {
            incompleteInventory_ = true;
            log_->Log(LogLevel::Error,"Cannot represent directory " + compact_log::Quote(path));
            continue;
        }
        SourceFileTimes times;
        if (!retention::GetDirectoryTimes(full,times)) {
            const auto attr = GetFileAttributesW(full.c_str());
            if (!path.empty() && (SourceMissing(full) || (attr != INVALID_FILE_ATTRIBUTES &&
                (!(attr & FILE_ATTRIBUTE_DIRECTORY) || (attr & FILE_ATTRIBUTE_REPARSE_POINT))))) continue;
            log_->LogWin32(LogLevel::Error,"Cannot refresh directory times " + path,GetLastError());
            return false; // the next snapshot resamples the entire tree
        }
        if (path.empty()) lastRootTimes_ = times;
        batch.entries.push_back({path,times});
    }
    if (batch.entries.empty()) return true;
    std::vector<uint8_t> payload;
    std::string error;
    if (!GuardTransferRoot() || !Marshal(batch,payload) ||
        !fc.SendFrame(MsgType::DIR_TIMES,payload.data(),static_cast<uint32_t>(payload.size()),10000,connectionStop_,error)) {
        log_->Log(LogLevel::Error,"DIR_TIMES refresh failed " + error);
        return false;
    }
    lastSourceStatus_ = -1; // server invalidates readiness on a live batch
    return true;
}

bool ClientEngine::PublishSourceStatus(FrameCodec& fc) {
    if (!SendDirectoryChanges(fc)) { CancelConnection(); return false; }
    const bool walReady = !durableQueue_ || (durableQueue_->Healthy()
        && !durableQueue_->NeedsReconciliation() && durableQueue_->Size() == 0);
    const uint8_t ready = watcher_->IsMonitoring() && !watcher_->HasPending()
        && !queue_->Overflowed() && queue_->Size() == 0 && sourceRetries_.empty()
        && awaitingCommit_.empty() && verifyAckCount_ == 0 && walReady
        && !directoryChanges_.Pending() && !incompleteInventory_;
    if (lastSourceStatus_ == ready) return true;
    std::string error;
    if (!fc.SendFrame(MsgType::SOURCE_STATUS, &ready, 1, 10000, connectionStop_, error)) {
        log_->Log(LogLevel::Warn, "SOURCE_STATUS send failed: " + error);
        CancelConnection();
        return false;
    }
    lastSourceStatus_ = ready;
    return true;
}

void ClientEngine::SendCompletedReport(FrameCodec& fc) {
    // Never sync the live log through the watcher or normal data queue.
    // Respond only after local outstanding work has drained as well.
    std::string err;
    const auto send=[&](MsgType type,const uint8_t* p,uint32_t n) {
        if(fc.SendFrame(type,p,n,10000,connectionStop_,err)) return true;
        CancelConnection(); return false;
    };
    if((durableQueue_&&durableQueue_->NeedsReconciliation())||!client_report::ClientReady(queue_->Size(),sourceRetries_.size(),
           durableQueue_?durableQueue_->Size():0,!awaitingCommit_.empty(),queue_->Overflowed())) {
        send(MsgType::CLIENT_REPORT_END,nullptr,0);return;
    }
    std::vector<uint8_t> bytes;
    uint8_t hash[32]{};
    // SHA256 of the captured bytes, not a second read of the changing file.
    if(!log_->Snapshot(bytes) || bytes.empty() || !Sha256::HashBuffer(bytes.data(),bytes.size(),hash)) {
        const uint8_t unavailable=0;
        send(MsgType::CLIENT_REPORT_END,&unavailable,1);return;
    }
    for(size_t off=0;off<bytes.size();) {
        const auto n=static_cast<uint32_t>((std::min)(bytes.size()-off,size_t(client_report::kChunkBytes)));
        if(!send(MsgType::CLIENT_REPORT_DATA,bytes.data()+off,n))return;
        off+=n;
    }
    send(MsgType::CLIENT_REPORT_END,hash,32);
}

void ClientEngine::HandleExitForCopy(const std::vector<uint8_t>& payload) {
    exe_copy::Record request{};
    if (!exit_authorization::Decode(payload.data(), payload.size(), cfg_.token, request)) {
        log_->Log(LogLevel::Warn, "EXE_COPY Exit request ignored: invalid authorization");
        return;
    }
    if(stop_.load()||!ui_)return;
    // Never stop/reconnect the socket here. The UI checks root/boot/job and
    // enters its ordinary Stop flow; it alone can publish a clean-stop receipt.
    ui_->OnClientExitForCopy(request);
}

void ClientEngine::HandleFrame(FrameCodec& fc, MsgType type, const std::vector<uint8_t>& payload) {
    // Incoming file requests and receipts must never be applied to a different
    // directory that appeared at the registered path between periodic checks.
    if(!watchedId_.empty() && type!=MsgType::HEARTBEAT && type!=MsgType::HEARTBEAT_ACK &&
       !CheckSourceRoot()){
        CancelConnection(client_health::ReconnectReason::SnapshotError);
        return;
    }
    switch (type) {
        case MsgType::CLIENT_EXIT_FOR_COPY:
            HandleExitForCopy(payload);
            break;
        case MsgType::HEARTBEAT: {
            std::string err;
            if(!fc.SendFrame(MsgType::HEARTBEAT_ACK, nullptr, 0, 10000, connectionStop_, err))CancelConnection();
            break;
        }
        case MsgType::HEARTBEAT_ACK:
            break;
        case MsgType::CLIENT_REPORT_REQUEST:
            if(payload.empty()) SendCompletedReport(fc);
            break;
        case MsgType::CLIENT_REPORT_ACK:
            if(payload.size()==1) log_->Log(payload[0]==1?LogLevel::Info:LogLevel::Warn,
                payload[0]==1?"CLIENT_REPORT saved on Server":"CLIENT_REPORT not saved; retry on reconnect");
            break;
        case MsgType::VERIFY_BATCH_REQUEST:
            HandleVerifyRequest(fc,payload);
            break;
        case MsgType::VERIFY_BATCH_ACK:
            // Snapshot-only results never acknowledge watcher WAL records.
            if(!fast_unchanged::ValidAck(payload,verifyAckCount_)){
                log_->Log(LogLevel::Warn,"VERIFY_BATCH invalid ACK");CancelConnection();
            }
            verifyAckCount_=0;
            break;
        case MsgType::V5_SIGNATURE_PAGE:
            HandleV5SignaturePage(fc, payload);
            break;
        case MsgType::FILE_RETRY_FULL: {
            ResyncMsg retry;
            if (!Unmarshal(payload.data(), (uint32_t)payload.size(), retry) ||
                awaitingCommit_ != retry.relPath) {
                log_->Log(LogLevel::Error,"Unexpected FILE_RETRY_FULL");
                CancelConnection();
                break;
            }
            awaitingCommit_.clear();
            awaitingUnchanged_ = false;
            awaitingSize_ = 0;
            fullLiteralPaths_.insert(retry.relPath);
            log_->Log(LogLevel::Warn,"RETRY_PENDING Server SHA mismatch: " + retry.relPath +
                "; retry as full file when requested");
            break;
        }
        case MsgType::CLIENT_DELETE_ACK: {
            FileEventMsg deleted;
            std::wstring source;
            if (!Unmarshal(payload.data(), static_cast<uint32_t>(payload.size()), deleted) ||
                deleted.action != FileAction::Deleted || !IsValidFileInstanceId(deleted.instanceId) ||
                !PathSanitizer::Validate(cfg_.watchRootUtf16, deleted.relPath, source)) {
                CancelConnection();
                break;
            }
            if (durableQueue_ && !durableQueue_->AckArchived(deleted)) {
                CancelConnection();
                break;
            }
            const auto current = GetFileInstanceId(source);
            if (durableQueue_ && ((IsValidFileInstanceId(current) && current != deleted.instanceId) ||
                (current.empty() && SourceMissing(source))) &&
                !durableQueue_->AckSkippedGeneration(deleted.relPath, deleted.instanceId)) {
                CancelConnection();
                break;
            }
            if (IsValidFileInstanceId(current) && current != deleted.instanceId) {
                FileEventMsg created;
                created.action = FileAction::Created;
                created.relPath = deleted.relPath;
                SendFileEvent(fc, created);
            }
            break;
        }
        case MsgType::FILE_SKIPPED: {
            FileEventMsg skipped{};
            std::wstring source;
            if(!Unmarshal(payload.data(),static_cast<uint32_t>(payload.size()),skipped) ||
               (!awaitingCommit_.empty() && (awaitingCommit_!=skipped.relPath||
                    v5_.expectedInstanceId!=skipped.instanceId)) ||
               skipped.action!=FileAction::Created || skipped.size || skipped.mtimeNs ||
               !IsValidFileInstanceId(skipped.instanceId) ||
               !PathSanitizer::Validate(cfg_.watchRootUtf16,skipped.relPath,source)) {
                log_->Log(LogLevel::Error,"Invalid FILE_SKIPPED policy ACK");
                CancelConnection();break;
            }
            if(!awaitingCommit_.empty()){
                // The source was hashed under the V5 read lease. Never retire a later edit.
                if(durableQueue_&&!durableQueue_->AckCommittedThrough(skipped.relPath,commitThrough_))
                    durableQueue_->RequireReconciliation();
                awaitingCommit_.clear();awaitingUnchanged_=false;
                fullLiteralPaths_.erase(skipped.relPath);
                break;
            }
            bool removed=false;
            if(durableQueue_ && !durableQueue_->AckSkippedGeneration(skipped.relPath,skipped.instanceId,&removed)) {
                if(walHealthy_.exchange(false))log_->Log(LogLevel::Error,"RETENTION_SKIP WAL ACK failed; retaining record for replay");
            }
            // Snapshot skips without a matching WAL entry need no disk write.
            (void)removed; // actor reclaims only after durable policy ACK
            // Never call OnFileDone or pretend a SHA-verified commit. Keep
            // deferred/newer changes intact; the Server decides their policy.
            break;
        }
        case MsgType::FILE_COMMITTED: {
            FileDoneMsg committed;
            if (!Unmarshal(payload.data(), (uint32_t)payload.size(), committed) ||
                awaitingCommit_ != committed.relPath ||
                awaitingSize_ != committed.finalSize ||
                std::memcmp(awaitingSha_, committed.sha256, 32) != 0) {
                log_->Log(LogLevel::Warn, "Unexpected FILE_COMMITTED ACK");
                CancelConnection();
                break;
            }
            awaitingCommit_.clear();
            fullLiteralPaths_.erase(committed.relPath);
            if(durableQueue_) {
                if(!durableQueue_->AckCommittedThrough(committed.relPath,commitThrough_)) {
                    if(walHealthy_.exchange(false))log_->Log(LogLevel::Error,"WAL commit ACK persistence failed; server verified file, keeping record for replay");
                }
                // Actor batches ACKs and reclaims segments off the network thread.
            }
            const bool unchanged = awaitingUnchanged_;
            awaitingUnchanged_ = false;
            // No per-file log or UI callback when the Server verified an
            // identical file. This stays quiet across process restarts.
            if (!unchanged) {
                log_->Log(LogLevel::Info, compact_log::Done(committed.relPath,committed.finalSize));
                if (ui_) ui_->OnFileDone(committed.relPath, committed.finalSize);
            }
            break;
        }
        case MsgType::SYNC_REQUEST_INIT: {
            if (!awaitingCommit_.empty()) {
                log_->Log(LogLevel::Error, "Server requested next file before previous commit ACK");
                CancelConnection();
                break;
            }
            SyncRequestInitMsg m;
            if (Unmarshal(payload.data(), (uint32_t)payload.size(), m))
                HandleSyncRequestInit(fc, m);
            break;
        }
        case MsgType::SYNC_REQUEST_BLOCKS: {
            if (!awaitingCommit_.empty()) {
                log_->Log(LogLevel::Error, "Server sent blocks request before FILE_COMMITTED");
                CancelConnection();
                break;
            }
            SyncRequestBlocksMsg m;
            if (Unmarshal(payload.data(), (uint32_t)payload.size(), m))
                HandleSyncRequestBlocks(fc, m);
            break;
        }
        case MsgType::ERROR_MSG: {
            ErrorMsg m;
            if (Unmarshal(payload.data(), (uint32_t)payload.size(), m)) {
                log_->Log(LogLevel::Warn,
                          "Server error code=" + std::to_string((int)m.code) + " " + m.message);
                if (m.code == ErrorCode::Auth) SetState(ConnStateUi::AuthFail);
                // A failed file cannot complete: reconnect and rebuild the
                // sorted snapshot instead of waiting forever for its ACK.
                CancelConnection();
            }
            break;
        }
        default: break;
    }
}

bool ClientEngine::SourceMissing(const std::wstring& path) const {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
    const DWORD error = GetLastError();
    if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND &&
        error != ERROR_DELETE_PENDING) return false;
    // Avoid interpreting an unavailable source drive as a mass deletion.
    const DWORD root = GetFileAttributesW(cfg_.watchRootUtf16.c_str());
    return root != INVALID_FILE_ATTRIBUTES && (root & FILE_ATTRIBUTE_DIRECTORY);
}

bool ClientEngine::ReportMissingGeneration(FrameCodec& fc, const std::string& path,
                                           const std::string& id) {
    if(!GuardTransferRoot())return false;
    if (!IsValidFileInstanceId(id)) return false;
    FileEventMsg deleted{};
    deleted.action = FileAction::Deleted;
    deleted.relPath = path;
    deleted.instanceId = id;
    {
        std::lock_guard<std::mutex> lock(sourceIdentitiesMu_);
        const auto known = sourceIdentities_.find(path);
        if (known != sourceIdentities_.end() && known->second == id)
            sourceIdentities_.erase(known);
    }
    if (durableQueue_ && !durableQueue_->Push(deleted)) {
        if (walHealthy_.exchange(false))
            log_->Log(LogLevel::Warn, "WAL unavailable for removed source; retaining event in RAM");
        queue_->Push(deleted);
    }
    // Send the exact deletion ahead of the transfer interruption. A legacy
    // receiver still recognizes both frames and processes its normal delete
    // queue after the active transfer is released.
    if (SendFileEvent(fc, deleted)) DeferFile(fc, path, "source deleted");
    else CancelConnection();
    return true;
}

void ClientEngine::DeferFile(FrameCodec& fc, const std::string& relPath,
                             const std::string& reason) {
    log_->Log(LogLevel::Warn, "DEFER " + compact_log::Quote(relPath) + " " + reason);
    if(durableQueue_ && !durableQueue_->DeferSent(relPath,commitThrough_)){
        durableQueue_->RequireReconciliation();
        CancelConnection();
        return;
    }
    ResyncMsg deferred;
    deferred.relPath = relPath;
    std::vector<uint8_t> payload;
    std::string err;
    if (!Marshal(deferred, payload) ||
        !fc.SendFrame(MsgType::FILE_DEFERRED, payload.data(),
                      (uint32_t)payload.size(), 10000, connectionStop_, err)) {
        log_->Log(LogLevel::Warn, "FILE_DEFERRED send failed: " + err);
        CancelConnection();
    }
}

void ClientEngine::HandleSyncRequestInit(FrameCodec& fc, const SyncRequestInitMsg& m) {
    commitThrough_=durableQueue_?durableQueue_->CaptureSentThrough(m.relPath):0;
    if(!serverFilter_.Accept(m.relPath)) {
        log_->Log(LogLevel::Warn,"FILTER: rejected excluded source request; reconnect for filtered inventory");
        CancelConnection(); return;
    }
    std::wstring full = JoinPath(cfg_.watchRootUtf16, Utf8ToWide(m.relPath));
    FileBlockReader reader(full);
    std::vector<BlockEntry> blocks;
    if (!ComputeBlockHashes(reader, blocks)) {
        DeferFile(fc, m.relPath, "hash computation failed");
        return;
    }
    // Detect a file modified while its block hashes were being calculated.
    FileIo sourceMeta;
    int64_t sourceMtime = 0;
    if (!sourceMeta.OpenForRead(full) || !sourceMeta.GetMtimeNs(sourceMtime)) {
        DeferFile(fc, m.relPath, "source unavailable during hashing");
        return;
    }
    const uint64_t sourceSize = sourceMeta.Size();
    if (sourceSize != reader.Size()) {
        DeferFile(fc, m.relPath, "source size changed during hashing");
        return;
    }
    BlockHashesMsg bh;
    bh.relPath = m.relPath;
    bh.blocks.reserve(blocks.size());
    for (const auto& b : blocks) bh.blocks.push_back({ b.offset, b.crc32, b.size });
    int64_t afterMtime = 0;
    if (!sourceMeta.GetMtimeNs(afterMtime) || afterMtime != sourceMtime ||
        sourceMeta.Size() != sourceSize) {
        DeferFile(fc, m.relPath, "source changed while hashing");
        return;
    }
    std::vector<uint8_t> payload;
    if (!Marshal(bh, payload)) {
        DeferFile(fc, m.relPath, "block hash payload exceeds 1 MiB protocol limit");
        return;
    }
    std::string err;
    if (!fc.SendFrame(MsgType::BLOCK_HASHES, payload.data(),
                      (uint32_t)payload.size(), 10000, connectionStop_, err)) {
        log_->Log(LogLevel::Warn, "BLOCK_HASHES send failed: " + err);
        CancelConnection();
    }
}

void ClientEngine::HandleSyncRequestBlocks(FrameCodec& fc,
                                           const SyncRequestBlocksMsg& m) {
    if(!serverFilter_.Accept(m.relPath)) {
        log_->Log(LogLevel::Warn,"FILTER: rejected excluded blocks request");
        CancelConnection(); return;
    }
    std::wstring full = JoinPath(cfg_.watchRootUtf16, Utf8ToWide(m.relPath));
    commitThrough_=durableQueue_?durableQueue_->CaptureSentThrough(m.relPath):0;
    FileBlockReader reader(full);
    uint64_t size = reader.Size();
    FileIo sourceMeta;
    int64_t initialMtime = 0;
    if (!sourceMeta.OpenForRead(full) || !sourceMeta.GetMtimeNs(initialMtime)) {
        DeferFile(fc, m.relPath, "source unavailable for transfer");
        return;
    }
    SourceFileTimes beforeTimes{};
    if(sourceTimes_&&!sourceMeta.GetSourceTimes(beforeTimes)){
        DeferFile(fc,m.relPath,"cannot sample source timestamps");return;
    }
    uint8_t beforeSha[32];
    if (!ComputeFileSha256(reader, beforeSha) || sourceMeta.Size() != size) {
        DeferFile(fc, m.relPath, "source changed before transfer");
        return;
    }

    log_->Log(LogLevel::Info,compact_log::Start(m.relPath,size));
    std::vector<uint8_t> buf(kMaxChunkData);
    for (uint64_t off : m.needOffsets) {
        uint64_t remain = (size > off) ? size - off : 0;
        uint32_t toRead = (uint32_t)(std::min<uint64_t>)(remain, kMaxChunkData);
        if (toRead == 0) continue;
        uint64_t got = reader.ReadAt(off, buf.data(), toRead);
        if (got == (uint64_t)-1 || got < toRead) {
            DeferFile(fc, m.relPath, "read failed at block " + std::to_string(off));
            return;
        }
        FileChunkMsg chunk;
        chunk.relPath = m.relPath;
        chunk.offset  = off;
        chunk.data.assign(buf.begin(), buf.begin() + got);
        std::vector<uint8_t> payload;
        if (!Marshal(chunk, payload)) {
            DeferFile(fc, m.relPath, "marshal chunk failed");
            return;
        }
        std::string err;
        if (!fc.SendFrame(MsgType::FILE_CHUNK, payload.data(),
                          (uint32_t)payload.size(), 10000, connectionStop_, err)) {
            log_->Log(LogLevel::Warn, "Send chunk failed: " + err + " file="+compact_log::Quote(m.relPath));
            CancelConnection(); // Partial TCP frame: never reuse this stream.
            return;
        }
    }

    uint8_t sha[32];
    int64_t finalMtime = 0;
    if (!sourceMeta.GetMtimeNs(finalMtime) || finalMtime != initialMtime ||
        sourceMeta.Size() != size || !ComputeFileSha256(reader, sha) ||
        std::memcmp(beforeSha, sha, 32) != 0) {
        DeferFile(fc, m.relPath, "source changed during transfer");
        return;
    }
    FileDoneMsg done;
    done.relPath   = m.relPath;
    done.finalSize = size;
    std::memcpy(done.sha256, sha, 32);
    std::vector<uint8_t> payload;
    if(sourceTimes_&&(!sourceMeta.GetSourceTimes(done.times)||!(done.times==beforeTimes))){
        DeferFile(fc,m.relPath,"source timestamps changed or unreadable");return;
    }
    if(!GuardTransferRoot())return;
    if (!MarshalCompletion(done,sourceTimes_,payload)){CancelConnection();return;}
    std::string err;
    if (!fc.SendFrame(MsgType::FILE_DONE, payload.data(), (uint32_t)payload.size(),
                      5000, connectionStop_, err)) {
        log_->Log(LogLevel::Warn, "FILE_DONE send failed: " + err+" file="+compact_log::Quote(m.relPath));
        CancelConnection();
        return;
    }
    // Do not declare success or send another file until FILE_COMMITTED.
    awaitingCommit_ = m.relPath;
    commitDeadline_=CommitDeadline(size);
    awaitingUnchanged_ = false;
    awaitingSize_ = size;
    std::memcpy(awaitingSha_, sha, 32);

}

void ClientEngine::SetState(ConnStateUi s) {
    if (state_.exchange(s) != s) {
        if (ui_) ui_->OnConnState(s);
    }
}

// ============================ V5 Byte-Range Delta ============================
void ClientEngine::HandleV5SignaturePage(FrameCodec& fc,
                                         const std::vector<uint8_t>& wire) {
    V5SignaturePage page;
    if (!Unpack(wire.data(), (uint32_t)wire.size(), page) ||
        !awaitingCommit_.empty() || !page.blockSize ||
        page.blockSize > 1024u * 1024u ||
        (NeedsLiteralStream(page.baseSize,page.blockSize) &&
         (!page.last || page.firstIndex || !page.items.empty() || !page.prefix.empty()))) {
        log_->Log(LogLevel::Warn, "SEMV: malformed signature page");
        CancelConnection(); return;
    }
    if (page.firstIndex == 0) {
        v5_ = V5Context{};
        v5_.path = page.path;
        v5_.expectedInstanceId = page.expectedInstanceId;
        v5_.baseSize = page.baseSize;
        v5_.blockSize = page.blockSize;
        v5_.baseSha = page.baseSha;
        v5_.prefix = page.prefix;
    }
    if (v5_.path.empty() || page.path != v5_.path ||
        !IsValidFileInstanceId(page.expectedInstanceId) ||
        page.expectedInstanceId != v5_.expectedInstanceId ||
        page.baseSize != v5_.baseSize || page.blockSize != v5_.blockSize ||
        page.baseSha != v5_.baseSha || page.prefix != v5_.prefix ||
        page.firstIndex != v5_.signatures.size() ||
        v5_.signatures.size() + page.items.size() > kSignatureLimit) {
        log_->Log(LogLevel::Warn, "SEMV: out-of-sequence signature catalogue");
        CancelConnection(); return;
    }
    for (const auto& sig : page.items) {
        const uint64_t index = v5_.signatures.size();
        if (!sig.length || sig.length > page.blockSize ||
            sig.sourceOffset != index * uint64_t(page.blockSize) ||
            sig.sourceOffset >= page.baseSize ||
            sig.length != (std::min)(uint64_t(page.blockSize),
                                     page.baseSize - sig.sourceOffset)) {
            log_->Log(LogLevel::Warn, "SEMV: invalid signature entry");
            CancelConnection(); return;
        }
        v5_.signatures.push_back(sig);
    }
    if (page.last) {
        const uint64_t count = page.baseSize / page.blockSize +
            ((page.baseSize % page.blockSize) != 0);
        if (!NeedsLiteralStream(page.baseSize,page.blockSize) && count != v5_.signatures.size()) {
            log_->Log(LogLevel::Warn, "SEMV: truncated signature catalogue");
            CancelConnection(); return;
        }
        SendV5Delta(fc);
    }
}

void ClientEngine::SendV5Delta(FrameCodec& fc) {
    const std::string path = v5_.path;
    commitThrough_=durableQueue_?durableQueue_->CaptureSentThrough(path):0;
    if(!serverFilter_.Accept(path)) {
        log_->Log(LogLevel::Warn,"FILTER: rejected excluded delta request");
        CancelConnection(); return;
    }
    std::wstring source;
    if (!PathSanitizer::ValidateSource(cfg_.watchRootUtf16, path, source)) {
        log_->Log(LogLevel::Warn, "SEMV: server requested unsafe source path file="+compact_log::Quote(path));
        CancelConnection(); return;
    }
    const std::string currentId = GetFileInstanceId(source);
    if (currentId != v5_.expectedInstanceId) {
        if (!IsValidFileInstanceId(currentId)) {
            if (!SourceMissing(source) || !ReportMissingGeneration(fc, path, v5_.expectedInstanceId))
                DeferFile(fc, path, "source identity temporarily unavailable");
            return;
        }
        DeferFile(fc, path, "source file was recreated");
        FileEventMsg changed{};
        changed.action = FileAction::Created;
        changed.relPath = path;
        SendFileEvent(fc, changed);
        return;
    }
    FileBlockReader sourceReader(source);
    FileIo sourceMeta;
    const auto retireIfDeleted = [&] {
        // A Windows DeleteFile can leave the path temporarily inaccessible
        // while our own read handles are open. Probe the open generation too.
        return (sourceMeta.IsDeletePending() || SourceMissing(source)) &&
            ReportMissingGeneration(fc, path, currentId);
    };
    const auto deferUnavailable = [&](const char* reason) {
        if (!retireIfDeleted()) DeferFile(fc, path, reason);
    };
    int64_t mtime = 0;
    if (!sourceMeta.OpenForRead(source) || !sourceMeta.GetMtimeNs(mtime)) {
        deferUnavailable("source unavailable");return;
    }
    SourceFileTimes beforeTimes{};
    if(sourceTimes_&&!sourceMeta.GetSourceTimes(beforeTimes)){
        deferUnavailable("cannot sample source timestamps");return;
    }
    const uint64_t size = sourceMeta.Size();
    if (!IsSourceStable(mtime)) {
        DeferFile(fc, path, "source modified in last 5 seconds");return;
    }
    uint8_t initialSha[32];
    if (!ComputeFileSha256(sourceReader, initialSha)) {
        deferUnavailable("source SHA256 failed");return;
    }
    // Fast path: the committed Server file is byte-identical. Avoid copying
    // the full base into a temp file and avoid streaming any file data.
    if (size == v5_.baseSize &&
        std::memcmp(initialSha, v5_.baseSha.data(), 32) == 0) {
        int64_t nowMtime = 0; uint8_t checked[32];
        if (GetFileInstanceId(source) != currentId ||
            !sourceMeta.GetMtimeNs(nowMtime) || nowMtime != mtime ||
            sourceMeta.Size() != size ||
            !ComputeFileSha256(sourceReader, checked) ||
            std::memcmp(initialSha, checked, 32) != 0) {
            deferUnavailable("unchanged source changed during verification");return;
        }
        if (retireIfDeleted()) return;
        FileDoneMsg confirmed{};
        confirmed.relPath=path;confirmed.finalSize=size;
        std::memcpy(confirmed.sha256,initialSha,32);
        std::vector<uint8_t> message; std::string sendError;
        if(sourceTimes_&&(!sourceMeta.GetSourceTimes(confirmed.times)||!(confirmed.times==beforeTimes))){
            deferUnavailable("source timestamps changed or unreadable");return;
        }
        if(!GuardTransferRoot())return;
        if (!MarshalCompletion(confirmed,sourceTimes_,message) ||
            !fc.SendFrame(MsgType::V5_UNCHANGED,message.data(),
                 (uint32_t)message.size(),30000,connectionStop_,sendError)) {
            log_->Log(LogLevel::Warn,"SEMV: unchanged ACK send failed: "+sendError+" file="+compact_log::Quote(path));
            CancelConnection();return;
        }
        awaitingCommit_=path;awaitingSize_=size;
        commitDeadline_=CommitDeadline(size);
        awaitingUnchanged_ = true;
        std::memcpy(awaitingSha_,initialSha,32);
        // Silent unchanged: still await the Server SHA-256 verification ACK.
        return;
    }
    std::vector<ByteOp> operations;
    bool stream = size <= safe_defer::kFullLiteralCutoff || fullLiteralPaths_.count(path) ||
                  v5_.signatures.empty();
    if (!stream && !BuildBytePlan(size,
            [&](uint64_t pos, void* b, uint32_t n) {return sourceReader.ReadAt(pos,b,n);},
            v5_.blockSize, v5_.signatures, v5_.prefix, operations)) {
        // A fragmented plan can exceed the operation cap. Verify the source
        // again below before falling back to a bounded literal stream.
        std::vector<ByteOp>().swap(operations);
        stream=true;
    }
    uint8_t checkedSha[32]; int64_t checkedTime = 0;
    if (GetFileInstanceId(source) != currentId ||
        !ComputeFileSha256(sourceReader, checkedSha) ||
        !sourceMeta.GetMtimeNs(checkedTime) || mtime != checkedTime ||
        sourceMeta.Size() != size || std::memcmp(initialSha,checkedSha,32) != 0) {
        deferUnavailable("source changed while building delta");return;
    }
    if (retireIfDeleted()) return;
    V5Begin begin;
    begin.path=path; begin.size=size;
    std::memcpy(begin.targetSha.data(), initialSha, 32);
    begin.baseSha=v5_.baseSha;
    std::vector<uint8_t> payload;
    std::string err;
    if(!GuardTransferRoot())return;
    if (!Pack(begin,payload) || !fc.SendFrame(MsgType::V5_BEGIN,payload.data(),
          (uint32_t)payload.size(),30000,connectionStop_,err)) {
        log_->Log(LogLevel::Warn,"SEMV: BEGIN send failed: "+err+" file="+compact_log::Quote(path));
        CancelConnection();return;
    }
    log_->Log(LogLevel::Info,compact_log::Start(path,size));
    uint64_t copied = 0, literals = 0, resent = 0;
    auto nextDeleteProbe = std::chrono::steady_clock::now();
    uint64_t literalOffset=0;
    size_t operationIndex=0;
    ByteOp op{};
    while (stream ? NextLiteral(size,literalOffset,op) : operationIndex<operations.size()) {
        if (!stream) op=operations[operationIndex++];
        if (stop_.load() || connectionStop_.load()) return;
        const auto now = std::chrono::steady_clock::now();
        if (now >= nextDeleteProbe) {
            if (!GuardTransferRoot() || retireIfDeleted()) return;
            nextDeleteProbe = now + std::chrono::milliseconds(500);
        }
        if (op.kind == ByteOp::Copy) {
            V5Copy cmd;cmd.path=path;cmd.dest=op.destination;
            cmd.source=op.source;cmd.length=op.length;
            if (!Pack(cmd,payload) || !fc.SendFrame(MsgType::V5_COPY,payload.data(),
                  (uint32_t)payload.size(),30000,connectionStop_,err)) {
                log_->Log(LogLevel::Warn,"SEMV: COPY send failed: "+err+" file="+compact_log::Quote(path));
                CancelConnection();return;
            }
            copied += op.length;
        } else {
            // At most 64 KiB of new content held in memory per operation.
            std::vector<uint8_t> bytes(op.length);
            if (sourceReader.ReadAt(op.destination,bytes.data(),op.length)!=op.length) {
                deferUnavailable("read literal failed");return;
            }
            V5Check cmd;cmd.path=path;cmd.dest=op.destination;cmd.length=op.length;
            if (!Sha256::HashBuffer(bytes.data(),bytes.size(),cmd.sha.data()) ||
                !Pack(cmd,payload) || !fc.SendFrame(MsgType::V5_CHECK,payload.data(),
                   (uint32_t)payload.size(),30000,connectionStop_,err)) {
                log_->Log(LogLevel::Warn,"SEMV: literal CHECK failed: "+err+" file="+compact_log::Quote(path));
                CancelConnection();return;
            }
            // The receiver responds BEFORE Client sends new data. On reconnect
            // it can reuse SHA-verified bytes already present in the stage.
            bool answered = false, need = false;
            auto ackDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(180);
            while (!answered && !stop_.load() && !connectionStop_.load()) {
                if(std::chrono::steady_clock::now()>=ackDeadline){log_->Log(LogLevel::Warn,"LONG_LITERAL_WAIT: peer live; waiting for NEED file="+compact_log::Quote(path));ackDeadline=std::chrono::steady_clock::now()+std::chrono::minutes(5);}
                MsgType type;std::vector<uint8_t> resp;
                if (!fc.RecvFrame(type,resp,60000,connectionStop_,err)) {
                    log_->Log(LogLevel::Warn,"SEMV: waiting literal ACK failed: "+err+" file="+compact_log::Quote(path));
                    CancelConnection(err=="peer closed"?client_health::ReconnectReason::PeerClosed:client_health::ReconnectReason::AckReceiveError);return;
                }
                if (type == MsgType::CLIENT_EXIT_FOR_COPY) {
                    // This nested receive loop owns the socket while waiting
                    // for V5_NEED. Preserve its ACK state until UI Stop cancels
                    // the transfer, or keep waiting if the UI rejects the job.
                    HandleExitForCopy(resp);
                    continue;
                } else if (type == MsgType::HEARTBEAT) {
                    std::string ignored;
                    if(!fc.SendFrame(MsgType::HEARTBEAT_ACK,nullptr,0,10000,connectionStop_,ignored)){CancelConnection();return;}
                } else if (type == MsgType::HEARTBEAT_ACK) {
                    continue;
                } else if (type == MsgType::V5_NEED) {
                    V5Need answer;
                    if (!Unpack(resp.data(),(uint32_t)resp.size(),answer) ||
                        answer.path != path || answer.dest != op.destination) {
                        log_->Log(LogLevel::Warn,"SEMV: incorrect NEED response file="+compact_log::Quote(path));
                        CancelConnection();return;
                    }
                    need=answer.need;answered=true;
                } else {
                    log_->Log(LogLevel::Warn,"SEMV: unexpected server frame during literal ACK file="+compact_log::Quote(path));
                    CancelConnection();return;
                }
            }
            if (!answered) return;
            literals += op.length;
            if (need) {
                V5Bytes chunk;chunk.path=path;chunk.dest=op.destination;
                chunk.data=std::move(bytes);
                if (!Pack(chunk,payload) || !fc.SendFrame(MsgType::V5_BYTES,payload.data(),
                       (uint32_t)payload.size(),60000,connectionStop_,err)) {
                    log_->Log(LogLevel::Warn,"SEMV: literal BYTES failed: "+err+" file="+compact_log::Quote(path));
                    CancelConnection();return;
                }
                resent += op.length;
            }
        }
    }
    uint8_t finalSha[32]; int64_t finalMtime=0;
    if (GetFileInstanceId(source) != currentId ||
        !sourceMeta.GetMtimeNs(finalMtime) || finalMtime!=mtime ||
        sourceMeta.Size()!=size || !ComputeFileSha256(sourceReader,finalSha) ||
        std::memcmp(finalSha,initialSha,32)!=0) {
        deferUnavailable("source changed during delta transfer");return;
    }
    if (retireIfDeleted()) return;
    FileDoneMsg done{};done.relPath=path;done.finalSize=size;
    std::memcpy(done.sha256,finalSha,32);
    if(sourceTimes_&&(!sourceMeta.GetSourceTimes(done.times)||!(done.times==beforeTimes))){
        deferUnavailable("source timestamps changed or unreadable");return;
    }
    if(!GuardTransferRoot())return;
    if (!MarshalCompletion(done,sourceTimes_,payload) || !fc.SendFrame(MsgType::V5_FINISH,payload.data(),
          (uint32_t)payload.size(),30000,connectionStop_,err)) {
        log_->Log(LogLevel::Warn,"SEMV: FINISH failed: "+err+" file="+compact_log::Quote(path));
        CancelConnection();return;
    }
    awaitingCommit_=path;
    commitDeadline_=CommitDeadline(size);
    awaitingUnchanged_ = false;
    awaitingSize_=size;
    std::memcpy(awaitingSha_,finalSha,32);
    if(perf::Enabled()) log_->Log(LogLevel::Info,"PERF awaiting commit " + compact_log::Quote(path) +
        " TotalBytes="+std::to_string(size)+
        " CopiedBytes="+std::to_string(copied)+
        " LiteralBytes="+std::to_string(literals)+
        " SentBytes="+std::to_string(resent));
}

} // namespace fsyn
