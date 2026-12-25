#include "pch.h"
#include "ServerEngine.h"
#include "Logger.h"
#include "ClientSession.h"
#include "SchedulerThread.h"
#include "Util.h"
#include "IocpAcceptLoop.h"
#include "PerfDiagnostics.h"
#include "ServerNetworkSampler.h"
#include "DiskSensor.h"
#include "DurabilityTelemetry.h"
#include "DurableWalGroupCommit.h"
#include "ServerLayoutBinding.h"
#include "ServerRetention.h"
#include "FileVersionStore.h"
#include "RetentionHistory.h"
#include "VerifiedUnchangedIndex.h"
#include <cstdlib>
#include "OfflineInventory.inl"

namespace fsyn {

ServerEngine::ServerEngine(const Config& cfg, IUiCallbacks* ui)
    : cfg_(cfg), ui_(ui), log_(std::make_unique<Logger>()) {
    filter_.Parse(cfg_.extFilterSpec);
    filter_.SetSkipLog(cfg_.skipLogFiles);
    sched_ = std::make_unique<Scheduler>(cfg_.sched);
}

ServerEngine::~ServerEngine() { Stop(); }

bool ServerEngine::Start() {
    if (running_.load()) return true;

    // Logger
    wchar_t exe[MAX_PATH] = { 0 };
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir(exe);
    size_t slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) dir.resize(slash);
    log_->Open(JoinPath(dir, L"server_conn.log"));
    if (ui_) log_->SetSink(LoggerSinkToUi, ui_);
    log_->Log(LogLevel::Info, "ServerEngine: starting");
    if (!filter_.SetFolderSpec(cfg_.folderFilterSpec)) {
        log_->Log(LogLevel::Error, "FILTER: invalid selected folder list");
        return false;
    }
    if (!filter_.SetExclusionSpecs(cfg_.excludedFolders, cfg_.excludedFiles)) {
        log_->Log(LogLevel::Error, "FILTER: invalid excluded folder or file names");
        return false;
    }
    log_->Log(LogLevel::Info, filter_.FolderSpec().empty() ? "FILTER: selected folders OFF" : "FILTER: selected folders ON");
    log_->Log(LogLevel::Info, filter_.ExcludedFolderSpec().empty() ? "FILTER: excluded folders OFF" : "FILTER: excluded folders ON");
    log_->Log(LogLevel::Info, filter_.ExcludedFileSpec().empty() ? "FILTER: excluded files OFF" : "FILTER: excluded files ON");
    log_->Log(LogLevel::Info, cfg_.skipLogFiles ? "FILTER: Skip .log ON" : "FILTER: Skip .log OFF");
    log_->Log(LogLevel::Info,"FILTER: folders Log/Logs and live client diagnostic logs excluded recursively (case-insensitive)");
    // Fail before binding TCP if an old/unsafe ServerRoot was selected. A user
    // must never see "listening" while every handshake is guaranteed to fail.
    std::string rootError;
    if (!server_layout_binding::detail::RootActivatedOrFresh(cfg_.serverRootUtf16,rootError)) {
        log_->Log(LogLevel::Error, "SERVERROOT_START_BLOCKED: "+rootError+
            "; configured root="+WideToUtf8(cfg_.serverRootUtf16));
        return false;
    }
    log_->Log(LogLevel::Info,"SERVERROOT_READY: "+WideToUtf8(cfg_.serverRootUtf16));
    if(cfg_.autoDeleteAfter7Days&&!cfg_.inventory)
        cfg_.inventory=std::make_shared<inventory::Coordinator>(cfg_.serverRootUtf16);
    const auto proofDir=std::filesystem::path(cfg_.serverRootUtf16)/L".fsync_state"/L"latest_content_v1";
    if(cfg_.autoDeleteAfter7Days || cfg_.noResyncDeleted || GetFileAttributesW(proofDir.c_str())!=INVALID_FILE_ATTRIBUTES) {
        // Keep a single writer/index instance shared by sweeper and sessions.
        deletionHistory_=std::make_shared<retention_history::History>(cfg_.serverRootUtf16);
        if(!deletionHistory_->Ready()) {
            log_->Log(LogLevel::Error,"RETENTION_HISTORY_START_BLOCKED: unreadable/unsafe history index; preserve metadata and inspect permissions");
            deletionHistory_.reset();return false;
        }
    }
    // Resolve once per Start, before any session is admitted. GUI options take
    // precedence over environment variables and never enable experimental USN cache.
    verificationOptions_=verification_benchmark::Resolve(cfg_.verificationOptionsFromDialog,
        cfg_.fastUnchangedEnabled,cfg_.comparisonLogEnabled,
        perf::EnvironmentOne("FILESYNC_DISABLE_FAST_UNCHANGED"),
        perf::EnvironmentOne("FILESYNC_PERF_METRICS"),
        perf::EnvironmentOne("FILESYNC_EXPERIMENTAL_VERIFIED_CACHE"));
    verifiedIndex_.reset();
    log_->Log(LogLevel::Info,std::string("VERIFY_MODE mode=")+
        verification_benchmark::Mode(verificationOptions_.fast)+
        " compare_log="+(verificationOptions_.stats?"ON":"OFF"));
    if(verificationOptions_.experimentalCache){
        verifiedIndex_=std::make_shared<fast_unchanged::VerifiedIndex>(cfg_.serverRootUtf16);
        if(!verifiedIndex_->Ready()){
            log_->Log(LogLevel::Warn,"VERIFIED_CACHE unavailable; using strict SHA256 batches");
            verifiedIndex_.reset();
        }else log_->Log(LogLevel::Info,"VERIFIED_CACHE experimental NTFS token mode");
    }
    if(cfg_.noResyncDeleted)log_->Log(LogLevel::Info,"RETENTION_NO_RESYNC enabled (known deleted generations only)");
    // Optional operational override. Restrict the value to prevent unbounded
    // worker-thread allocations; stress testing is still mandatory.
    char maxBuf[24]{};
    const DWORD length = GetEnvironmentVariableA("FILESYNC_MAX_CLIENTS", maxBuf, sizeof(maxBuf));
    if (!cfg_.limitsFromDialog && length > 0 && length < sizeof(maxBuf)) {
        char* end = nullptr;
        const unsigned long parsed = std::strtoul(maxBuf, &end, 10);
        if (end != maxBuf && *end == '\0' && parsed >= 128 && parsed <= 4096)
            cfg_.maxClients = static_cast<size_t>(parsed);
        else
            log_->Log(LogLevel::Warn, "Invalid FILESYNC_MAX_CLIENTS; using configured default");
    }
    log_->Log(LogLevel::Info, "Connection admission limit: " + std::to_string(cfg_.maxClients) +
        (cfg_.limitsFromDialog ? " (dialog setting)" : " (config / optional env override)"));
    // Receive-side shared budget; do NOT confuse it with a hard wire-rate QoS.
    char setting[32]{};
    DWORD n=GetEnvironmentVariableA("FILESYNC_ACTIVE_TRANSFERS",setting,sizeof(setting));
    if(!cfg_.limitsFromDialog && n>0 && n<sizeof(setting)) {
        char* end=nullptr; unsigned long v=std::strtoul(setting,&end,10);
        if(end!=setting && *end=='\0' && v>=1 && v<=64) cfg_.maxActiveTransfers=static_cast<unsigned>(v);
    }
    const auto uiMax=cfg_.adaptiveMaximumBytesPerSecond;
    // An explicit legacy global limit selects fixed mode for A/B regression.
    n=GetEnvironmentVariableA("FILESYNC_GLOBAL_MIBPS",setting,sizeof(setting));
    if(n>0 && n<sizeof(setting)) {
        char* end=nullptr; unsigned long v=std::strtoul(setting,&end,10);
        if(end!=setting && *end=='\0' && v>=1 && v<=50) {
            cfg_.inboundBytesPerSecond=uint64_t(v)*1024u*1024u;
            cfg_.adaptiveServerFlow=false;
        }
    }
    n=GetEnvironmentVariableA("FILESYNC_ADAPTIVE_MAX_MIBPS",setting,sizeof(setting));
    if(n>0 && n<sizeof(setting)) {
        char* end=nullptr; unsigned long v=std::strtoul(setting,&end,10);
        if(end!=setting && *end=='\0' && v>=2 && v<=150)
            cfg_.adaptiveMaximumBytesPerSecond=uint64_t(v)*1024u*1024u;
    }
    if(cfg_.autoDisk&&cfg_.limitsFromDialog){
        // The UI maximum remains a hard upper bound on the configured
        // pacing rate, including inherited legacy environment settings.
        cfg_.adaptiveMaximumBytesPerSecond=(std::min)(cfg_.adaptiveMaximumBytesPerSecond,uiMax);
        cfg_.inboundBytesPerSecond=(std::min)(cfg_.inboundBytesPerSecond,cfg_.adaptiveMaximumBytesPerSecond);
    }
    n=GetEnvironmentVariableA("FILESYNC_SPOOL_LIMIT_GIB",setting,sizeof(setting));
    if(n>0 && n<sizeof(setting)) {
        char* end=nullptr; unsigned long v=std::strtoul(setting,&end,10);
        if(end!=setting && *end=='\0' && v>=1 && v<=1024)
            cfg_.maxInventorySpoolBytes=uint64_t(v)*1024u*1024u*1024u;
    }
    transferControl_=std::make_shared<GlobalTransferControl>(
        cfg_.maxActiveTransfers,cfg_.inboundBytesPerSecond,cfg_.maxInventorySpoolBytes,
        cfg_.adaptiveServerFlow,cfg_.adaptiveMaximumBytesPerSecond,
        (verificationOptions_.fast||cfg_.autoDisk) ? cfg_.serverRootUtf16 : std::wstring{},cfg_.autoDisk);
    if(verificationOptions_.fast)
        log_->Log(LogLevel::Info,"FAST verification: independent probe and disk queues, initial disk limit="+
            std::to_string(transferControl_->VerificationLimit()));
    log_->Log(LogLevel::Info,"Global active-file limit="+
        std::to_string(cfg_.maxActiveTransfers)+" receive pacing="+
        std::to_string(cfg_.inboundBytesPerSecond)+" B/s initial (best effort), mode="+
        (cfg_.adaptiveServerFlow ? "adaptive" : "fixed")+
        " ceiling="+std::to_string(cfg_.adaptiveMaximumBytesPerSecond));

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        log_->Log(LogLevel::Error, "WSAStartup failed");
        return false;
    }

    listenSock_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listenSock_ == INVALID_SOCKET) {
        log_->LogWin32(LogLevel::Error, "socket()", WSAGetLastError());
        WSACleanup();
        return false;
    }

    BOOL reuse = TRUE;
    ::setsockopt(listenSock_, SOL_SOCKET, SO_REUSEADDR,
                 (const char*)&reuse, sizeof(reuse));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(cfg_.port);

    if (::bind(listenSock_, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
        log_->LogWin32(LogLevel::Error, "bind", WSAGetLastError());
        ::closesocket(listenSock_); listenSock_ = INVALID_SOCKET;
        WSACleanup();
        return false;
    }
    if (::listen(listenSock_, SOMAXCONN) == SOCKET_ERROR) {
        log_->LogWin32(LogLevel::Error, "listen", WSAGetLastError());
        ::closesocket(listenSock_); listenSock_ = INVALID_SOCKET;
        WSACleanup();
        return false;
    }

    stop_.store(false);
    running_.store(true);

    acceptThread_ = std::thread(&ServerEngine::AcceptThreadProc, this);
    if(cfg_.autoDisk || cfg_.adaptiveServerFlow || verificationOptions_.fast)
        flowMonitorThread_ = std::thread(&ServerEngine::FlowMonitorProc,this);

    schedThread_ = std::make_unique<SchedulerThread>(
        sched_.get(), [this](bool in) { OnSchedulerFlip(in); });
    schedThread_->Start();

    if(cfg_.inventory){
        cfg_.inventory->Sweep(cfg_.autoDeleteAfter7Days);
        try{inventoryThread_=std::thread([this]{
            try{cfg_.inventory->Run(stop_,*transferControl_);}
            catch(...){log_->Log(LogLevel::Warn,"Offline inventory unavailable");}
        });}catch(...){log_->Log(LogLevel::Warn,"Cannot start offline inventory");}
    }
    if(cfg_.autoDeleteAfter7Days) {
        log_->Log(LogLevel::Warn,"RETENTION_7D enabled: permanent local Data deletion; durable deletion history; no-resync optional");
        try { retentionThread_=std::thread(&ServerEngine::RetentionThreadProc,this); }
        catch(const std::exception& e) {
            if(cfg_.inventory)cfg_.inventory->Sweep(false);
            log_->Log(LogLevel::Error,std::string("RETENTION_7D worker failed to start: ")+e.what());
            Stop();return false;
        }
    }
    log_->Log(LogLevel::Info, "ServerEngine: listening on port " + std::to_string(cfg_.port));
    return true;
}

void ServerEngine::Stop() {
    if (!running_.load()) return;
    stop_.store(true);

    if (schedThread_) schedThread_->Stop();
    if (listenSock_ != INVALID_SOCKET) {
        ::shutdown(listenSock_, SD_BOTH);
        ::closesocket(listenSock_);
        listenSock_ = INVALID_SOCKET;
    }
    if (acceptThread_.joinable()) acceptThread_.join();
    if (flowMonitorThread_.joinable()) flowMonitorThread_.join();
    if (retentionThread_.joinable()) retentionThread_.join();
    if (inventoryThread_.joinable()) inventoryThread_.join();

    // Never block joining a session worker while holding sessionsMu_.
    std::vector<std::unique_ptr<ClientSession>> stopping;
    {
        std::lock_guard<std::mutex> g(sessionsMu_);
        stopping.swap(sessions_);
    }
    for(auto& s:stopping) s->Stop();
    stopping.clear();

    if(perf::Enabled()) {
        const auto d=durability::Read();
        log_->Log(LogLevel::Info,"PERF metadata_flush baseline_count="+
            std::to_string(d.baselineCount)+" baseline_us="+std::to_string(d.baselineUs)+
            " manifest_count="+std::to_string(d.manifestCount)+
            " manifest_us="+std::to_string(d.manifestUs));
        char v85[8]{};
        if(GetEnvironmentVariableA("FILESYNC_EXPERIMENTAL_LSM_WAL",v85,sizeof(v85))==1 &&
           v85[0]=='1') {
            const auto wal=DurableWalGroupCommit::Global().Stats();
            log_->Log(LogLevel::Info,"PERF v85_group_wal records="+
                std::to_string(wal.records)+" wal_flush_count="+
                std::to_string(wal.flushes)+" wal_flush_us="+
                std::to_string(wal.totalFlushUs)+" failed_batches="+
                std::to_string(wal.failedBatches));
        }
    }
    if(perf::Enabled() && transferControl_) {
        log_->Log(LogLevel::Info,"PERF server_pacing rate_bytes_per_sec="+
            std::to_string(transferControl_->BytesPerSecond())+
            " received_bytes="+std::to_string(transferControl_->ReceivedBytes())+
            " wait_us="+std::to_string(transferControl_->PaceWaitUs()));
    }
    WSACleanup();
    deletionHistory_.reset();
    verifiedIndex_.reset();
    log_->Log(LogLevel::Info, "ServerEngine: stopped");
    running_.store(false);
    log_->Close();
}

void ServerEngine::RetentionThreadProc() {
    const bool background=::SetThreadPriority(::GetCurrentThread(),THREAD_MODE_BACKGROUND_BEGIN)!=FALSE;
    if(!background) ::SetThreadPriority(::GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
    // First pass on Start; then one hour after each completed pass. Stop is
    // checked frequently, even during the idle interval. No overlapping scans.
    while(!stop_.load()) {
        try {
            if(cfg_.inventory)cfg_.inventory->Sweep(true);
            retention::Sweeper sweep(cfg_.serverRootUtf16,stop_,log_.get(),
                [this](const std::wstring& sourceRoot,const std::wstring& physical){
                    std::string id;
                    if(!FileVersionStore::ExistingPhysicalIdentity(cfg_.serverRootUtf16,sourceRoot,physical,id)) {
                        // Old or manually copied data may lack a reliable mapping.
                        // With blocking OFF retain the existing V8619 cleanup
                        // behavior; with blocking ON preserve unknown data.
                        return !cfg_.noResyncDeleted;
                    }
                    return deletionHistory_ && deletionHistory_->Remember(physical,id);
                },[this](const std::wstring& root,const std::wstring& path){
                    if(cfg_.inventory)cfg_.inventory->Deleted(root,path);
                    return true;
                },cfg_.inventory?retention::InventorySummary([this](const std::wstring& root,HANDLE h,uint64_t n){
                    cfg_.inventory->Offer(root,h,n);
                }):retention::InventorySummary{},[this]{return transferControl_->SweepPause();});
            const auto s=sweep.Run();
            log_->Log(LogLevel::Info,"RETENTION_7D sweep visited="+std::to_string(s.visited)+
                " deleted="+std::to_string(s.deleted)+" bytes="+std::to_string(s.bytes)+
                " busy="+std::to_string(s.busy)+" failed="+std::to_string(s.failed)+
                " skipped="+std::to_string(s.skipped));
            if(s.deleted && ui_) ui_->OnRetentionSweep();
        } catch(const std::exception& e) {
            log_->Log(LogLevel::Error,std::string("RETENTION_7D sweep aborted: ")+e.what());
            // Some files may have been removed before a filesystem exception.
            if(ui_) ui_->OnRetentionSweep();
        }
        if(cfg_.inventory)cfg_.inventory->Sweep(false);
        for(unsigned i=0;i<36000 && !stop_.load();++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if(background) ::SetThreadPriority(::GetCurrentThread(),THREAD_MODE_BACKGROUND_END);
}

void ServerEngine::FlowMonitorProc() {
    ServerNetworkSampler sampler;
    disk::Sensor sensor;
    if(cfg_.autoDisk)sensor.Init(cfg_.serverRootUtf16);
    uint64_t previous=0,tick=GetTickCount64();
    unsigned elapsed=0;
    while(!stop_.load()) {
        for(int i=0;i<10 && !stop_.load();++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if(stop_.load()) break;
        const auto now=GetTickCount64(),total=transferControl_->ReceivedBytes();
        if(cfg_.autoDisk)transferControl_->SampleDisk(sensor.Read(),(total-previous)*1000./
            (std::max)(1ull,now-tick)/disk::MiB);
        previous=total;tick=now;
        if(verificationOptions_.fast)transferControl_->TickVerification();
        if(!cfg_.adaptiveServerFlow)continue;
        const double external=sampler.MeasureOtherFraction(
            transferControl_->ReceivedBytes(),cfg_.adaptiveMaximumBytesPerSecond);
        transferControl_->UpdateAdaptive(external,sampler.LinkBudget());
        if(perf::Enabled() && ++elapsed%10==0) {
            log_->Log(LogLevel::Info,"PERF server_flow mode=adaptive effective_bytes_per_sec="+
                std::to_string(transferControl_->BytesPerSecond())+
                " external_fraction="+std::to_string(external)+
                " active="+std::to_string(transferControl_->Active())+
                " limit="+std::to_string(transferControl_->Limit())+
                " disk="+disk::Label(transferControl_->Status().mode)+
                " busy="+std::to_string(transferControl_->Status().sample.busy)+
                " peak_flush_us="+std::to_string(transferControl_->Status().flushUs));
        }
    }
}

void ServerEngine::AcceptThreadProc() {
    // Stage 1 only: IOCP handles accepts, existing ClientSession retains its
    // threads and synchronous framing. This flag is not a scale certification.
    char flag[8]{};
    if(GetEnvironmentVariableA("FILESYNC_EXPERIMENTAL_ACCEPTEX",flag,sizeof(flag))==1 && flag[0]=='1') {
        log_->Log(LogLevel::Warn,"Experimental IOCP/AcceptEx acceptor enabled; session I/O remains thread-per-client");
        IocpAcceptLoop acceptor;
        if(!acceptor.Run(listenSock_,stop_,[this](SOCKET client,const sockaddr_in& peer){
           AdmitSocket(client,peer);
        })) log_->Log(LogLevel::Error,"AcceptEx/IOCP accept loop failed or shutdown drain incomplete");
        return;
    }
    while (!stop_.load()) {
        fd_set rset; FD_ZERO(&rset); FD_SET(listenSock_, &rset);
        timeval tv{ 0, 500000 };
        int sr = ::select(0, &rset, nullptr, nullptr, &tv);
        if (sr == SOCKET_ERROR) {
            log_->LogWin32(LogLevel::Error, "select(accept)", WSAGetLastError());
            break;
        }
        if (sr == 0) continue;

        sockaddr_in peer{};
        int peerLen = sizeof(peer);
        SOCKET client = ::accept(listenSock_, (sockaddr*)&peer, &peerLen);
        if (client == INVALID_SOCKET) {
            if (stop_.load()) break;
            log_->LogWin32(LogLevel::Warn, "accept", WSAGetLastError());
            continue;
        }

        AdmitSocket(client,peer);
    }
}

void ServerEngine::AdmitSocket(SOCKET client,const sockaddr_in& peer) {
        if(!SetSocketNonBlocking(client,true)){::closesocket(client);return;}
        // Reap completed sessions before enforcing the active-connection limit.
        // Destruction joins worker threads; never join while holding sessionsMu_.
        std::vector<std::unique_ptr<ClientSession>> finished;
        {
            std::lock_guard<std::mutex> g(sessionsMu_);
            auto it = sessions_.begin();
            while (it != sessions_.end()) {
                if (!(*it)->IsAlive()) {
                    finished.push_back(std::move(*it));
                    it = sessions_.erase(it);
                } else ++it;
            }
        }
        if (!finished.empty() && ui_) ui_->OnClientListChanged();
        finished.clear();

        // Đếm session hiện có
        {
            std::lock_guard<std::mutex> g(sessionsMu_);
            if (sessions_.size() >= cfg_.maxClients) {
                log_->Log(LogLevel::Warn, "Too many clients, rejecting");
                ::closesocket(client);
                return;
            }
        }

        char ipBuf[64] = { 0 };
        inet_ntop(AF_INET, &peer.sin_addr, ipBuf, sizeof(ipBuf));

        ClientSession::Params p;
        p.sock = client;
        p.peerIp = ipBuf;
        p.serverRootUtf16 = cfg_.serverRootUtf16;
        p.expectedToken = cfg_.token;
        p.filter = filter_;
        p.transferControl = transferControl_;
        if(cfg_.inventory){
            p.tracker=cfg_.inventory;
            p.expired=std::make_shared<inventory::LiveDeletes>();
        }
        if(cfg_.inventory)p.inventoryConnection=[tracker=cfg_.inventory](const std::string& key,bool online){
            tracker->Connection(key,online);
        };
        p.hostKeyPolicy = cfg_.hostKeyPolicy;
        p.retentionEnabled = cfg_.autoDeleteAfter7Days;
        p.noResyncDeleted = cfg_.noResyncDeleted;
        p.deletionHistory = deletionHistory_;
        p.verifiedIndex = verifiedIndex_;
        p.fastUnchangedEnabled = verificationOptions_.fast;
        p.comparisonLogEnabled = verificationOptions_.stats;

        {
            std::lock_guard<std::mutex> g(sessionsMu_);
            p.latestOnlyRelay = cfg_.latestOnlyRelayPolicy && cfg_.latestOnlyRelayPolicy->IsEnabled(p.peerIp);
            auto session = std::make_unique<ClientSession>(std::move(p), ui_, log_.get());
            session->Start();
            sessions_.push_back(std::move(session));
        }
}

void ServerEngine::OnSessionDead(ClientSession* /*s*/) {
    // Cleanup is performed by the accept loop; never destroy a session
    // on its own worker thread or while holding sessionsMu_.
    if (ui_) ui_->OnClientListChanged();
}

void ServerEngine::OnSchedulerFlip(bool inWindow) {
    log_->Log(LogLevel::Info, inWindow
        ? "Scheduler: enter IN_WINDOW"
        : "Scheduler: enter OUT_OF_WINDOW");
    std::lock_guard<std::mutex> g(sessionsMu_);
    for (auto& s : sessions_) {
        if (s->IsAlive()) s->SetInWindow(inWindow);
    }
}

TransferProgress ServerEngine::GetProgress() const {
    TransferProgress total;
    std::lock_guard<std::mutex> g(sessionsMu_);
    for (const auto& session : sessions_) {
        if (session->IsAlive()) total.Accumulate(session->GetProgress());
    }
    return total;
}

std::vector<std::pair<std::string, std::string>> ServerEngine::ClientList() const {
    std::vector<std::pair<std::string, std::string>> out;
    std::lock_guard<std::mutex> g(sessionsMu_);
    for (const auto& s : sessions_) {
        if (s->IsAlive()) out.emplace_back(s->HostKey(), s->PeerIp());
    }
    return out;
}

} // namespace fsyn

namespace fsyn {
std::vector<ClientConnectionInfo> ServerEngine::ClientListDetails() const {
    std::vector<ClientConnectionInfo> out;
    std::lock_guard<std::mutex> g(sessionsMu_);
    for (const auto& session : sessions_) {
        if (session->IsAlive()) {
            auto info = session->ConnectionInfo();
            if (info.health.connected && !info.hostKey.empty() && !info.ip.empty()) out.push_back(std::move(info));
        }
    }
    return out;
}

void ServerEngine::ReconnectLatestOnlyRelayIp(const std::string& ip) {
    std::lock_guard<std::mutex> lock(sessionsMu_);
    const bool latestOnly = cfg_.latestOnlyRelayPolicy && cfg_.latestOnlyRelayPolicy->IsEnabled(ip);
    for (const auto& session : sessions_) {
        if (session->IsAlive() && session->PeerIp() == ip && session->UsesLatestOnlyRelay() != latestOnly)
            session->RequestReconnect();
    }
}

bool ServerEngine::RequestClientExitForCopy(const std::string& hostKey,const std::string& peerIp,
        const std::string& watchRoot,const exe_copy::Record& request,std::string& error) {
    error.clear();
    if(!running_.load()||stop_.load()) {
        error="SERVER_NOT_RUNNING: cannot request Client Exit";return false;
    }
    if(hostKey.empty()||peerIp.empty()||watchRoot.empty()||
       request.kind!=exe_copy::Kind::Request||!exe_copy::ValidRecord(request)) {
        error="EXIT_TARGET_OR_REQUEST_INVALID";return false;
    }
    std::lock_guard<std::mutex> lock(sessionsMu_);
    ClientSession* matched=nullptr;
    for(const auto& session:sessions_) {
        if(!session->IsAlive())continue;
        const auto current=session->ConnectionInfo();
        if(current.hostKey!=hostKey||current.ip!=peerIp||current.watchRoot!=watchRoot)continue;
        if(current.centralManaged) {
            error="CENTRAL_SERVICE_UPDATE_REQUIRED: use maintenance on the Client PC";
            return false;
        }
        if(matched) {
            error="EXIT_TARGET_AMBIGUOUS: more than one matching live session";return false;
        }
        matched=session.get();
    }
    if(!matched) {
        error="CLIENT_NOT_CONNECTED: no exact HostKey/IP/WatchRoot session";return false;
    }
    // Keep lifetime protected only for the bounded enqueue, never network I/O.
    return matched->EnqueueExitForCopy(request,error);
}
} // namespace fsyn
