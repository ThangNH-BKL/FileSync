#include "pch.h"
#include "ExitAuthorization.h"
#include "ClientSession.h"
#include "ReportTransport.h"
#include "Logger.h"
#include "CompactSyncLog.h"
#include "Callbacks.h"
#include "FrameCodec.h"
#include "Util.h"
#include "PathSanitizer.h"
#include "FileIo.h"
#include "Crypto.h"
#include "DeltaSync.h"
#include "ByteRangeDelta.h"
#include "V5Wire.h"
#include "FileVersionStore.h"
#include "StageFlushPolicy.h"
#include "ServerLayoutBinding.h"
#include "SourceMoves.h"
#include "LogFolderPolicy.h"
#include "ServerRetention.h"
#include "FastUnchangedFile.h"
#include "VerifiedUnchangedIndex.h"
#include "ExeCopyWin.h"
#include <aclapi.h>
#include <filesystem>
#include <algorithm>
#include <cstdlib>
#pragma comment(lib, "Advapi32.lib")

namespace fsyn {
namespace {
constexpr uint32_t kRecvTimeoutMs = 500;

// File creation preserves source spelling. For an existing name, only allow
// case changes on the same path. A DOS short-name alias is not that path.
bool MatchLeafSpelling(const std::wstring& full, bool allowRename, bool* renamed=nullptr) {
    WIN32_FIND_DATAW data{};
    const auto handle=FindFirstFileW(full.c_str(),&data);
    if (handle==INVALID_HANDLE_VALUE) return false;
    FindClose(handle);
    if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) return false;
    const auto wanted=std::filesystem::path(full).filename().wstring();
    if (wanted==data.cFileName) return true;
    if (!allowRename || CompareStringOrdinal(wanted.c_str(),-1,data.cFileName,-1,TRUE)!=CSTR_EQUAL) return false;
    const auto from=(std::filesystem::path(full).parent_path()/data.cFileName).wstring();
    if (!MoveFileExW(from.c_str(),full.c_str(),MOVEFILE_WRITE_THROUGH)) return false;
    if (renamed) *renamed=true;
    return MatchLeafSpelling(full,false);
}

struct LocalSecurityDescriptor {
    PSECURITY_DESCRIPTOR value = nullptr;
    ~LocalSecurityDescriptor() { if (value) LocalFree(value); }
    bool ReadDacl(const std::wstring& path, PACL& acl) {
        return GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                     nullptr, nullptr, &acl, nullptr, &value) == ERROR_SUCCESS;
    }
};

bool HasSameInheritedDacl(const std::wstring& stage, const std::wstring& destinationParent) {
    LocalSecurityDescriptor from, to, file;
    PACL sourceDacl = nullptr, destinationDacl = nullptr, fileDacl = nullptr;
    if (!from.ReadDacl(std::filesystem::path(stage).parent_path().wstring(), sourceDacl) ||
        !to.ReadDacl(destinationParent, destinationDacl) ||
        !file.ReadDacl(stage, fileDacl)) return false;
    if (!sourceDacl || !destinationDacl || !fileDacl ||
        sourceDacl->AclSize != destinationDacl->AclSize ||
        std::memcmp(sourceDacl, destinationDacl, sourceDacl->AclSize) != 0) return false;

    SECURITY_DESCRIPTOR_CONTROL control{};
    DWORD revision = 0;
    if (!GetSecurityDescriptorControl(file.value, &control, &revision) ||
        (control & SE_DACL_PROTECTED) || fileDacl->AceCount == 0) return false;
    for (DWORD i = 0; i < fileDacl->AceCount; ++i) {
        void* ace = nullptr;
        if (!GetAce(fileDacl, i, &ace) || !(static_cast<ACE_HEADER*>(ace)->AceFlags & INHERITED_ACE))
            return false;
    }
    return true;
}

// Copy bytes to an already-created single-link file. CopyFileW may copy the
// source security properties, so it cannot preserve a new file's inherited ACL.
bool CopyStageBytes(const std::wstring& source, HANDLE target) {
    FileIo reader;
    if (!reader.OpenForRead(source)) return false;
    const auto size = reader.Size();
    std::vector<uint8_t> buffer(128u * 1024u);
    for (uint64_t offset = 0; offset < size;) {
        const auto bytes = static_cast<DWORD>((std::min)(size-offset, uint64_t(buffer.size())));
        DWORD written = 0;
        if (reader.ReadAt(offset, buffer.data(), bytes) != bytes)return false;
        disk::Permit permit(bytes);
        if(!WriteFile(target, buffer.data(), bytes, &written, nullptr) || written != bytes) return false;
        offset += bytes;
    }
    disk::Permit commit;
    return FlushFileBuffers(target) != FALSE;
}

bool SeedTransferStage(const std::wstring& source, const std::wstring& stage, DWORD disposition) {
    UniqueHandle target(CreateFileW(stage.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, disposition,
                                   FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    return target && target.get() != INVALID_HANDLE_VALUE && exe_copy::PlainHandle(target.get()) &&
           SetEndOfFile(target.get()) && CopyStageBytes(source, target.get());
}

// Only used when a cross-directory rename can change the effective ACL.
// CREATE_NEW reserves a name without modifying an existing file. On error,
// delete the file through its original handle rather than an ambiguous path.
struct AdjacentPublication {
    std::wstring path;
    UniqueHandle file;
    bool committed = false;
    ~AdjacentPublication() {
        if (file && file.get() != INVALID_HANDLE_VALUE && !committed) {
            FILE_DISPOSITION_INFO remove{TRUE};
            SetFileInformationByHandle(file.get(), FileDispositionInfo, &remove, sizeof(remove));
        }
    }
    bool Prepare(const std::wstring& parent, const std::wstring& stage, const uint8_t expectedSha[32]) {
        exe_copy::Id id{};
        if (!exe_copy::Random(id)) return false;
        path = JoinPath(parent, L".fsync_publish_" + exe_copy::Hex(id.data(), id.size()) + L".tmp");
        file.reset(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE,
                              FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!file || file.get() == INVALID_HANDLE_VALUE || !CopyStageBytes(stage, file.get())) return false;
        FileBlockReader reader(path);
        uint8_t sha[32];
        return ComputeFileSha256(reader, sha) && std::memcmp(sha, expectedSha, sizeof(sha)) == 0;
    }
};
}

ClientSession::ClientSession(Params p, IUiCallbacks* ui, Logger* log)
    : params_(std::move(p)), ui_(ui), log_(log), peerIp_(params_.peerIp) {}

// All calls occur on the session thread or its heartbeat thread. The root
// is published by DoHandshake before heartbeat starts and never changes.
void ClientSession::LogSession(LogLevel level,const std::string& message) {
    log_->Log(level,compact_log::Context(peerIp_,clientWatchRoot_)+message);
}
void ClientSession::LogSessionWin32(LogLevel level,const std::string& message,DWORD error) {
    log_->LogWin32(level,compact_log::Context(peerIp_,clientWatchRoot_)+message,error);
}

ClientSession::~ClientSession() { Stop(); }

void ClientSession::Start() {
    thread_ = std::thread([this]{
        try {ThreadProc();}
        catch(const std::exception& e){LogSession(LogLevel::Error,std::string("session exception: ")+e.what());CancelSession();CloseSession();}
        catch(...){LogSession(LogLevel::Error,"session exception");CancelSession();CloseSession();}
    });
}

void ClientSession::CancelSession(){
    exitCopyReady_.store(false);
    stop_.store(true);
    std::lock_guard<std::mutex> g(socketMu_);
    if(params_.sock!=INVALID_SOCKET)::shutdown(params_.sock,SD_BOTH);
}
void ClientSession::Stop() {
    CancelSession();
    if (thread_.joinable()) thread_.join();
}

bool ClientSession::EnqueueExitForCopy(const exe_copy::Record& request,std::string& error) {
    error.clear();
    if(request.kind!=exe_copy::Kind::Request||!exe_copy::ValidRecord(request)) {
        error="EXIT_REQUEST_INVALID";return false;
    }
    std::lock_guard<std::mutex> lock(exitCopyMu_);
    if(!exitCopyReady_.load()||stop_.load()||dead_.load()) {
        error="CLIENT_SESSION_NOT_READY";return false;
    }
    const auto now=std::chrono::steady_clock::now();
    if(exitCopyOutstanding_&&now<exitCopyDeadline_) {
        if(exe_copy::Encode(exitCopyRequest_)==exe_copy::Encode(request))return true;
        error="EXIT_REQUEST_BUSY: another copy job is pending on this session";return false;
    }
    exitCopyRequest_=request;
    exitCopyDeadline_=now+std::chrono::milliseconds(exe_copy::RequestLifetimeMs);
    exitCopyPending_=true;exitCopyOutstanding_=true;
    return true;
}

bool ClientSession::SendPendingExitForCopy(FrameCodec& codec) {
    exe_copy::Record request{};
    bool expired=false;
    {
        std::lock_guard<std::mutex> lock(exitCopyMu_);
        if(!exitCopyPending_)return true;
        exitCopyPending_=false;
        expired=std::chrono::steady_clock::now()>=exitCopyDeadline_;
        if(expired)exitCopyOutstanding_=false;
        else request=exitCopyRequest_;
    }
    if(expired) {
        LogSession(LogLevel::Warn,"EXE_COPY Exit request expired before send; no Exit requested");
        return true;
    }
    exit_authorization::AuthorizedRequest wire{};
    if (!exit_authorization::Encode(request, params_.expectedToken, wire)) {
        LogSession(LogLevel::Warn, "EXE_COPY Exit request authorization failed");
        CancelSession();
        return false;
    }
    std::string error;
    if(!codec.SendFrame(MsgType::CLIENT_EXIT_FOR_COPY,wire.data(),static_cast<uint32_t>(wire.size()),5000,stop_,error)) {
        LogSession(LogLevel::Warn,"EXE_COPY Exit frame send failed: "+error);
        CancelSession();return false;
    }
    LogSession(LogLevel::Info,"EXE_COPY Exit frame sent; a clean-stop receipt is still required before copying");
    return true;
}

void ClientSession::SetInWindow(bool inWin) {
    bool prev = inWindow_.exchange(inWin);
    if (!prev && inWin) {
        // Vừa chuyển IN → session loop sẽ tự FlushPendingEvents() khi có dịp
        // (không gọi trực tiếp ở đây vì đây là thread của SchedulerThread)
    }
}

std::wstring ClientSession::FullPathOf(const std::string& relPathUtf8) const {
    return JoinPath(clientRoot_, Utf8ToWide(relPathUtf8));
}

void ClientSession::NotifyTreeUpdate(const std::string& relPath) {
    if (ui_) ui_->OnTreeUpdate(hostKey_ + "\\" + relPath);
}

void ClientSession::ReleaseSnapshotSpoolBudget() {
    if(snapshotSpoolReservedBytes_ && params_.transferControl)
        params_.transferControl->ReleaseSpool(snapshotSpoolReservedBytes_);
    snapshotSpoolReservedBytes_=0;
}

void ClientSession::ReleaseTransferSlot() {
    if(retentionLease_.owns_lock()) retentionLease_.unlock();
    if(activeTransferSlot_ && params_.transferControl) params_.transferControl->Leave(this);
    activeTransferSlot_=false;
    if(activeVerificationSlot_&&params_.transferControl){
        params_.transferControl->CancelVerification(this);
        params_.transferControl->CancelProbe(this);
    }
    activeVerificationSlot_=false;
}

void ClientSession::CloseSession() {
    const auto offlineSince = client_health::WallSeconds();
    if(perf::Enabled() && !hostKey_.empty()) {
        LogSession(LogLevel::Info,"PERF session_summary client="+hostKey_+
            " inventory_files="+std::to_string(perfInventoryFiles_)+
            " spool_read_us="+std::to_string(perfSpoolReadUs_)+
            " files_acked="+std::to_string(perfFileCompleted_)+
            " files_changed="+std::to_string(perfFileChanged_)+
            " logical_bytes="+std::to_string(perfFilePayloadBytes_)+
            " file_wall_us_sum="+std::to_string(perfFileWallUs_)+
            " resolve_us="+std::to_string(perfMetaResolveUs_)+
            " signature_us="+std::to_string(perfSignatureBuildUs_)+
            " stage_flush_us="+std::to_string(perfStageFlushUs_)+
            " stage_flush_count="+std::to_string(perfStageFlushCount_)+
            " final_sha_us="+std::to_string(perfFinalShaUs_)+
            " commit_us="+std::to_string(perfCommitUs_));
    }
    // Only a started, unfinished comparison can emit an incomplete summary.
    ReportComparison(publishedSyncState_,true,publishedFileInventoryComplete_);
    CancelSession();
    ResetClientReport();
    snapshotSpool_.Close(true);
    distinct_.Close();
    ReleaseSnapshotSpoolBudget();
    {std::lock_guard<std::mutex> socketGuard(socketMu_);
    if (params_.sock != INVALID_SOCKET) {
        ::closesocket(params_.sock);params_.sock = INVALID_SOCKET;
    }}
    if (v5_.stage) v5_.stage->Close();
    v5_.copyReader.reset();
    v5_.active = false;
    // Đóng mọi tmp file đang mở
    {
        std::lock_guard<std::mutex> g(syncMu_);
        for (auto& kv : syncState_) {
            if (kv.second.tmpFile) kv.second.tmpFile->Close();
        }
        syncState_.clear();
    }
    ReleaseTransferSlot();
    if(params_.transferControl){params_.transferControl->Cancel(this);params_.transferControl->CancelVerification(this);params_.transferControl->CancelProbe(this);}
    if(params_.inventoryConnection && !hostKey_.empty()){
        try{params_.inventoryConnection(hostKey_,false);}catch(...){}
    }
    sourceLease_.Release(); // only after all stage/report handles are closed
    if (!dead_.exchange(true) && ui_) {
        try {
            auto client = ConnectionInfo();
            if (client.health.connected)
                ui_->OnClientDisconnected({std::move(client), offlineSince});
            ui_->OnClientListChanged();
        } catch (...) { // A UI history failure cannot change session teardown.
        }
    }
}

void ClientSession::ThreadProc() {
    disk::Scope io(params_.transferControl?params_.transferControl->DiskGate():nullptr);
    std::string err;

    if (!DoHandshake()) {
        CloseSession();
        return;
    }
    exitCopyReady_.store(true);

    comparisonReport_.Begin(params_.comparisonLogEnabled,params_.fastUnchangedEnabled,
                            bool(params_.verifiedIndex),perf::Clock::now());
    FrameCodec fc(params_.sock,&sessionActivity_);
    std::atomic<bool> heartbeatDone{false};
    std::atomic<bool> heartbeatFailed{false};
    std::thread heartbeatThread([&]() {
        try {
        FrameCodec control(params_.sock,&sessionActivity_);
        while (!heartbeatDone.load() && !stop_.load()) {
            for (uint32_t i = 0; i < kHeartbeatIntervalMs / 100 && !heartbeatDone.load() && !stop_.load(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (heartbeatDone.load() || stop_.load()) break;
            // Active FILE_CHUNK / control traffic is itself proof of liveness.
            // Avoid competing with the data sender for the TCP frame lock.
            if (control.RecentlyActive(15000)) continue;
            std::string hbErr;
            if (!control.SendFrame(MsgType::HEARTBEAT, nullptr, 0, 5000, stop_, hbErr)) {
                LogSession(LogLevel::Warn, "session: heartbeat send fail " + hbErr);
                heartbeatFailed.store(true);
                CancelSession();
                break;
            }
        }
        }catch(...){heartbeatFailed.store(true);CancelSession();}
    });
    HeartbeatJoin heartbeatJoin(heartbeatThread,heartbeatDone,[this]{CancelSession();});
    sessionActivity_.ReadyToRead();

    while (!stop_.load()) {
        // Bound the dirty window by time as well as by bytes. A stalled
        // sender may not deliver another literal or FINISH for a long time.
        if(v5_.active&&v5_.window&&v5_.dirty&&GetTickCount64()-v5_.dirtySinceMs>=450){
            if(!FlushDeltaWindow()){FailV5("idle stage flush failed");break;}
        }
        if(params_.expired&&params_.expired->ready.load()){
            auto& box=*params_.expired;
            std::deque<std::wstring> batch;
            {
                std::lock_guard<std::mutex> lock(box.mu);
                if(box.overflow){distinct_.Invalidate();box.overflow=false;}
                while(!box.paths.empty()&&batch.size()<128){
                    batch.push_back(std::move(box.paths.front()));box.paths.pop_front();
                }
                box.ready=!box.paths.empty();
            }
            for(const auto& path:batch){
                if(path.size()<=clientRoot_.size()+1)continue;
                // Do not invalidate a replacement already committed after the sweep.
                if(GetFileAttributesW(path.c_str())!=INVALID_FILE_ATTRIBUTES)continue;
                auto rel=path.substr(clientRoot_.size()+1);
                InvalidateParents(path);
                distinct_.Expired(WideToUtf8(rel),0);
                std::wstring logical;uint32_t n=0;
                if(retention_history::NumberedSource(rel,logical,n))
                    distinct_.Expired(WideToUtf8(logical),n);
            }
            PublishProgress();
        }
        if(!SendPendingExitForCopy(fc))break;
        if (params_.hostKeyPolicy && params_.hostKeyPolicy->IsPaused(HostKey())) {
            LogSession(LogLevel::Info,"session: paused HostKey="+HostKey());
            break; // orderly session teardown; preserve committed data
        }
        auto now = std::chrono::steady_clock::now();

        if (heartbeatFailed.load()) break;
        PublishQueueStats();
        if(reportRequested_ && now>=reportDeadline_) {
            LogSession(LogLevel::Warn,"CLIENT_REPORT timeout; report skipped for this session");
            ResetClientReport();reportFinished_=true;
        }
        if(!verifyBatch_.empty()&&verifyHashes_.empty()&&now>=verifyDeadline_){
            StatusNote("VERIFY_TIMEOUT","RETRYING","No verification reply in 60 seconds");
            LogSession(LogLevel::Warn, "VERIFY_BATCH timeout; reconnect for a fresh inventory");
            CancelSession();
            break;
        }

        // Finish accepted work even if the schedule closes, just like an
        // in-flight transfer. While queued, continue consuming watcher events.
        if(!verifyHashes_.empty())TryFinishVerification();
        if(stop_.load())break;
        waitingTransfer_=waitingProbe_=waitingMetadata_=false;
        // Flush pending nếu đã vào window
        if (inWindow_.load()) {
            FlushPendingEvents();
            ApplyDirectoryChanges();
            TryStartNextFile(); // Also wakes deferred files after cooldown.
            MaybeRequestClientReport();
        }else if(!activeVerificationSlot_&&params_.transferControl){
            params_.transferControl->CancelVerification(this);
            params_.transferControl->CancelProbe(this);
        }

        // Wake the next FIFO waiter on release, without shortening a frame
        // read timeout. Check the socket first so heartbeats and newer events
        // keep flowing even when a slow disk holds all permits.
        if((waitingTransfer_ || waitingProbe_ || !verifyHashes_.empty()) && params_.transferControl &&
           !sessionActivity_.ReceiveIdleExpired(SessionActivity::NowMs(),kHeartbeatTimeoutMs)){
            fd_set input; FD_ZERO(&input); FD_SET(params_.sock,&input);
            timeval zero{};
            if(::select(0,&input,nullptr,nullptr,&zero)==0){
                if(waitingTransfer_&&params_.transferControl->WaitForSlot(this))continue;
                const auto before=perf::Clock::now();
                if(params_.transferControl->WaitForVerification(this,waitingMetadata_ || !verifyHashes_.empty())){
                    if(waitingProbe_)probeWaitUs_+=perf::Us(before,perf::Clock::now());
                    continue;
                }
            }
        }
        // Recv frame
        MsgType type;
        std::vector<uint8_t> payload;
        if (fc.RecvFrame(type, payload, kRecvTimeoutMs, stop_, err)) {
            if ((type==MsgType::V5_BYTES || type==MsgType::FILE_CHUNK || type==MsgType::CLIENT_REPORT_DATA) &&
                params_.transferControl &&
                !params_.transferControl->PaceReceived(payload.size(),stop_)) break;
            if(params_.hostKeyPolicy && params_.hostKeyPolicy->IsPaused(HostKey())) break;
            HandleFrame(type, payload);
            sessionActivity_.ReadyToRead();
            if (fatalSession_.load()) break;
        } else {
            if (err == "recv timeout") {
                if (sessionActivity_.ReceiveIdleExpired(SessionActivity::NowMs(),kHeartbeatTimeoutMs)) {
                    StatusNote("HEARTBEAT_TIMEOUT","RETRYING","No incoming traffic for 60 seconds");
                    LogSession(LogLevel::Warn, "heartbeat timeout: no RX while ready; rx_age_ms="+std::to_string(sessionActivity_.RxAge())+" tx_age_ms="+std::to_string(sessionActivity_.TxAge()));
                    break;
                }
                continue;
            }
            if (err == "stopped") break;
            if(!stop_.load())StatusNote("CONNECTION_LOST","OFFLINE",err);
            LogSession(LogLevel::Warn, "recv failed: " + err + (transferQueue_.Active() ? " file="+compact_log::Quote(transferQueue_.Active()->path) : std::string{}));
            break;
        }
    }

    heartbeatJoin.Finish();
    // Quiet normal disconnect: the Clients UI still updates presence. WARN/ERR
    // above remains visible for timeouts and failures.
    CloseSession();
}

// Diagnostic reports never call Prepare: receiving an offline report cannot
// create a binding, a server storage folder, a transfer, or an online row.
void ClientSession::PostNote(SourceNote n) noexcept {
    if(!ui_)return;
    try{
        n.ip=peerIp_;
        n.when=client_health::WallSeconds();
        if(n.watchRoot.empty())return;
        const auto watch=Utf8ToWide(n.watchRoot);
        std::wstring relative;
        if(WideToUtf8(watch)!=n.watchRoot || !server_data_layout::DataRelative(peerIp_,watch,relative))return;
        if(n.hostKey.empty()){
            const auto& root=params_.serverRootUtf16;
            const auto proposed=server_layout_binding::SourceBindingName(relative);
            const auto file=server_layout_binding::BindingPath(root,peerIp_,proposed);
            const auto matches=[&](const std::wstring& f){
                std::wstring physical,source;
                return server_layout_binding::Read(f,physical,source)&&
                    server_layout_binding::EqualPath(source,watch)&&
                    server_layout_binding::EqualPath(physical,relative);
            };
            if(!proposed.empty() && server_layout_binding::IsSafeExistingParent(file,root)){
                if(matches(file))n.hostKey=peerIp_+"\\"+proposed;
                else {
                    // Legacy bindings may predate src_<digest>. Match only the
                    // exact logical root and peer, never a parent or a sibling.
                    std::error_code ec;
                    const auto dir=std::filesystem::path(file).parent_path();
                    std::filesystem::directory_iterator it(dir,ec),end;
                    size_t seen=0;
                    for(;it!=end&&!ec&&seen++<source_host::kMaxBindingsPerIp;it.increment(ec)){
                        const auto& f=it->path();
                        if(f.extension()!=L".binding")continue;
                        auto key=peerIp_+"\\"+WideToUtf8(f.stem().wstring());
                        if(HostKeyPolicy::Valid(key)&&matches(f.wstring())){
                            if(!n.hostKey.empty()){n.hostKey.clear();break;}
                            n.hostKey=std::move(key);
                        }
                    }
                }
            }
        }
        ui_->OnSourceNote(n);
    }catch(...){/* optional diagnostics cannot abort a transfer */}
}
void ClientSession::StatusNote(const char* code,const char* action,const std::string& detail,DWORD e) noexcept {
    if(!ui_||clientWatchRoot_.empty())return;
    try{
        SourceNote n;
        n.hostKey=hostKey_;n.watchRoot=clientWatchRoot_;n.code=code;n.detail=detail;n.action=action;n.error=e;
        n.confirmedInventory=(n.code=="HEALTHY");
        PostNote(std::move(n));
    }catch(...){}
}
bool ClientSession::DoHandshake() {
    FrameCodec fc(params_.sock,&sessionActivity_);
    MsgType type;
    std::vector<uint8_t> payload;
    std::string err;

    if (!fc.RecvFrame(type, payload, 10000, stop_, err)) return false;
    if(type==MsgType::NOTE_OPEN){
        SourceNote n;
        if(diagnostic::Receive(fc,payload,params_.expectedToken,stop_,n))PostNote(std::move(n));
        return false;
    }
    if (type != MsgType::HELLO) {
        SendError(ErrorCode::Proto, "expected HELLO");
        return false;
    }

    HelloMsg hello;
    if (!Unmarshal(payload.data(), (uint32_t)payload.size(), hello)) {
        SendError(ErrorCode::Proto, "bad HELLO");
        return false;
    }

    if (!ConstantTimeEquals(hello.token, params_.expectedToken)) {
        SendError(ErrorCode::Auth, "invalid token");
        LogSession(LogLevel::Warn, "auth failed");
        return false;
    }
    // This socket's WatchRoot is only a diagnostic candidate until bound.
    const auto rejected=[&](const char* code,const char* action,const std::string& reason){
        SourceNote n;n.watchRoot=hello.watchRoot;n.code=code;n.action=action;n.detail=reason;
        PostNote(std::move(n));
    };

    // Authenticate the actual TCP peer and select the source by full WatchRoot.
    if (params_.filter.HasExclusions() && hello.ip != kNamedExclusionsCapability) {
        rejected("CLIENT_VERSION","BLOCKED","Client does not support folder exclusions");
        SendError(ErrorCode::Proto, "Update FileClient to use the Server's folder and file exclusions");
        return false;
    }
    // HELLO.exeFolder is legacy advisory information, never a storage identity.
    const std::string ipFolder = peerIp_;
    const auto watchRoot=Utf8ToWide(hello.watchRoot);
    if(WideToUtf8(watchRoot)!=hello.watchRoot) {
        SendError(ErrorCode::Path,"invalid UTF-8 WatchRoot");return false;
    }
    if(log_folder::ExcludedDirectory(hello.watchRoot)) {
        rejected("FILTER","BLOCKED","Source root is excluded");
        SendError(ErrorCode::Path,"FILTER: WatchRoot is inside excluded Log/Logs folder");
        return false;
    }
    std::wstring physicalRoot, metadataRoot, boundWatchRoot;
    std::string bindingError, bindingName;
    if(!server_layout_binding::Prepare(params_.serverRootUtf16,ipFolder,hello.exeFolder,
              watchRoot,physicalRoot,metadataRoot,bindingError,&bindingName,&boundWatchRoot)) {
        SendError(ErrorCode::Path, "LAYOUT: "+bindingError);
        rejected(bindingError.find("overlapping")!=std::string::npos?"OVERLAP":"LAYOUT","BLOCKED",bindingError);
        LogSession(LogLevel::Error,"LAYOUT refuse ip="+ipFolder+" root="+
            compact_log::Quote(hello.watchRoot)+": "+bindingError);
        return false;
    }
    const std::string key = ipFolder + "\\" + bindingName;
    // Preserve old policy keys for existing bindings; new sources are independent.
    if(params_.hostKeyPolicy && params_.hostKeyPolicy->IsPaused(key)) {
        rejected("SERVER_PAUSED","PAUSED","Paused by Server operator");
        SendError(ErrorCode::Io,"HostKey paused by Server operator");
        return false;
    }
    // No concurrent sessions writing the same source, including case aliases.
    bool leaseAcquired=false;
    for(unsigned attempt=0;attempt<10&&!stop_.load();++attempt){
        if(sourceLease_.TryAcquire(key)){leaseAcquired=true;break;}
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if(!leaseAcquired) {
        rejected("HOST_BUSY","RETRYING","Another session owns this source");
        SendError(ErrorCode::Io,"HostKey already has an active session; retry");
        return false;
    }
    {
        std::lock_guard<std::mutex> g(metaMu_);
        hostKey_ = key;
        clientWatchRoot_ = WideToUtf8(boundWatchRoot);
        centralManaged_ = hello.exeFolder == kManagedSourceMarker;
        clientRoot_ = std::move(physicalRoot);
        metadataRoot_ = std::move(metadataRoot);
    }
    if(params_.inventoryConnection){
        try{params_.inventoryConnection(key,true);
            if(params_.tracker)params_.tracker->Attach(key,clientRoot_,params_.expired);
        }catch(...){}
    }
    LogSession(LogLevel::Info,"LAYOUT accepted HostKey="+key+
        " dest="+compact_log::Quote(WideToUtf8(clientRoot_)));
    if (params_.latestOnlyRelay) LogSession(LogLevel::Info, "SYNC: keep latest only for relay IP");
    if (!server_layout_binding::IsSafeExistingParent(clientRoot_,params_.serverRootUtf16) ||
        !FileIo::EnsureParentDir(JoinPath(clientRoot_, L"dummy")) ||
        !server_layout_binding::IsSafeExistingParent(clientRoot_,params_.serverRootUtf16)) {
        StatusNote("DESTINATION","BLOCKED","Cannot create server destination",GetLastError());
        SendError(ErrorCode::Io, "cannot create client root");
        LogSessionWin32(LogLevel::Error, "session: ensure client root", GetLastError());
        return false;
    }

    // Inventory is staged on disk, never accumulated as 100M RAM entries.
    // The file is session-scoped; on crash, reconnect sends a new inventory.
    static std::atomic<uint64_t> spoolSequence{0};
    std::wstring spoolName=L"session_"+std::to_wstring(GetCurrentProcessId())+
        L"_"+std::to_wstring(GetTickCount64())+L"_"+
        std::to_wstring(++spoolSequence)+L".tmp";
    std::filesystem::path root(params_.serverRootUtf16);
    std::filesystem::path spoolDir=root/L".fsync_state"/L"inventory_spool"/
        Utf8ToWide(ipFolder)/Utf8ToWide(bindingName);
    if(!snapshotSpool_.Open(spoolDir/spoolName)) {
        StatusNote("INVENTORY_IO","BLOCKED","Cannot open server inventory spool");
        SendError(ErrorCode::Io,"cannot create disk inventory spool");
        return false;
    }
    distinct_.Open(spoolDir/spoolName);
    // .fsync_state is private from the first snapshot.
    const std::wstring privateDir=(root/L".fsync_state").wstring();
    DWORD attrs=GetFileAttributesW(privateDir.c_str());
    if(attrs!=INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_HIDDEN))
        SetFileAttributesW(privateDir.c_str(),attrs|FILE_ATTRIBUTE_HIDDEN);

    HelloAckMsg ack;
    ack.ok = 1;
    sourceTimes_=hello.hostname.rfind(kTimeOffer,0)==0;
    supportsProof_=hello.hostname.rfind(std::string(kLocationOffer)+"|VP2|",0)==0 ||
                   hello.hostname.rfind(std::string(kTimeOffer)+"|VP2|",0)==0;
    ack.sourceTimes=sourceTimes_;
    ack.sourceLocation=hello.hostname.rfind(kLocationOffer,0)==0;
    ack.moveHistory=ack.sourceLocation&&supportsProof_;
    if(!sourceTimes_)LogSession(LogLevel::Warn,"Legacy Client: no original timestamps supplied");
    ack.skipLogFiles = params_.filter.SkipLog() ? 1 : 0;
    ack.extensionSpec=params_.filter.Spec();
    ack.folderSpec=params_.filter.FolderSpec();
    ack.excludedFolders=params_.filter.ExcludedFolderSpec();
    ack.excludedFiles=params_.filter.ExcludedFileSpec();
    ack.serverTimeMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();

    std::vector<uint8_t> out;
    if (!Marshal(ack, out)) return false;
    if (!fc.SendFrame(MsgType::HELLO_ACK, out.data(), (uint32_t)out.size(),
                      5000, stop_, err)) return false;

    if(ack.sourceLocation){
        bool deferredHistory=false;
        for(;;){
            if(!fc.RecvFrame(type,payload,10000,stop_,err,4121)||type!=MsgType::SOURCE_LOCATION)return false;
            if(!ack.moveHistory||payload.size()<26||payload[24]!='\t')break;
            const std::string record(payload.begin(),payload.end());
            std::string display,change,stamp;
            const uint8_t saved=moves::Observe(params_.serverRootUtf16,key,clientWatchRoot_,
                record.substr(25),display,change,&stamp,record.substr(0,24))?1:0;
            if(!saved)deferredHistory=true;
            if(saved&&!change.empty())log_->LogFolderChange(stamp,change);
            if(!fc.SendFrame(MsgType::SOURCE_LOCATION,&saved,1,5000,stop_,err))return false;
        }
        const std::string actual(payload.begin(),payload.end());
        std::string display,change,changeStamp;
        if(!moves::Valid(actual)){
            LogSession(LogLevel::Warn,"Invalid reported location. Inventory not started.");
            return false;
        }else{
            if(deferredHistory||!moves::Observe(params_.serverRootUtf16,key,clientWatchRoot_,actual,display,change,&changeStamp)){
                LogSession(LogLevel::Warn,"Cannot persist source path history");
                if(actual!=clientWatchRoot_)display=actual;
            }
            if(!change.empty())log_->LogFolderChange(changeStamp,change);
            std::lock_guard<std::mutex> guard(metaMu_);
            relocatedRoot_=std::move(display);
        }
    }
    {std::lock_guard<std::mutex> lock(progressMu_);publishedHealth_.connected=true;publishedHealth_.connectedMs=client_health::NowMs();}
    // Healthy reconnection is not a file change; avoid an INFO log on each
    // reconnect when every file is already identical.
    if (ui_) ui_->OnClientListChanged();
    return true;
}

void ClientSession::ObserveHeartbeat(const std::vector<uint8_t>& payload,bool allowReport){
    // Authenticated session only. Malformed/unknown optional telemetry is
    // ignored, not a sync error; empty legacy heartbeats remain supported.
    std::lock_guard<std::mutex> lock(progressMu_);
    if(payload.empty()||(allowReport&&publishedHealth_.Accept(payload.data(),payload.size(),client_health::NowMs())))
        publishedHealth_.heartbeatWallSeconds=client_health::WallSeconds();
}
void ClientSession::HandleFrame(MsgType type, const std::vector<uint8_t>& payload) {
    switch (type) {
        case MsgType::HEARTBEAT: {
            ObserveHeartbeat(payload,true);
            FrameCodec fc(params_.sock,&sessionActivity_);
            std::string err;
            if(!fc.SendFrame(MsgType::HEARTBEAT_ACK, nullptr, 0, 10000, stop_, err))CancelSession();
            break;
        }
        case MsgType::HEARTBEAT_ACK:
            ObserveHeartbeat(payload,false);
            break;
        case MsgType::CLIENT_REPORT_DATA:
        case MsgType::CLIENT_REPORT_END: HandleClientReport(type,payload); break;
        case MsgType::VERIFY_BATCH_HASHES: HandleVerifyBatch(payload); break;
        case MsgType::TREE_SNAPSHOT:  HandleTreeSnapshot(payload); break;
        case MsgType::DIR_TIMES:      HandleDirTimes(payload); break;
        case MsgType::TREE_END:       HandleTreeEnd(payload); break;
        case MsgType::SOURCE_STATUS:  HandleSourceStatus(payload); break;
        case MsgType::FILE_EVENT:     HandleFileEvent(payload); break;
        case MsgType::BLOCK_HASHES:   HandleBlockHashes(payload); break;
        case MsgType::FILE_CHUNK:     HandleFileChunk(payload); break;
        case MsgType::FILE_DONE:      HandleFileDone(payload); break;
        case MsgType::FILE_DEFERRED:  HandleFileDeferred(payload); break;
        case MsgType::SOURCE_MISSING_NOTICE:
            // Advisory only. Without a generation it cannot invalidate an offer or a recreated file.
            break;
        case MsgType::V5_BEGIN:      HandleV5Begin(payload); break;
        case MsgType::V5_COPY:       HandleV5Copy(payload); break;
        case MsgType::V5_CHECK:      HandleV5Check(payload); break;
        case MsgType::V5_BYTES:      HandleV5Bytes(payload); break;
        case MsgType::V5_FINISH:     HandleV5Finish(payload); break;
        case MsgType::V5_UNCHANGED:  HandleV5Unchanged(payload); break;
        default: break;
    }
}

// Reports are isolated from user Data, version history and retention.
// Fixed filename under the authenticated mirrored metadata root; no remote path.
void ClientSession::ResetClientReport() {
    if(reportHandle_!=INVALID_HANDLE_VALUE){CloseHandle(reportHandle_);reportHandle_=INVALID_HANDLE_VALUE;}
    if(!reportStage_.empty()) {DeleteFileW(reportStage_.c_str());reportStage_.clear();}
    reportHash_.reset();reportBytes_=0;reportFailed_=false;reportRequested_=false;
    if(reportSlot_&&params_.transferControl)params_.transferControl->LeaveReport();
    reportSlot_=false;
}
void ClientSession::MaybeRequestClientReport() {
    const auto now=std::chrono::steady_clock::now();
    if(stop_.load() || fatalSession_.load() || now<reportNext_ || !client_report::Ready(publishedSyncState_==HostSyncState::Done,
       inWindow_.load(),reportRequested_,reportFinished_))return;
    if(params_.transferControl&&!params_.transferControl->TryEnterReport())return;
    reportSlot_=true;
    FrameCodec fc(params_.sock,&sessionActivity_);std::string err;
    if(!fc.SendFrame(MsgType::CLIENT_REPORT_REQUEST,nullptr,0,5000,stop_,err)){
        ResetClientReport();reportFinished_=true;return;
    }
    reportRequested_=true;
    reportDeadline_=now+std::chrono::seconds(client_report::kIdleTimeoutSeconds);
}
void ClientSession::HandleClientReport(MsgType type,const std::vector<uint8_t>& payload) {
    if(!reportRequested_)return; // late/unsolicited report never writes to disk
    const auto ack=[&](bool ok){
        FrameCodec fc(params_.sock,&sessionActivity_);std::string err;const uint8_t status=ok?1:0;
        fc.SendFrame(MsgType::CLIENT_REPORT_ACK,&status,1,5000,stop_,err);
    };
    if(type==MsgType::CLIENT_REPORT_DATA){
        if(!client_report::CanAppend(reportBytes_,payload.size())){
            ResetClientReport();reportFinished_=true;ack(false);return;
        }
        if(reportBytes_==0){
            static std::atomic<uint64_t> sequence{0};
            reportDestination_=JoinPath(metadataRoot_,L"client_conn.completed.log");
            const auto stage=JoinPath(metadataRoot_,L"client_report_"+std::to_wstring(GetCurrentProcessId())+
                L"_"+std::to_wstring(GetTickCount64())+L"_"+std::to_wstring(++sequence)+L".tmp");
            if(!server_layout_binding::IsSafeExistingParent(reportDestination_,params_.serverRootUtf16)||
               !FileIo::EnsureParentDir(reportDestination_)||
               !server_layout_binding::IsSafeExistingParent(stage,params_.serverRootUtf16))reportFailed_=true;
            if(!reportFailed_){
                reportHandle_=CreateFileW(stage.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
                    FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
                if(reportHandle_==INVALID_HANDLE_VALUE)reportFailed_=true;
                else {reportStage_=stage;reportHash_=std::make_unique<Sha256>();
                    if(!reportHash_->IsValid())reportFailed_=true;}
            }
        }
        reportBytes_+=payload.size();
        if(!reportFailed_){
            DWORD written=0;const auto n=static_cast<DWORD>(payload.size());
            if(!WriteFile(reportHandle_,payload.data(),n,&written,nullptr)||written!=n||
               !reportHash_->Update(payload.data(),payload.size()))reportFailed_=true;
        }
        return;
    }
    if(payload.empty()&&reportBytes_==0){ // local watcher/retry queue not yet drained
        ResetClientReport();reportNext_=std::chrono::steady_clock::now()+
            std::chrono::seconds(client_report::kRetrySeconds);return;
    }
    // If a new event arrived before this report, finish the new data first.
    if(publishedSyncState_!=HostSyncState::Done && !reportFailed_ && payload.size()==32) {
        ResetClientReport();reportNext_=std::chrono::steady_clock::now()+
            std::chrono::seconds(client_report::kRetrySeconds);return;
    }
    bool ok=false;uint8_t digest[32]{};
    const auto bytes=reportBytes_;
    if(!reportFailed_&&bytes>0&&payload.size()==32&&reportHash_&&
       reportHash_->Final(digest)&&std::memcmp(digest,payload.data(),32)==0&&
       FlushFileBuffers(reportHandle_)){
        CloseHandle(reportHandle_);reportHandle_=INVALID_HANDLE_VALUE;
        if(server_layout_binding::IsSafeExistingParent(reportDestination_,params_.serverRootUtf16)&&
           server_layout_binding::IsSafeExistingParent(reportStage_,params_.serverRootUtf16)){
            const DWORD attr=GetFileAttributesW(reportDestination_.c_str());
            const DWORD error=attr==INVALID_FILE_ATTRIBUTES?GetLastError():0;
            if((attr!=INVALID_FILE_ATTRIBUTES&&!(attr&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)))||
               (attr==INVALID_FILE_ATTRIBUTES&&(error==ERROR_FILE_NOT_FOUND||error==ERROR_PATH_NOT_FOUND)))
                ok=MoveFileExW(reportStage_.c_str(),reportDestination_.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=0;
        }
    }
    if(ok)reportStage_.clear();
    ResetClientReport();reportFinished_=true;
    LogSession(ok?LogLevel::Info:LogLevel::Warn,ok?"CLIENT_REPORT saved bytes="+std::to_string(bytes)+" digest=SHA256_OK":
        "CLIENT_REPORT unavailable or failed; existing report preserved");
    ack(ok);
}

void ClientSession::PublishQueueStats(){
    const auto now=std::chrono::steady_clock::now();
    if(now<nextQueueStats_)return;
    nextQueueStats_=now+std::chrono::seconds(1);
    const auto stats=transferQueue_.GetStats(now);
    QueueInfo info;info.known=true;info.pending=stats.pending+snapshotSpoolRemaining_+snapshotCandidates_.size()+verifyBatch_.size();
    info.deferred=stats.deferred;info.oldestSeconds=stats.oldestSeconds;info.retries=retryCount_;
    if((snapshotSpoolRemaining_||!snapshotCandidates_.empty()||!verifyBatch_.empty())&&inventoryQueuedAt_!=std::chrono::steady_clock::time_point{})
        info.oldestSeconds=(std::max)(info.oldestSeconds,static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(now-inventoryQueuedAt_).count()));
    {std::lock_guard<std::mutex> g(pendingMu_);info.pending+=pendingEvents_.size();}
    {std::lock_guard<std::mutex> g(progressMu_);publishedQueue_=info;}
    if(info.oldestSeconds>=1800&&now>=nextLongWarning_){
        nextLongWarning_=now+std::chrono::minutes(5);
        LogSession(LogLevel::Warn,"LONG_WAIT pending="+std::to_string(info.pending)+" deferred="+std::to_string(info.deferred)+" oldest_s="+std::to_string(info.oldestSeconds)+" retries="+std::to_string(info.retries));
    }
}
void ClientSession::PublishProgress() {
    progressCounters_.pending = static_cast<uint64_t>(transferQueue_.PendingCount()) +
        snapshotSpoolRemaining_ + snapshotCandidates_.size() + verifyBatch_.size();
    progressCounters_.active = transferQueue_.Active() ? 1u : 0u;
    bool buffered = false;
    {
        std::lock_guard<std::mutex> lock(pendingMu_);
        buffered = !pendingEvents_.empty() || pendingOverflow_;
    }
    const auto state = ClassifyHostSync(snapshotComplete_, snapshotSpoolFinished_,
        progressCounters_.pending != 0 || progressCounters_.active != 0 ||
        buffered || uiDrainingEvents_ || !clientDeletions_.empty() || !sourceReady_ ||
        directories_.PendingWork(), progressCounters_.failed != 0 || uiRejectedEvent_ || directories_.Failed());
    const bool inventoryComplete = snapshotComplete_ && sourceReady_ && !directories_.PendingWork() &&
        !directories_.Failed() && clientDeletions_.empty() && !buffered && !uiDrainingEvents_;
    {
        std::lock_guard<std::mutex> guard(progressMu_);
        publishedProgress_ = progressCounters_;
        // Only publish the new denominator after the entire inventory has arrived.
        publishedFiles_ = snapshotComplete_ ? distinct_.Snapshot(inventoryComplete)
                                            : HostFileProgress::Loading();
        publishedSyncState_ = state;
        publishedFileInventoryComplete_ = inventoryComplete;
    }
    if(!distinct_.Healthy()&&!countWarning_){
        countWarning_=true;
        LogSession(LogLevel::Warn,"Unique file counts unavailable. Sync continues; next full inventory rebuilds counters.");
    }
    ReportComparison(state, false, inventoryComplete);
    if(state!=HostSyncState::Done)clearedNote_=false;
    else if(inventoryComplete&&!clearedNote_){
        clearedNote_=true;
        StatusNote("HEALTHY","RECOVERED","Inventory and pending work complete");
    }
}

void ClientSession::ReportComparison(HostSyncState state,bool closing,bool inventoryComplete) {
    if(!params_.comparisonLogEnabled)return;
    const auto line=comparisonReport_.Maybe(state,closing,inventoryComplete,progressCounters_,
        {fastVerified_,fastCacheHits_,fastFallback_,fastBatches_,fastWallUs_},perf::Clock::now());
    if(!line.empty()){
        LogSession(LogLevel::Info,line+(params_.fastUnchangedEnabled?
            " probe_wait_us="+std::to_string(probeWaitUs_)+" metadata_us="+std::to_string(metadataUs_)+" remote_us="+std::to_string(remoteUs_)+
            " disk_wait_us="+std::to_string(diskWaitUs_)+" disk_verify_us="+std::to_string(diskReadUs_)+
            " disk_limit="+std::to_string(params_.transferControl?params_.transferControl->VerificationLimit():1):""));
    }
}

void ClientSession::HandleTreeSnapshot(const std::vector<uint8_t>& payload) {
    if(inventoryQueuedAt_==std::chrono::steady_clock::time_point{})inventoryQueuedAt_=std::chrono::steady_clock::now();
    std::vector<TreeEntry> entries;
    if(!Unmarshal(payload.data(),static_cast<uint32_t>(payload.size()),entries)) {
        SendError(ErrorCode::Proto,"invalid TREE_SNAPSHOT");
        CancelSession();
        return;
    }
    if(snapshotComplete_) {
        SendError(ErrorCode::Proto,"snapshot after TREE_END");
        CancelSession();
        return;
    }
    if(snapshotSpoolReservedBytes_ > 32ull*1024*1024*1024 - payload.size() ||
       (params_.transferControl && !params_.transferControl->ReserveSpool(payload.size()))) {
        SendError(ErrorCode::Io,"inventory disk-spool quota exhausted");
        CancelSession();
        return;
    }
    snapshotSpoolReservedBytes_+=payload.size();
    if(perf::Enabled()) {
        if(!perfSnapshotSeen_) {perfSnapshotStart_=perf::Clock::now();perfSnapshotSeen_=true;}
        ++perfInventoryFrames_;
    }
    const auto beforeAppend=perf::Clock::now();
    for(const auto& e:entries) {
        if(!params_.filter.Accept(e.relPath)) continue;
        std::wstring full;
        if(!PathSanitizer::Validate(clientRoot_,e.relPath,full) ||
           !IsValidFileInstanceId(e.instanceId)) {
            SendError(ErrorCode::Path,"invalid snapshot entry");
            CancelSession();
            return;
        }
        DiskSnapshotSpool::Entry item{e.relPath,e.instanceId,e.size,e.mtimeNs};
        bool appended;
        {disk::Permit permit(static_cast<uint32_t>(item.path.size()+64));appended=snapshotSpool_.Append(item);}
        if(!appended) {
            LogSession(LogLevel::Error,"snapshot spool write failed (disk full?)");
            SendError(ErrorCode::Io,"snapshot spool write failed");
            CancelSession();
            return;
        }
        distinct_.Discover(e.relPath,e.instanceId);
        ++snapshotSpoolRemaining_;
        if(perf::Enabled()) ++perfInventoryFiles_;
    }
    if(perf::Enabled()) perfSpoolWriteUs_+=perf::Us(beforeAppend,perf::Clock::now());
    PublishProgress();
}

bool ClientSession::LoadSnapshotBatch() {
    using namespace fast_unchanged;
    if(!verifyBatch_.empty())return false;
    const auto metadataStart=perf::Clock::now();
    if(snapshotCandidates_.empty()&&!snapshotSpoolFinished_){
        std::vector<DiskSnapshotSpool::Entry> entries;
        bool end=false;
        const auto beforeRead=perf::Clock::now();
        if(!snapshotSpool_.ReadBatch(500,entries,end)||snapshotSpoolRemaining_<entries.size()){
            LogSession(LogLevel::Error,"snapshot spool read / CRC / count error");
            CancelSession();return false;
        }
        if(perf::Enabled())perfSpoolReadUs_+=perf::Us(beforeRead,perf::Clock::now());
        snapshotSpoolRemaining_-=entries.size();
        for(const auto& item:entries)snapshotCandidates_.push_back({item.path,item.size,item.mtime,item.instance});
        // Order only the newly loaded page, never an unbounded inventory.
        if(params_.fastUnchangedEnabled && params_.latestOnlyRelay)
            std::stable_sort(snapshotCandidates_.begin(),snapshotCandidates_.end(),
                [](const auto& a,const auto& b){return a.mtimeNs>b.mtimeNs;});
        if(end){snapshotSpoolFinished_=true;snapshotSpool_.Close(true);ReleaseSnapshotSpoolBudget();}
    }
    uint64_t bytes=0;size_t wireBytes=4;
    while(!snapshotCandidates_.empty()){
        const auto& item=snapshotCandidates_.front();
        // A newer watcher event already queued takes precedence over stale inventory.
        const auto deleted = deletedGenerations_.find(item.relPath);
        if(!params_.filter.Accept(item.relPath)||transferQueue_.HasPending(item.relPath)||
           (deleted != deletedGenerations_.end() && deleted->second == item.instanceId)){
            snapshotCandidates_.pop_front();continue;
        }
        std::wstring full;WIN32_FILE_ATTRIBUTE_DATA attrs{};
        const bool candidate=params_.fastUnchangedEnabled&&Fits(0,0,4,item.size,item.relPath.size())&&
            PathSanitizer::Validate(clientRoot_,item.relPath,full)&&
            server_layout_binding::IsSafeExistingParent(full,params_.serverRootUtf16)&&
            GetFileAttributesExW(full.c_str(),GetFileExInfoStandard,&attrs)&&
            !(attrs.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))&&
            (!sourceTimes_ || MatchLeafSpelling(full,false)) &&
            ((uint64_t(attrs.nFileSizeHigh)<<32)|attrs.nFileSizeLow)==item.size;
        // Avoid hashing new/missing/obviously different-sized files twice.
        if(!candidate){
            fileInstances_[item.relPath]=item.instanceId;
            transferQueue_.Enqueue(item.relPath,item.size,item.mtimeNs,{},inventoryQueuedAt_==std::chrono::steady_clock::time_point{}?std::chrono::steady_clock::now():inventoryQueuedAt_);
            snapshotCandidates_.pop_front();continue;
        }
        if(!Fits(verifyBatch_.size(),bytes,wireBytes,item.size,item.relPath.size()) ||
           batchBudget_.Full(verifyBatch_.size(),bytes,item.size,transferQueue_.HasEligible()))break;
        verifyPaths_.push_back(std::move(full));
        bytes+=item.size;wireBytes+=item.relPath.size()+60;
        verifyBatch_.push_back(item);snapshotCandidates_.pop_front();
    }
    // Return the local metadata permit before sending anything over TCP.
    if(params_.transferControl)params_.transferControl->CancelVerification(this);
    metadataUs_+=perf::Us(metadataStart,perf::Clock::now());
    if(!verifyBatch_.empty()){
        batchTicket_=distinct_.Ticket();
        std::vector<uint8_t> payload;std::string error;FrameCodec fc(params_.sock,&sessionActivity_);
        if(!Marshal(verifyBatch_,payload)||payload.size()>kMaxRequestBytes||
           !fc.SendFrame(MsgType::VERIFY_BATCH_REQUEST,payload.data(),static_cast<uint32_t>(payload.size()),10000,stop_,error)){
            LogSession(LogLevel::Warn,"VERIFY_BATCH request failed: "+error);CancelSession();return false;
        }
        verifyStarted_=std::chrono::steady_clock::now();
        verifyDeadline_=verifyStarted_+std::chrono::seconds(60);
    }
    PublishProgress();return true;
}

void ClientSession::HandleVerifyBatch(const std::vector<uint8_t>& payload){
    using namespace fast_unchanged;
    if(!verifyHashes_.empty() || transferQueue_.Active() || verifyPaths_.size()!=verifyBatch_.size() ||
       !Decode(payload,verifyBatch_.size(),verifyHashes_,sourceTimes_)){
        LogSession(LogLevel::Warn,"VERIFY_BATCH invalid hashes");CancelSession();return;
    }
    hashesReceived_=perf::Clock::now();
    TryFinishVerification();
}

void ClientSession::TryFinishVerification(){
    using namespace fast_unchanged;
    if(verifyHashes_.empty())return;
    if(params_.transferControl && !params_.transferControl->TryEnterVerification(this))return;
    const auto diskStart=perf::Clock::now();
    const auto remoteUs=perf::Us(verifyStarted_,hashesReceived_);
    diskWaitUs_+=perf::Us(hashesReceived_,diskStart);
    remoteUs_+=remoteUs;
    const auto& hashes=verifyHashes_;
    const auto deadline=diskStart+std::chrono::seconds(8);
    uint64_t readBytes=0;
    size_t readCount=0;
    std::vector<uint8_t> ack(verifyBatch_.size(),0);
    std::vector<uint32_t> physical(ack.size());
    std::vector<std::pair<std::wstring,std::string>> evidence;
    uint64_t matched=0,cacheHits=0,fallback=0,verifiedBytes=0;
    for(size_t i=0;i<verifyBatch_.size();++i){
        if(stop_.load())return;
        if(params_.hostKeyPolicy&&params_.hostKeyPolicy->IsPaused(HostKey())){
            CancelSession();return;
        }
        const auto& item=verifyBatch_[i];
        // Never let a sampled snapshot overwrite a pending newer event.
        if(transferQueue_.HasPending(item.relPath))continue;
        bool same=false,hit=false;
        if(hashes[i].available && std::chrono::steady_clock::now()<deadline){
            // Only the sanitized path string is reused. The actual destination
            // must always be reopened, checked for aliases and hashed under a
            // write/delete-denying lease. Relay mode has no version manifest.
            const auto& full=verifyPaths_[i];
            VersionPlan plan;
            const bool resolved=params_.latestOnlyRelay ||
                (ResolveDestination(full,item.instanceId,plan)&&plan.destinationExisted&&
                 !plan.legacyAdoption&&(!sourceTimes_||!plan.index)&&!plan.base.empty()&&
                 _wcsicmp(plan.base.c_str(),plan.destination.c_str())==0);
            if(resolved){
                if(params_.latestOnlyRelay)plan.destination=full;
                ReadLease file;
                if(file.Open(plan.destination)&&file.Size()==item.size&&
                   (!sourceTimes_||file.Times()==hashes[i].times)){
                    std::string token,after;std::wstring key;
                    if(params_.verifiedIndex&&file.Token(token))key=EvidenceKey(plan.destination,item.instanceId,token,hashes[i]);
                    if(!key.empty()&&params_.verifiedIndex->Known(key,item.instanceId)&&file.Token(after)&&after==token&&file.StillAtPath()){
                        same=true;hit=true;
                    }else{
                        const auto actual=file.Hash(stop_,deadline);
                        ++readCount;
                        if(actual.available)readBytes+=item.size;
                        same=SameDigest(hashes[i],actual);
                        if(same&&!key.empty()&&file.Token(after)&&after==token&&file.StillAtPath())
                            evidence.emplace_back(key,item.instanceId);
                    }
                    if(same){
                        physical[i]=plan.index;
                        // Preserve prior retention semantics. A verification cache is not a deletion tombstone.
                        if(!RememberVerified(plan.destination,item.instanceId,item.size,hashes[i].sha.data()))return;
                        // The physical file was checked; UI gets the same tree update as ordinary Unchanged.
                        NotifyTreeUpdate(WideToUtf8(plan.destination.substr(clientRoot_.size()+1)));
                    }
                }
            }
        }
        if(same){ack[i]=1;++matched;verifiedBytes+=item.size;if(hit)++cacheHits;}
        else{
            fileInstances_[item.relPath]=item.instanceId;
            transferQueue_.Enqueue(item.relPath,item.size,item.mtimeNs,{},inventoryQueuedAt_==std::chrono::steady_clock::time_point{}?std::chrono::steady_clock::now():inventoryQueuedAt_);++fallback;
        }
    }
    const auto diskUs=perf::Us(diskStart,perf::Clock::now());
    diskReadUs_+=diskUs;
    batchBudget_.Observe(remoteUs,diskUs);
    if(params_.transferControl){
        params_.transferControl->CancelVerification(this);
        if(readCount)params_.transferControl->ObserveVerification(diskUs,readBytes,readCount);
    }
    // Optional cache writes are bounded, grouped, and cannot suppress a failed verification.
    if(params_.verifiedIndex&&!evidence.empty()&&!params_.verifiedIndex->RememberBatch(evidence)){
        if(!verifiedCacheWarned_){LogSession(LogLevel::Warn,"VERIFIED_CACHE write failed; strict SHA256 fallback");verifiedCacheWarned_=true;}
    }
    FrameCodec fc(params_.sock,&sessionActivity_);std::string error;
    if(!fc.SendFrame(MsgType::VERIFY_BATCH_ACK,ack.data(),static_cast<uint32_t>(ack.size()),10000,stop_,error)){
        LogSession(LogLevel::Warn,"VERIFY_BATCH ACK failed: "+error);CancelSession();return;
    }
    // Snapshot accounting only; no FILE_COMMITTED or Client event WAL ACK is fabricated.
    for(size_t i=0;i<ack.size();++i)if(ack[i])
        distinct_.VerifiedAt(verifyBatch_[i].relPath,verifyBatch_[i].instanceId,batchTicket_,false,physical[i]);
    progressCounters_.completed+=matched;progressCounters_.unchanged+=matched;
    fastVerified_+=matched;fastCacheHits_+=cacheHits;fastFallback_+=fallback;++fastBatches_;
    const auto batchUs=perf::Us(verifyStarted_,perf::Clock::now());fastWallUs_+=batchUs;
    if(perf::Enabled()){
        perfFileCompleted_+=matched;perfFilePayloadBytes_+=verifiedBytes;perfFileWallUs_+=batchUs;
        if(fastBatches_%100==0)LogSession(LogLevel::Info,"PERF VERIFY_BATCH batches="+std::to_string(fastBatches_)+
            " unchanged="+std::to_string(fastVerified_)+" cache_hits="+std::to_string(fastCacheHits_)+
            " fallback="+std::to_string(fastFallback_)+" wall_us="+std::to_string(fastWallUs_));
    }
    verifyHashes_.clear();verifyPaths_.clear();verifyBatch_.clear();
    ReleaseTransferSlot();PublishProgress();TryStartNextFile();
}

void ClientSession::HandleSourceStatus(const std::vector<uint8_t>& payload) {
    if (!snapshotComplete_ || payload.size() != 1 || payload[0] > 1) {
        LogSession(LogLevel::Warn, "Invalid SOURCE_STATUS");
        CancelSession();
        return;
    }
    sourceReady_ = payload[0] == 1;
    PublishProgress();
}

void ClientSession::HandleDirTimes(const std::vector<uint8_t>& payload) {
    if (!sourceTimes_) return;
    DirTimesMsg msg;
    if (!Unmarshal(payload.data(), static_cast<uint32_t>(payload.size()), msg)) {
        LogSession(LogLevel::Error, "Invalid DIR_TIMES");
        CancelSession();
        return;
    }
    if (snapshotComplete_) sourceReady_ = false;
    for (const auto& entry : msg.entries) {
        const auto rel = PathSanitizer::NormalizeSeparators(entry.relPath);
        std::wstring full;
        if (!rel.empty() && (rel.back() == '\\' || !PathSanitizer::Validate(clientRoot_,rel,full))) {
            uiRejectedEvent_ = true;
            LogSession(LogLevel::Error,"Rejected directory " + compact_log::Quote(rel));
            continue;
        }
        if (!params_.filter.AcceptDirectory(rel,false)) continue;
        // Never lowercase the spelling used for CreateDirectoryW.
        directories_.Record(rel,entry.times,params_.filter.AcceptDirectory(rel));
    }
    if (snapshotComplete_) PublishProgress();
}

void ClientSession::InvalidateParents(const std::wstring& full) {
    if (!sourceTimes_ || full.size() <= clientRoot_.size()) return;
    const auto relative = WideToUtf8(full.substr(clientRoot_.size()+1));
    directories_.Mark(directory_sync::Parent(relative));
}

void ClientSession::ApplyDirectoryChanges() {
    if (!sourceTimes_ || !snapshotComplete_ || !inWindow_.load() || stop_.load()) return;
    // Finalize metadata after a file or a verification batch releases its handles.
    if (transferQueue_.Active() || !verifyBatch_.empty()) return;
    const auto now = std::chrono::steady_clock::now();
    if (directories_.Failed() && now >= retryDirectories_) directories_.Retry();
    if (!directories_.PendingWork()) return;
    // Short work slices keep the socket responsive on deep trees. Any later
    // creation, publication, archive or expiry requeues its parent chain.
    directories_.Drain(256,[&](const std::string& relative, SourceFileTimes times) {
        std::wstring full = clientRoot_;
        const auto& root = params_.serverRootUtf16;
        if (!stop_.load() && inWindow_.load() &&
            (relative.empty() || PathSanitizer::Validate(clientRoot_,relative,full)) &&
            server_layout_binding::IsSafeExistingParent(full,root) &&
            FileIo::EnsureParentDir(JoinPath(full,L"_")) &&
            server_layout_binding::IsSafeExistingParent(full,root) &&
            (relative.empty() || MatchLeafSpelling(full,true)) &&
            retention::SetDirectoryTimes(full,times)) return true;
        const auto error = GetLastError();
        LogSession(LogLevel::Error,"DIR_TIMES create/verify failed " + compact_log::Quote(relative) +
            " win32=" + std::to_string(error));
        return false;
    });
    if (directories_.Failed() && now >= retryDirectories_) retryDirectories_ = now + std::chrono::seconds(10);
    PublishProgress();
}

void ClientSession::HandleTreeEnd(const std::vector<uint8_t>& payload) {
    if (snapshotComplete_ || (!payload.empty() && (payload.size() != 1 || payload[0] != 1))) {
        CancelSession();
        return;
    }
    if (payload.empty()) {
        LogSession(LogLevel::Warn, "Client update required to confirm inventory completion");
    }
    if(!snapshotSpool_.Finish()) {
        LogSession(LogLevel::Error,"snapshot spool flush/open failed");
        CancelSession();
        return;
    }
    snapshotComplete_ = true;
    if(perf::Enabled()) {
        const auto now=perf::Clock::now();
        LogSession(LogLevel::Info,"PERF server_inventory client="+hostKey_+
            " files="+std::to_string(perfInventoryFiles_)+
            " frames="+std::to_string(perfInventoryFrames_)+
            " spool_write_us="+std::to_string(perfSpoolWriteUs_)+
            " receive_wall_us="+std::to_string(perfSnapshotSeen_ ?
                 perf::Us(perfSnapshotStart_,now) : 0));
    }
    PublishProgress();
    // Snapshot entries are candidates, not changed files. Logging their
    // count on every reconnect creates noise even if all files are identical.
    TryStartNextFile();
}

void ClientSession::HandleFileEvent(const std::vector<uint8_t>& payload) {
    FileEventMsg ev;
    if (!Unmarshal(payload.data(), (uint32_t)payload.size(), ev)) {
        uiRejectedEvent_=true; PublishProgress(); return;
    }

    if (!log_folder::NormalizeEvent(ev, params_.filter.SkipLog())) return;
    // Camera software may rename a temporary file to *.bin on completion.
    // Filter the final path, not the old source name of a rename event.
    const std::string targetRel =
        (ev.action == FileAction::Renamed && !ev.newRelPath.empty())
        ? ev.newRelPath : ev.relPath;
    if (!params_.filter.Accept(targetRel)) return;

    std::wstring full;
    if (!PathSanitizer::Validate(clientRoot_, ev.relPath, full)) {
        uiRejectedEvent_=true; PublishProgress();
        SendError(ErrorCode::Path, "bad relPath: " + ev.relPath);
        return;
    }

    // Renamed files retain the final extension and destination path.
    if (ev.action == FileAction::Renamed) {
        std::wstring fullNew;
        if (!PathSanitizer::Validate(clientRoot_, targetRel, fullNew)) {
            uiRejectedEvent_=true; PublishProgress();
            SendError(ErrorCode::Path, "bad newRelPath");
            return;
        }
        full = fullNew;
    }

    sourceReady_ = false;
    if (ev.action == FileAction::Deleted) {
        if (!retention_history::ValidIdentity(ev.instanceId) || clientDeletions_.size() >= 10000) {
            CancelSession();
            return;
        }
        distinct_.Erase(ev.relPath,ev.instanceId);
        clientDeletions_.push_back(std::move(ev));
        PublishProgress();
        TryStartNextFile();
        return;
    }
    // Invalidate immediately, even for events held by the scheduler.
    // Index and transfer queue are intentionally independent.
    const auto retired=deletedGenerations_.find(targetRel);
    if(IsValidFileInstanceId(ev.instanceId) &&
       (retired==deletedGenerations_.end()||retired->second!=ev.instanceId)){
        if(ev.action==FileAction::Renamed)distinct_.Erase(ev.relPath,ev.instanceId);
        distinct_.Dirty(targetRel,ev.instanceId);
    }
    // The Tree View will be updated only after FILE_DONE is verified/committed.
    if (!inWindow_.load()) {
        {
            std::lock_guard<std::mutex> g(pendingMu_);
            if (!pendingOverflow_) {
                if (pendingEvents_.size() >= 10000) {
                    // Reconnect requests a complete inventory when the schedule opens.
                    // Clearing is safe only because we force that reconciliation.
                    pendingOverflow_ = true;
                    pendingEvents_.clear();
                    LogSession(LogLevel::Warn,
                        "Scheduled event buffer overflow; full resnapshot required on reconnect");
                } else {
                    pendingEvents_.push_back(ev);
                }
            }
        } // release pendingMu_ before publishing
        PublishProgress();
        return;
    }

    ScheduleSyncIfNeeded(targetRel, ev.size, ev.mtimeNs, ev.instanceId);
}

void ClientSession::ScheduleSyncIfNeeded(const std::string& relPathUtf8,
                                         uint64_t clientSize, int64_t mtimeNs,
                                         const std::string& instanceId) {
    if(!params_.filter.Accept(relPathUtf8)) return;
    const auto deleted = deletedGenerations_.find(relPathUtf8);
    if (deleted != deletedGenerations_.end() && deleted->second == instanceId) return;
    if (!IsValidFileInstanceId(instanceId)) {
        LogSession(LogLevel::Warn, "versioning: missing/invalid file identity: " + relPathUtf8);
        uiRejectedEvent_=true; PublishProgress();
        return; // Do not risk overwriting another generation.
    }
    fileInstances_[relPathUtf8] = instanceId;
    // All queue changes occur on the session thread. Deduplicate watcher
    // updates; an update to the active file is queued for a second pass.
    transferQueue_.Enqueue(relPathUtf8, clientSize, mtimeNs,{},SequentialTransferQueue::Clock::now(),params_.fastUnchangedEnabled);
    if (snapshotComplete_) PublishProgress();
    TryStartNextFile();
}

bool ClientSession::ProcessClientDeletion() {
    const auto& event = clientDeletions_.front();
    if (!params_.noResyncDeleted && !params_.latestOnlyRelay) {
        std::shared_lock<std::shared_mutex> retentionLock;
        if (params_.retentionEnabled) {
            retentionLock = std::shared_lock<std::shared_mutex>(
                retention::TransferGates::ForIp(params_.peerIp), std::try_to_lock);
            if (!retentionLock.owns_lock()) return false;
        }
        std::wstring logical, archived;
        if (!PathSanitizer::Validate(clientRoot_, event.relPath, logical) ||
            !FileVersionStore::ArchiveDeletedGeneration(params_.serverRootUtf16, clientRoot_, logical,
                event.instanceId, metadataRoot_, archived)) {
            LogSession(LogLevel::Warn, "CLIENT_DL archive unavailable " + compact_log::Quote(event.relPath));
            CancelSession();
            return false;
        }
        if (!archived.empty()) {
            InvalidateParents(archived);
            LogSession(LogLevel::Info, "CLIENT_DL " + compact_log::Quote(WideToUtf8(archived)));
            if (ui_) ui_->OnRetentionSweep();
            NotifyTreeUpdate(WideToUtf8(archived.substr(clientRoot_.size()+1)));
        }
    }
    deletedGenerations_[event.relPath] = event.instanceId;
    const auto queued = fileInstances_.find(event.relPath);
    if (queued != fileInstances_.end() && queued->second == event.instanceId) {
        if (transferQueue_.HasPending(event.relPath))
            ++progressCounters_.skipped;
        transferQueue_.RemovePending(event.relPath);
        fileInstances_.erase(queued);
        retryDelays_.Succeeded(event.relPath);
    }
    FrameCodec codec(params_.sock, &sessionActivity_);
    std::vector<uint8_t> message;
    std::string error;
    if (!Marshal(event, message) || !codec.SendFrame(MsgType::CLIENT_DELETE_ACK, message.data(),
            static_cast<uint32_t>(message.size()), 10000, stop_, error)) {
        CancelSession();
        return false;
    }
    clientDeletions_.pop_front();
    PublishProgress();
    return true;
}

void ClientSession::TryStartNextFile() {
    for(unsigned skippedBatch=0;skippedBatch<64;++skippedBatch) {
    if(!inWindow_.load()&&!activeVerificationSlot_&&params_.transferControl){
        params_.transferControl->CancelProbe(this);
        params_.transferControl->CancelVerification(this);
    }
    if (!snapshotComplete_ || !inWindow_.load() || stop_.load() ||
        params_.sock == INVALID_SOCKET || transferQueue_.Active() || !verifyBatch_.empty() || reportRequested_) return;
    if (!clientDeletions_.empty() && !ProcessClientDeletion()) return;
    const bool normalReady=transferQueue_.HasEligible();
    // Bounded preference: resume the inventory after 64 eligible changes.
    if(!(normalSinceInventory_<64 && transferQueue_.HasReadyChange()) &&
       (!preferNormalAfterInventory_||!normalReady)&&
       (transferQueue_.PendingCount()<500||
        ((!normalReady||normalSinceInventory_>=64)&&transferQueue_.PendingCount()<10000))&&
       (!snapshotSpoolFinished_||!snapshotCandidates_.empty())){
        // A separate global verification lane protects HDD and leaves transfer slots free.
        if(params_.transferControl){
            const bool keepTicket=!normalReady || normalSinceInventory_>=64;
            if(keepTicket)params_.transferControl->Cancel(this);
            if(!params_.transferControl->TryEnterProbe(this)){
                if(keepTicket){waitingProbe_=true;return;}
                goto normal_queue;
            }
            // Meter spool/attribute lookups too. Keep this FIFO position
            // after 64 transfers even when the watcher has more data.
            if(!params_.transferControl->TryEnterVerification(this)){
                if(keepTicket){waitingProbe_=waitingMetadata_=true;return;}
                goto normal_queue;
            }
            params_.transferControl->Cancel(this); // acquired verification lane; release normal waiter
        }
        activeVerificationSlot_=true;
        if(params_.retentionEnabled){
            retentionLease_=std::shared_lock<std::shared_mutex>(retention::TransferGates::ForIp(params_.peerIp),std::try_to_lock);
            if(!retentionLease_.owns_lock()){ReleaseTransferSlot();return;}
        }
        if(!LoadSnapshotBatch()){ReleaseTransferSlot();return;}
        preferNormalAfterInventory_=true;normalSinceInventory_=0;
        if(!verifyBatch_.empty())return;
        ReleaseTransferSlot();
    }
    normal_queue:
    if(params_.transferControl){
        params_.transferControl->CancelProbe(this);
        params_.transferControl->CancelVerification(this);
    }
    if (!transferQueue_.HasEligible()) {if(params_.transferControl)params_.transferControl->Cancel(this);return;}
    if (params_.transferControl && !params_.transferControl->TryEnter(this)){
        waitingTransfer_=true;return;
    }
    waitingTransfer_=false;
    activeTransferSlot_=true;
    SequentialTransferQueue::File candidate;
    if (!transferQueue_.BeginNext(candidate)) { ReleaseTransferSlot(); return; }
    activeTicket_=distinct_.Ticket();
    preferNormalAfterInventory_=false;if(normalSinceInventory_<64)++normalSinceInventory_;
    if(perf::Enabled()) {perfActiveStart_=perf::Clock::now();perfActive_=true;}
    PublishProgress(); // Pending -> Active. Completion is NOT counted here.
    std::wstring full;
    if (!PathSanitizer::Validate(clientRoot_, candidate.path, full)) {
        transferQueue_.Commit(candidate.path);
        ReleaseTransferSlot();
        ++progressCounters_.failed;
        PublishProgress();
        LogSession(LogLevel::Warn, "sync queue: invalid path: " + candidate.path);
        return;
    }
    if(params_.retentionEnabled) {
        // Acquire before resolving the delta base or version target. A cleanup
        // already deleting a file is allowed to finish; no frame was sent yet.
        retentionLease_=std::shared_lock<std::shared_mutex>(
            retention::TransferGates::ForIp(params_.peerIp),std::try_to_lock);
        if(!retentionLease_.owns_lock()) {
            transferQueue_.Defer(candidate.path,SequentialTransferQueue::Clock::now()+std::chrono::seconds(1));
            ReleaseTransferSlot();PublishProgress();return;
        }
    }
    if (!SendV5Signatures(candidate.path)) {
        LogSession(LogLevel::Warn, "SEMV: signature exchange failed: " + candidate.path);
        CancelSession();
        return;
    }
    // Do not log a file as changed before the Client checks SHA-256.
    // V5_BEGIN is the first confirmed changed-file transfer; unchanged files
    // only exchange the silent V5_UNCHANGED / FILE_COMMITTED handshake.
    if(transferQueue_.Active())return; // normal signatures; wait for response
    } // bounded skip batch; never recurse for a large expired inventory
}

void ClientSession::HandleFileDeferred(const std::vector<uint8_t>& payload) {
    ResyncMsg msg;
    if (!Unmarshal(payload.data(), (uint32_t)payload.size(), msg) ||
        !transferQueue_.Active() || transferQueue_.Active()->path != msg.relPath) {
        SendError(ErrorCode::Proto, "unexpected FILE_DEFERRED");
        CancelSession();
        return;
    }
    const bool sourceDeleted = v5AdvertisedPath_ == msg.relPath &&
        std::any_of(clientDeletions_.begin(), clientDeletions_.end(), [&](const FileEventMsg& deletion) {
            return deletion.relPath == msg.relPath && deletion.instanceId == v5AdvertisedInstanceId_;
        });
    {
        std::lock_guard<std::mutex> g(syncMu_);
        auto it = syncState_.find(msg.relPath);
        if (it != syncState_.end()) {
            if (it->second.tmpFile) it->second.tmpFile->Close();
            syncState_.erase(it);
        }
    }
    std::wstring discardedStage;
    if (v5_.active && v5_.path == msg.relPath) {
        if (v5_.stage) v5_.stage->Close();
        if (sourceDeleted) discardedStage = std::move(v5_.stagePath);
        v5_ = V5SessionState{}; // transient deferrals retain private resume bytes
    }
    if(perf::Enabled()) perfActive_=false;
    if (sourceDeleted) {
        if (discardedStage.empty()) {
            // A reconnect can retain a prior private stage before this session
            // has received V5_BEGIN for the same advertised destination.
            FileVersionStore::TransferStagePath(params_.serverRootUtf16, clientRoot_,
                v5AdvertisedDestination_, metadataRoot_, true, discardedStage);
        }
        if (!discardedStage.empty() &&
            server_layout_binding::IsSafeExistingParent(discardedStage, params_.serverRootUtf16)) {
            WIN32_FILE_ATTRIBUTE_DATA stage{};
            if (GetFileAttributesExW(discardedStage.c_str(), GetFileExInfoStandard, &stage)) {
                if (!DeleteFileW(discardedStage.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND)
                    LogSession(LogLevel::Warn, "SOURCE_DELETED_STAGE_CLEANUP_FAILED " + compact_log::Quote(msg.relPath));
            }
        }
        transferQueue_.Commit(msg.relPath);
        const auto queued = fileInstances_.find(msg.relPath);
        if (queued != fileInstances_.end() && queued->second == v5AdvertisedInstanceId_) {
            transferQueue_.RemovePending(msg.relPath);
            fileInstances_.erase(queued);
        }
        distinct_.Erase(msg.relPath,v5AdvertisedInstanceId_,activeTicket_);
        deletedGenerations_[msg.relPath] = v5AdvertisedInstanceId_;
        retryDelays_.Succeeded(msg.relPath);
        ReleaseTransferSlot();
        ++progressCounters_.skipped;
        PublishProgress();
        TryStartNextFile();
        return;
    }
    const uint32_t delaySec = retryDelays_.Next(msg.relPath);
    ++retryCount_;
    transferQueue_.Defer(msg.relPath,
        SequentialTransferQueue::Clock::now() + std::chrono::seconds(delaySec));
    ReleaseTransferSlot();
    PublishProgress(); // Active -> pending; do not count this as completed.
    LogSession(LogLevel::Info, "WAITING_STABLE " + compact_log::Quote(msg.relPath) +
        " retry=" + std::to_string(delaySec) + "s");
    TryStartNextFile();
}

bool ClientSession::SendCommitted(const FileDoneMsg& committed, bool changed) {
    std::vector<uint8_t> payload;
    if (!Marshal(committed, payload)) return false;
    FrameCodec fc(params_.sock,&sessionActivity_);
    std::string err;
    if (!fc.SendFrame(MsgType::FILE_COMMITTED, payload.data(),
                      (uint32_t)payload.size(), 10000, stop_, err)) {
        LogSession(LogLevel::Warn, "FILE_COMMITTED failed: " + err + " file="+compact_log::Quote(committed.relPath));
        CancelSession();
        return false;
    }
    if (!transferQueue_.Commit(committed.relPath)) {
        LogSession(LogLevel::Error, "sync queue: commit path mismatch " + committed.relPath);
        CancelSession();
        return false;
    }
    // Count a file only after the Server completed its SHA-256 verification,
    // committed (or verified unchanged) and sent FILE_COMMITTED successfully.
    ReleaseTransferSlot();
    if(perf::Enabled()) {
        ++perfFileCompleted_;
        if(changed) ++perfFileChanged_;
        perfFilePayloadBytes_+=committed.finalSize;
        if(perfActive_) perfFileWallUs_+=perf::Us(perfActiveStart_,perf::Clock::now());
        perfActive_=false;
        if(perfFileCompleted_%1000==0)
            LogSession(LogLevel::Info,"PERF server_files client="+hostKey_+
                " acked="+std::to_string(perfFileCompleted_)+
                " changed="+std::to_string(perfFileChanged_)+
                " logical_bytes="+std::to_string(perfFilePayloadBytes_)+
                " per_file_wall_us_sum="+std::to_string(perfFileWallUs_)+
            " resolve_us="+std::to_string(perfMetaResolveUs_)+
            " signature_us="+std::to_string(perfSignatureBuildUs_)+
            " stage_flush_us="+std::to_string(perfStageFlushUs_)+
            " stage_flush_count="+std::to_string(perfStageFlushCount_)+
            " final_sha_us="+std::to_string(perfFinalShaUs_)+
            " commit_us="+std::to_string(perfCommitUs_));
    }
    retryDelays_.Succeeded(committed.relPath);
    // A re-queued change to this path must retain its new instance identity.
    if(!transferQueue_.HasPending(committed.relPath)) fileInstances_.erase(committed.relPath);
    distinct_.VerifiedAt(committed.relPath,v5AdvertisedInstanceId_,activeTicket_,changed,physicalIndex_);
    ++progressCounters_.completed;
    if (changed) ++progressCounters_.updated;
    else ++progressCounters_.unchanged;
    PublishProgress();
    TryStartNextFile(); // No new file until durable commit and ACK sent.
    return true;
}

bool ClientSession::PrepareTransferStage(const std::wstring& destination,
                                         bool delta, std::wstring& stage) const {
    const auto& root = params_.serverRootUtf16;
    if (!FileVersionStore::TransferStagePath(root,clientRoot_,destination,metadataRoot_,delta,stage) ||
        !server_layout_binding::IsSafeExistingParent(stage,root) ||
        !FileIo::EnsureParentDir(stage) ||
        !server_layout_binding::IsSafeExistingParent(stage,root) ||
        !server_layout_binding::IsSafeExistingParent(destination,root) ||
        !FileIo::EnsureParentDir(destination) ||
        !server_layout_binding::IsSafeExistingParent(destination,root)) return false;

    // Refuse aliases in private state before opening a persistent stage for write.
    UniqueHandle existing(::CreateFileW(stage.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!existing || existing.get() == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND;
    BY_HANDLE_FILE_INFORMATION info{};
    return GetFileInformationByHandle(existing.get(), &info) && info.nNumberOfLinks == 1 &&
           !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

bool ClientSession::RestoreTimes(const std::wstring& path,const FileDoneMsg& done){
    if(!sourceTimes_)return true;
    bool renamed=false;
    const bool spelling=server_layout_binding::IsSafeExistingParent(path,params_.serverRootUtf16) &&
        MatchLeafSpelling(path,true,&renamed);
    if(renamed)InvalidateParents(path);
    if(spelling && retention::SetOriginalTimes(path,done.times,false))return true;
    LogSession(LogLevel::Error,"TIMESTAMP_REPAIR failed "+compact_log::Quote(done.relPath)+
        " win32="+std::to_string(GetLastError()));
    SendError(ErrorCode::Io,"timestamp repair failed");CancelSession();return false;
}

bool ClientSession::PublishTransferStage(const std::wstring& stage, std::wstring& destination,
                                        bool replace, const uint8_t expectedSha[32], SourceFileTimes times, bool v5) {
    if (!server_layout_binding::IsSafeExistingParent(destination,params_.serverRootUtf16)) return false;
    InvalidateParents(destination); // includes an adjacent stage removed on failure
    const auto parent = std::filesystem::path(destination).parent_path().wstring();
    AdjacentPublication adjacent;
    const std::wstring* publish = &stage;
    if (!HasSameInheritedDacl(stage, parent)) {
        if (!adjacent.Prepare(parent, stage, expectedSha)) return false;
        publish = &adjacent.path;
    }
    if (stop_.load() || (params_.hostKeyPolicy && params_.hostKeyPolicy->IsPaused(HostKey()))) return false;
    // AdjacentPublication owns a write/delete handle until the rename.
    // Reopening it with FILE_SHARE_READ alone produces a sharing violation.
    if ((sourceTimes_||params_.retentionEnabled) &&
        !(publish == &adjacent.path ? retention::SetOpenFileTimes(adjacent.file.get(),*publish,times,true)
                                    : retention::StampStage(*publish,times))){
        const auto error=GetLastError();
        LogSession(LogLevel::Error,"TIMESTAMP_STAGE failed win32="+std::to_string(error)+
            " (check NTFS streams and attribute permissions) "+compact_log::Quote(WideToUtf8(destination)));
        return false;
    }
    if (params_.latestOnlyRelay &&
        !FileVersionStore::ForgetVersionedPrimaryForRelay(params_.serverRootUtf16, clientRoot_,
            destination, metadataRoot_)) {
        LogSession(LogLevel::Error, "Relay update cannot safely preserve the version metadata for " +
            compact_log::Quote(WideToUtf8(destination)));
        return false;
    }
    if (stop_.load() || (params_.hostKeyPolicy && params_.hostKeyPolicy->IsPaused(HostKey()))) return false;
    if (v5 && sourceTimes_ && !params_.latestOnlyRelay && physicalIndex_) {
        std::wstring logical;
        if (!PathSanitizer::Validate(clientRoot_,v5AdvertisedPath_,logical) ||
            !FileVersionStore::BindVerifiedPrimary(params_.serverRootUtf16,clientRoot_,logical,
                v5AdvertisedInstanceId_,physicalIndex_,metadataRoot_)) return false;
        destination=logical;
        physicalIndex_=0;
        replace=false; // a concurrent arrival must never be overwritten
    }
    if (!server_layout_binding::IsSafeExistingParent(destination,params_.serverRootUtf16)) return false;
    const bool committed = replace ? FileIo::AtomicReplace(*publish, destination)
        : MoveFileExW(publish->c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE;
    if (!committed) return false;
    if (publish == &adjacent.path) {
        adjacent.committed = true;
        adjacent.file.reset(); // finalize the writer before reading back timestamps
        FileIo::DeleteFileQuiet(stage);
    }
    if ((sourceTimes_ && !MatchLeafSpelling(destination,true)) ||
        !retention::CheckPublished(destination,times)) return false;
    return true;
}

void ClientSession::HandleBlockHashes(const std::vector<uint8_t>& payload) {
    BlockHashesMsg m;
    if (!Unmarshal(payload.data(), (uint32_t)payload.size(), m)) return;
    if (!transferQueue_.Active() || transferQueue_.Active()->path != m.relPath) {
        SendError(ErrorCode::Proto, "block hashes for inactive file");
        CancelSession();
        return;
    }

    std::wstring full;
    if (!PathSanitizer::Validate(clientRoot_, m.relPath, full)) return;

    // Resume source is the durable staging file when it exists. Do not delete
    // it on reconnect. Otherwise seed staging from the committed destination.
    // An adjacent file with an old suffix may be legitimate committed data.
    // Start pending legacy transfers in private state and leave such files alone.
    std::wstring tmpPath;
    std::wstring journalPath;
    if (!FileVersionStore::JournalPath(params_.serverRootUtf16,clientRoot_,full,journalPath,metadataRoot_) ||
        !server_layout_binding::IsSafeExistingParent(journalPath,params_.serverRootUtf16) ||
        !FileIo::EnsureParentDir(journalPath)) {
        SendError(ErrorCode::Io,"cannot create private block journal path");
        CancelSession();
        return;
    }
    if (!PrepareTransferStage(full, false, tmpPath)) {
        SendError(ErrorCode::Io, "cannot create staging directory");
        CancelSession();
        return;
    }
    FileIo committed;
    const bool hasCommitted = committed.OpenForRead(full);
    const uint64_t serverSize = hasCommitted ? committed.Size() : 0;
    FileIo staged;
    bool hasStage = staged.OpenForRead(tmpPath);
    if (!hasStage) {
        if (hasCommitted) {
            committed.Close();
            if (!SeedTransferStage(full, tmpPath, CREATE_NEW)) {
                SendError(ErrorCode::Io, "seed staging failed");
                return;
            }
        } else {
            FileIo created;
            if (!created.OpenForWrite(tmpPath, true) || !created.TruncateTo(0)) {
                SendError(ErrorCode::Io, "create staging failed");
                return;
            }
            created.Close();
        }
        hasStage = staged.OpenForRead(tmpPath);
    }
    if (!hasStage) {
        SendError(ErrorCode::Io, "open staging failed");
        return;
    }
    const uint64_t stagedSize = staged.Size();
    // Last block length must be derived from the next offset or source size.
    // For the final block, a short staged block is only considered matching
    // when its actual byte count matches the CRC for the client's block.
    std::vector<uint64_t> needOffsets;
    std::unordered_map<uint64_t, uint32_t> lengths, crcs;
    uint64_t reusedBytes = 0;
    std::vector<uint8_t> sbuf(kBlockSize);
    for (size_t i = 0; i < m.blocks.size(); ++i) {
        const auto& cb = m.blocks[i];
        bool need = true;
        // The protocol carries the exact length, including the final short block.
        if (cb.length == 0 || cb.length > kBlockSize ||
            cb.offset != uint64_t(i) * kBlockSize) {
            SendError(ErrorCode::Proto, "invalid block layout");
            return;
        }
        const uint32_t expected = cb.length;
        if (i + 1 < m.blocks.size() && expected != kBlockSize) {
            SendError(ErrorCode::Proto, "short non-final block");
            return;
        }
        lengths[cb.offset] = expected;
        crcs[cb.offset] = cb.crc32;
        if (cb.offset < stagedSize) {
            const uint32_t available = static_cast<uint32_t>(
                (std::min)(uint64_t(expected), stagedSize - cb.offset));
            // The final block may be short; its CRC disambiguates actual length.
            if (available == expected) {
                const uint64_t got = staged.ReadAt(cb.offset, sbuf.data(), available);
                if (got == available && Crc32(sbuf.data(), available) == cb.crc32)
                    need = false;
            }
        }
        if (need) needOffsets.push_back(cb.offset);
        else reusedBytes += (std::min)(uint64_t(expected), stagedSize - cb.offset);
    }
    staged.Close();
    {
        std::lock_guard<std::mutex> g(syncMu_);
        auto& state = syncState_[m.relPath];
        if (state.tmpFile) state.tmpFile->Close();
        state.tmpFile = std::make_unique<FileIo>();
        if (!state.tmpFile->OpenForWrite(tmpPath, false)) {
            syncState_.erase(m.relPath);
            SendError(ErrorCode::Io, "open staging for write failed");
            return;
        }
        state.isOpen = true;
        state.journalPath = journalPath;
        state.expectedLengths = std::move(lengths);
        state.expectedCrcs = std::move(crcs);
        state.received.clear();
        state.requestedOffsets = needOffsets;
        state.reusedBytes = reusedBytes;
        state.transferredBytes = 0;
        state.totalBytes = 0;
        for (const auto& b : m.blocks) state.totalBytes += state.expectedLengths[b.offset];
        // Preserve the journal across reconnects. Staged bytes are independently
        // CRC-checked above; the journal is not blindly trusted.

    }
    // An already-matching file must remain silent even in the legacy
    // block protocol. WARN/ERR and changed-file logging are unaffected.
    if (!needOffsets.empty())
        LogSession(LogLevel::Info, "START " + compact_log::Quote(m.relPath) +
            " blocks=" + std::to_string(needOffsets.size()) +
            " reused_blocks=" + std::to_string(m.blocks.size() - needOffsets.size()));

    // Gửi SYNC_REQUEST_BLOCKS
    SyncRequestBlocksMsg resp;
    resp.relPath    = m.relPath;
    resp.serverSize = serverSize;
    resp.truncate   = 0;   // SetEndOfFile làm ở FILE_DONE dựa trên finalSize
    resp.needOffsets = std::move(needOffsets);

    std::vector<uint8_t> out;
    if (!Marshal(resp, out)) return;
    FrameCodec fc(params_.sock,&sessionActivity_);
    std::string err;
    fc.SendFrame(MsgType::SYNC_REQUEST_BLOCKS, out.data(), (uint32_t)out.size(),
                 5000, stop_, err);
}

void ClientSession::HandleFileChunk(const std::vector<uint8_t>& payload) {
    FileChunkMsg m;
    if (!Unmarshal(payload.data(), (uint32_t)payload.size(), m)) return;
    if (!transferQueue_.Active() || transferQueue_.Active()->path != m.relPath) {
        SendError(ErrorCode::Proto, "chunk for inactive file");
        CancelSession();
        return;
    }
    if (m.data.size() > kMaxChunkData) return;

    std::lock_guard<std::mutex> g(syncMu_);
    auto it = syncState_.find(m.relPath);
    if (it == syncState_.end() || !it->second.isOpen) {
        LogSession(LogLevel::Warn, "session: chunk without sync state: " + m.relPath);
        return;
    }

    auto& state = it->second;
    const auto expected = state.expectedLengths.find(m.offset);
    const auto crc = state.expectedCrcs.find(m.offset);
    if (expected == state.expectedLengths.end() || crc == state.expectedCrcs.end() ||
        m.data.size() != expected->second ||
        Crc32(m.data.data(), m.data.size()) != crc->second) {
        LogSession(LogLevel::Warn, "resume: unexpected or corrupted block: " + m.relPath);
        SendError(ErrorCode::Proto, "unexpected block offset, length or CRC");
        return;
    }
    if (state.received[m.offset]) return; // duplicate retransmission
    uint64_t w = state.tmpFile->WriteAt(m.offset, m.data.data(),
                                             (uint32_t)m.data.size());
    if (w != m.data.size()) {
        LogSessionWin32(LogLevel::Error, "session: write chunk", GetLastError());
        SendError(ErrorCode::Io, "write chunk failed");
        return;
    }
    if (!state.tmpFile->Flush()) {
        SendError(ErrorCode::Io, "flush staged block failed");
        return;
    }
    // Durable journal entry: offset (8), length (4), crc32 (4).
    // Each entry is appended only AFTER the staged data is flushed.
    FileIo journal;
    if (!journal.OpenForWrite(state.journalPath, true)) {
        SendError(ErrorCode::Io, "open block journal failed");
        return;
    }
    struct BlockRecord { uint64_t offset; uint32_t length; uint32_t crc; };
    const BlockRecord rec{ m.offset, static_cast<uint32_t>(m.data.size()), crc->second };
    if (journal.WriteAt(journal.Size(), &rec, sizeof(rec)) != sizeof(rec) || !journal.Flush()) {
        SendError(ErrorCode::Io, "persist block journal failed");
        return;
    }
    state.received[m.offset] = true;
    state.transferredBytes += m.data.size();
}

void ClientSession::HandleFileDone(const std::vector<uint8_t>& payload) {
    FileDoneMsg m;
    if(!ReadCompletion(payload,sourceTimes_,m)){
        SendError(ErrorCode::Proto,"invalid FILE_DONE metadata");CancelSession();return;
    }
    if (!transferQueue_.Active() || transferQueue_.Active()->path != m.relPath) {
        SendError(ErrorCode::Proto, "FILE_DONE for inactive file");
        CancelSession();
        return;
    }

    std::wstring full;
    if (!PathSanitizer::Validate(clientRoot_, m.relPath, full)) return;
    std::wstring tmpPath;
    if (!PrepareTransferStage(full, false, tmpPath)) {
        SendError(ErrorCode::Io, "cannot access private staging path");
        CancelSession();
        return;
    }

    std::unique_ptr<FileIo> tmpHolder;
    uint64_t transferredBytes = 0, reusedBytes = 0;
    {
        std::lock_guard<std::mutex> g(syncMu_);
        auto it = syncState_.find(m.relPath);
        if (it != syncState_.end() && it->second.isOpen) {
            // Reject premature completion; a missing block must remain resumable.
            for (uint64_t off : it->second.requestedOffsets) {
                auto received = it->second.received.find(off);
                if (received == it->second.received.end() || !received->second) {
                    SendError(ErrorCode::Proto, "FILE_DONE before all requested blocks");
                    CancelSession();
                    return;
                }
            }
            transferredBytes = it->second.transferredBytes;
            reusedBytes = it->second.reusedBytes;
            tmpHolder = std::move(it->second.tmpFile);
            syncState_.erase(it);
        } else {
            // Không có state - có thể client đã gửi FILE_DONE cho file không đổi
            // (needOffsets rỗng). Mở tmp đã tồn tại để verify.
            tmpHolder = std::make_unique<FileIo>();
            if (!tmpHolder->OpenForWrite(tmpPath, false)) {
                // A retried FILE_DONE for an already-committed identical file
                // is a valid duplicate ACK, NOT a per-file success or warning.
                // Coi như thành công nếu file đích đã có sẵn với size đúng
                FileIo existing;
                if (existing.OpenForRead(full) && existing.Size() == m.finalSize) {
                    // Verify SHA trên file đích
                    FileBlockReader r(full);
                    uint8_t sha[32];
                    if (ComputeFileSha256(r, sha) &&
                        std::memcmp(sha, m.sha256, 32) == 0) {
                        if(!RestoreTimes(full,m))return;
                        NotifyTreeUpdate(m.relPath);
                        SendCommitted(m,false);
                        return;
                    }
                }
                LogSession(LogLevel::Warn,"session: done without state: " + m.relPath);
                SendError(ErrorCode::Io, "no tmp for FILE_DONE");
                return;
            }
        }
    }

    // Truncate to final size
    if (!tmpHolder->TruncateTo(m.finalSize)) {
        LogSessionWin32(LogLevel::Error, "session: SetEndOfFile", GetLastError());
        SendError(ErrorCode::Io, "truncate failed");
        CancelSession();
        return;
    }
    if (!tmpHolder->Flush()) {
        SendError(ErrorCode::Io, "flush before commit failed");
        CancelSession();
        return;
    }
    tmpHolder->Close();

    // Verify SHA
    FileBlockReader r(tmpPath);
    uint8_t sha[32];
    if (!ComputeFileSha256(r, sha)) {
        LogSession(LogLevel::Error, "session: SHA-256 compute failed");
        SendError(ErrorCode::Io, "sha compute failed");
        CancelSession();
        return;
    }
    if (std::memcmp(sha, m.sha256, 32) != 0) {
        LogSession(LogLevel::Error, "session: SHA-256 mismatch for " + m.relPath);
        SendError(ErrorCode::Io, "sha mismatch");
        CancelSession();
        return;
    }

    // Even the older block protocol suppresses unchanged-file success logs.
    // Do not replace a perfectly matching committed file only to claim it was
    // updated; the SHA-256 comparison also guards against size/mtime tricks.
    {
        FileIo existing;
        if (existing.OpenForRead(full) && existing.Size()==m.finalSize) {
            existing.Close();
            FileBlockReader current(full);
            uint8_t currentSha[32]{};
            if (ComputeFileSha256(current,currentSha) &&
                std::memcmp(currentSha,m.sha256,32)==0) {
                FileIo::DeleteFileQuiet(tmpPath);
                std::wstring journal;
                if (FileVersionStore::JournalPath(params_.serverRootUtf16,clientRoot_,full,journal,metadataRoot_))
                    FileIo::DeleteFileQuiet(journal);
                if(!RestoreTimes(full,m))return;
                NotifyTreeUpdate(m.relPath);
                SendCommitted(m,false);
                return;
            }
        }
    }
    // Admin pause is checked again at the commit boundary. If the owner
    // paused this HostKey while SHA-256 was being computed, leave staging
    // uncommitted. CloseSession will clean handles, preserving last commit.
    if (params_.hostKeyPolicy && params_.hostKeyPolicy->IsPaused(HostKey())) return;
    if (!PublishTransferStage(tmpPath, full, true, m.sha256,m.times)) {
        LogSessionWin32(LogLevel::Error, "session: AtomicReplace", GetLastError());
        SendError(ErrorCode::Io, "replace failed");
        CancelSession();
        return;
    }

    std::wstring journal;
    if (FileVersionStore::JournalPath(params_.serverRootUtf16,clientRoot_,full,journal,metadataRoot_))
        FileIo::DeleteFileQuiet(journal);
    LogSession(LogLevel::Info, compact_log::Done(m.relPath,m.finalSize,transferredBytes)+retention::CompletionUtc()+
        (perf::Enabled()?" ReusedBytes="+std::to_string(reusedBytes):std::string{}));
    NotifyTreeUpdate(m.relPath);
    SendCommitted(m);
}

void ClientSession::FlushPendingEvents() {
    std::vector<FileEventMsg> drain;
    {
        std::lock_guard<std::mutex> g(pendingMu_);
        if (pendingOverflow_) {
            pendingOverflow_ = false;
            pendingEvents_.clear();
            LogSession(LogLevel::Warn, "Reconnecting to reconcile scheduled buffer overflow");
            CancelSession();
            return;
        }
        if (pendingEvents_.empty()) return;
        // Giới hạn 100 event mỗi vòng để không block heartbeat
        size_t n = (std::min)(pendingEvents_.size(), (size_t)100);
        drain.assign(pendingEvents_.begin(), pendingEvents_.begin() + n);
        pendingEvents_.erase(pendingEvents_.begin(), pendingEvents_.begin() + n);
    }
    uiDrainingEvents_=true;
    for (const auto& ev : drain) {
        std::string target = (ev.action == FileAction::Renamed && !ev.newRelPath.empty())
            ? ev.newRelPath : ev.relPath;
        ScheduleSyncIfNeeded(target, ev.size, ev.mtimeNs, ev.instanceId);
    }
    uiDrainingEvents_=false;
    PublishProgress();
}

void ClientSession::SendError(ErrorCode code, const std::string& msg) {
    if (params_.sock == INVALID_SOCKET) return;
    ErrorMsg em; em.code = code; em.message = msg;
    std::vector<uint8_t> out;
    if (!Marshal(em, out)) return;
    FrameCodec fc(params_.sock,&sessionActivity_);
    std::string err;
    fc.SendFrame(MsgType::ERROR_MSG, out.data(), (uint32_t)out.size(),
                 2000, stop_, err);
}

void ClientSession::SendHeartbeatAckIfNeeded(MsgType) {}

// ============================ V5 Byte-Range Delta ============================
void ClientSession::FailV5(const std::string& message) {
    LogSession(LogLevel::Warn, "SEMV: " + message + (transferQueue_.Active() ? " file="+compact_log::Quote(transferQueue_.Active()->path) : std::string{}));
    SendError(ErrorCode::Proto, "SEMV: " + message);
    fatalSession_.store(true);
    CancelSession();
}

// A data mismatch is NOT a successful commit. Retry only this path, never
// advance the Client's WAL/ACK, and retain the last committed Server version.
// This branch uses protocol v8 so older Clients cannot silently ignore the NACK.
void ClientSession::RetryBadReconstruction(const std::string& path) {
    if (!v5_.active || path != v5_.path ||
        !transferQueue_.Active() || transferQueue_.Active()->path != path) {
        FailV5("retry requested for inactive file");
        return;
    }
    if (v5_.stage) v5_.stage->Close();
    v5_ = V5SessionState{}; // keep staging on disk; all bytes are re-verified
    const uint32_t delaySec = retryDelays_.Next(path);
    ++retryCount_;
    if (!transferQueue_.Defer(path, SequentialTransferQueue::Clock::now() +
                                    std::chrono::seconds(delaySec))) {
        FailV5("retry queue state invalid");return;
    }
    ReleaseTransferSlot();
    if (perf::Enabled()) perfActive_ = false;
    PublishProgress();
    ResyncMsg nack{path};
    std::vector<uint8_t> wire;
    std::string err;
    FrameCodec fc(params_.sock,&sessionActivity_);
    if (!Marshal(nack, wire) ||
        !fc.SendFrame(MsgType::FILE_RETRY_FULL, wire.data(),
                      static_cast<uint32_t>(wire.size()), 10000, stop_, err)) {
        FailV5("FILE_RETRY_FULL send failed: " + err);return;
    }
    LogSession(LogLevel::Warn, "RETRY_PENDING SHA mismatch " + path +
        "; force full literals, retry_in=" + std::to_string(delaySec) + "s");
    TryStartNextFile();
}

bool ClientSession::ResolveDestination(const std::wstring& logical, const std::string& id, VersionPlan& plan) const {
    if(!server_layout_binding::IsSafeExistingParent(logical,params_.serverRootUtf16))return false;
    if (!params_.latestOnlyRelay) {
        return FileVersionStore::Resolve(params_.serverRootUtf16, clientRoot_, logical, id, plan, metadataRoot_);
    }
    if (!IsValidFileInstanceId(id)) return false;
    const auto attributes = GetFileAttributesW(logical.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const auto error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) return false;
    } else if (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) {
        return false;
    }
    plan = VersionPlan{};
    plan.identity = id;
    plan.destination = logical;
    plan.destinationExisted = attributes != INVALID_FILE_ATTRIBUTES;
    if (plan.destinationExisted) plan.base = logical;
    return true;
}

bool ClientSession::SendV5Signatures(const std::string& path) {
    std::wstring full;
    if (!PathSanitizer::Validate(clientRoot_, path, full)) return false;
    auto id = fileInstances_.find(path);
    if (id == fileInstances_.end()) return false;
    VersionPlan plan;
    const auto beforeResolve=perf::Clock::now();
    const bool resolved=ResolveDestination(full,id->second,plan);
    if(perf::Enabled()) perfMetaResolveUs_+=perf::Us(beforeResolve,perf::Clock::now());
    if (!resolved) {
        LogSession(LogLevel::Error, "versioning: cannot reserve destination for " + path);
        return false;
    }
    deletionProof_.clear();skipIdentical_=false;
    if(params_.noResyncDeleted && supportsProof_ && !plan.destinationExisted) {
        const DWORD attrs=GetFileAttributesW(plan.destination.c_str());
        const DWORD error=attrs==INVALID_FILE_ATTRIBUTES?GetLastError():ERROR_SUCCESS;
        // An inaccessible file is NOT a deleted file.
        if(attrs==INVALID_FILE_ATTRIBUTES &&
           (error==ERROR_FILE_NOT_FOUND||error==ERROR_PATH_NOT_FOUND)) {
            std::string proof;
            if(params_.deletionHistory&&params_.deletionHistory->Content(plan.destination,id->second,proof,false)
               &&proof.size()==40)deletionProof_=std::move(proof);
            // A generation can keep growing after its prior copy expired.
            // An empty base forces a complete source digest, even with a numbered sibling.
            if(!deletionProof_.empty())plan.base.clear();
        }
    }
    const auto beforeSig=perf::Clock::now();
    FileIo committed;
    const bool baseExists = !plan.base.empty() && committed.OpenForRead(plan.base);
    // A temporarily unreadable committed generation is not an empty base.
    // Do not authorize any replacement that bypasses the old digest.
    if ((!plan.base.empty() || plan.destinationExisted) && !baseExists) return false;
    const uint64_t baseSize = baseExists ? committed.Size() : 0;
    const uint32_t blockSize = SelectDeltaBlockSize(baseSize);
    V5SignaturePage pg;
    pg.path = path;
    pg.expectedInstanceId = id->second;
    pg.blockSize = blockSize;
    pg.baseSize = baseSize;
    std::vector<ByteSignature> all;
    bool protectedScan=false;
    if (baseExists) {
        fast_unchanged::ReadLease pinned;
        int64_t before=0,after=0;
        const bool singlePass=params_.transferControl&&params_.transferControl->AutoDisk()&&
            pinned.Open(plan.base)&&pinned.Size()==baseSize&&pinned.ChangeStamp(before);
        Sha256 sha;
        if (!sha.IsValid()) return false;
        pg.prefix.resize(static_cast<size_t>((std::min)(baseSize, uint64_t(64))));
        const auto read = [&](uint64_t offset, void* bytes, uint32_t count) -> uint64_t {
            const auto actual = singlePass ? pinned.Next(offset,bytes,count) :
                committed.ReadAt(offset, bytes, count);
            if (actual != count || !sha.Update(bytes, count)) return 0;
            if (offset == 0 && !pg.prefix.empty())
                std::memcpy(pg.prefix.data(), bytes, pg.prefix.size());
            return count;
        };
        if (NeedsLiteralStream(baseSize,blockSize)) {
            // Empty catalogue, real size and digest. Retain all independent
            // base checks, including the one immediately before publication.
            pg.prefix.clear();
            std::vector<uint8_t> buffer(1024*1024);
            for (uint64_t pos=0;pos<baseSize;) {
                const auto count=static_cast<uint32_t>((std::min)(baseSize-pos,uint64_t(buffer.size())));
                if (stop_.load() || read(pos,buffer.data(),count)!=count) return false;
                pos+=count;
            }
        } else if (!BuildByteSignatures(baseSize, read, blockSize, all)) return false;
        if (!sha.Final(pg.baseSha.data())) return false;
        protectedScan=singlePass&&pinned.ChangeStamp(after)&&before==after&&pinned.StillAtPath();
    }
    // If a deny-write/delete lease was unavailable, retain the full second
    // pass. The pre-delta and pre-publish SHA checks always run independently.
    if (baseExists && !protectedScan) {
        FileBlockReader after(plan.base);
        uint8_t finalHash[32];
        if (!ComputeFileSha256(after, finalHash) ||
            std::memcmp(finalHash, pg.baseSha.data(), 32) != 0) return false;
    }
    if(perf::Enabled()) perfSignatureBuildUs_+=perf::Us(beforeSig,perf::Clock::now());
    v5AdvertisedPath_ = path;
    v5AdvertisedBasePath_ = plan.base;
    physicalIndex_=plan.index;
    v5AdvertisedDestination_ = plan.destination;
    v5AdvertisedDestinationExisted_ = plan.destinationExisted;
    v5AdvertisedLegacyAdoption_ = plan.legacyAdoption;
    v5AdvertisedInstanceId_ = id->second;
    v5AdvertisedSize_ = baseSize;
    v5AdvertisedSha_ = pg.baseSha;
    FrameCodec fc(params_.sock,&sessionActivity_);
    std::vector<uint8_t> payload;
    std::string err;
    constexpr size_t kSignaturesPerPage = 5000;
    for (size_t from = 0;; from += kSignaturesPerPage) {
        const size_t last = (std::min)(all.size(), from + kSignaturesPerPage);
        pg.firstIndex = static_cast<uint32_t>(from);
        pg.last = (last == all.size());
        pg.items.assign(all.begin() + from, all.begin() + last);
        if (!Pack(pg, payload) || !fc.SendFrame(MsgType::V5_SIGNATURE_PAGE,
                payload.data(), (uint32_t)payload.size(), 30000, stop_, err)) return false;
        if (pg.last) break;
    }
    return true;
}

bool ClientSession::RememberVerified(const std::wstring& destination,const std::string& id,uint64_t size,const uint8_t* sha) {
    if(!params_.deletionHistory||(!params_.noResyncDeleted&&!params_.deletionHistory->Tracking()))return true;
    std::string proof(reinterpret_cast<const char*>(&size),8);
    proof.append(reinterpret_cast<const char*>(sha),32);
    if(params_.deletionHistory&&params_.deletionHistory->Content(destination,id,proof,true))return true;
    // A broken optional cache must never block a successful data commit.
    if(!digestWarned_){
        digestWarned_=true;
        LogSession(LogLevel::Warn,"Content history unavailable. Restore missing files conservatively.");
    }
    return true;
}

bool ClientSession::SendRetentionSkip(const std::string& path,const std::string& id) {
    // Explicit policy ACK, never report SHA256=PASS for a nonexistent file.
    FileEventMsg skipped{};skipped.action=FileAction::Created;
    skipped.relPath=path;skipped.instanceId=id;
    std::vector<uint8_t> payload;std::string error;FrameCodec fc(params_.sock,&sessionActivity_);
    if(!Marshal(skipped,payload)||!fc.SendFrame(MsgType::FILE_SKIPPED,payload.data(),
        static_cast<uint32_t>(payload.size()),10000,stop_,error))return false;
    if(!transferQueue_.Commit(path))return false;
    ReleaseTransferSlot();perfActive_=false;retryDelays_.Succeeded(path);
    distinct_.PolicySkip(path,id,activeTicket_);
    if(!transferQueue_.HasPending(path))fileInstances_.erase(path);
    ++progressCounters_.skipped;
    // Rate-limit per-file logging on reconnect with millions of old files.
    if(progressCounters_.skipped<=5 || progressCounters_.skipped%1000==0)
        LogSession(LogLevel::Info,"RETENTION_SKIP HostKey="+HostKey()+" count="+
            std::to_string(progressCounters_.skipped)+" path="+path);
    PublishProgress();return true;
}

void ClientSession::HandleV5Begin(const std::vector<uint8_t>& payload) {
    V5Begin m;
    if (!Unpack(payload.data(), (uint32_t)payload.size(), m) ||
        !transferQueue_.Active() || transferQueue_.Active()->path != m.path ||
        v5AdvertisedPath_ != m.path || v5_.active ||
        m.baseSha != v5AdvertisedSha_) {
        FailV5("bad V5_BEGIN or inconsistent base hash"); return;
    }
    std::wstring full;
    if (!PathSanitizer::Validate(clientRoot_, m.path, full)) { FailV5("unsafe path"); return; }
    FileIo base;
    if (v5AdvertisedSize_) {
        if (!base.OpenForRead(v5AdvertisedBasePath_) || base.Size() != v5AdvertisedSize_) {
            FailV5("base file changed"); return;
        }
    } else {
        // A zero-length file may exist; the previous SHA check still protects it.
        if (!std::all_of(m.baseSha.begin(), m.baseSha.end(), [](uint8_t v){return v==0;})) {
            FileBlockReader reader(v5AdvertisedBasePath_);
            uint8_t sha[32];
            if (!ComputeFileSha256(reader, sha) ||
                std::memcmp(sha, m.baseSha.data(), 32) != 0) {
                FailV5("base file changed");return;
            }
        } else if (!v5AdvertisedBasePath_.empty() && base.OpenForRead(v5AdvertisedBasePath_)) {
            FailV5("base appeared after signature scan");return;
        }
    }
    if (v5AdvertisedSize_) {
        FileBlockReader reader(v5AdvertisedBasePath_);
        uint8_t sha[32];
        if (!ComputeFileSha256(reader, sha) ||
            std::memcmp(sha, m.baseSha.data(), 32) != 0) {
            FailV5("base hash changed before delta");return;
        }
    }
    v5_ = V5SessionState{};
    if(params_.transferControl&&params_.transferControl->AutoDisk()){
        // The reservation is per admitted file, bounded even if the current
        // admission limit shrinks while existing writers are finishing.
        const auto cap=(std::max)(1u,params_.transferControl->Status().maxSlots);
        v5_.window=(std::min)(disk::MiB,(16*disk::MiB/cap/65536)*65536);
        // A local COPY can always be reconstructed from the published base.
        // Do not force a separate flush for each MiB of a large reused prefix.
        // The total includes the literal bytes, and remains bounded across
        // all admitted files. Keep the smaller window under disk pressure.
        const auto mode=params_.transferControl->DiskGate()->mode.load();
        v5_.copyWindow=(mode==disk::Mode::Protect||mode==disk::Mode::Limited)?
            v5_.window:(std::min)(8*disk::MiB,(64*disk::MiB/cap/65536)*65536);
    }
    v5_.path = m.path;
    v5_.baseSize = v5AdvertisedSize_;
    v5_.baseSha = m.baseSha;
    v5_.finalSize = m.size;
    v5_.finalSha = m.targetSha;
    v5_.destination = v5AdvertisedDestination_;
    v5_.basePath = v5AdvertisedBasePath_;
    v5_.destinationExistedAtStart = v5AdvertisedDestinationExisted_;
    skipIdentical_=deletionProof_.size()==40 && !v5_.baseSize && v5_.basePath.empty() &&
        !memcmp(deletionProof_.data(),&m.size,8)&&!memcmp(deletionProof_.data()+8,m.targetSha.data(),32);
    if(skipIdentical_){v5_.active=true;return;}
    if (!PrepareTransferStage(v5_.destination, true, v5_.stagePath)) {
        FailV5("cannot access private staging path"); return;
    }
    v5_.stage = std::make_unique<FileIo>();
    // Keep staged data from previous network outages. Literal checks use
    // SHA-256, not an untrusted journal or stale file length.
    if (!v5_.stage->OpenForWrite(v5_.stagePath, true)) {
        FailV5("cannot open resume stage"); return;
    }
    v5_.active = true;
    LogSession(LogLevel::Info, compact_log::Start(m.path,m.size));
}

void ClientSession::HandleV5Copy(const std::vector<uint8_t>& payload) {
    V5Copy m;
    if (!Unpack(payload.data(), (uint32_t)payload.size(), m) || !v5_.active ||
        v5_.awaitingLiteral || m.path != v5_.path || !m.length ||
        m.length > 1024u * 1024u || m.dest != v5_.cursor ||
        m.length > v5_.finalSize - (std::min)(m.dest, v5_.finalSize) ||
        m.dest > v5_.finalSize || m.source > v5_.baseSize ||
        m.length > v5_.baseSize - m.source) {
        FailV5("invalid COPY_RANGE");return;
    }
    if(!v5_.copyReader){
        v5_.copyReader=std::make_unique<FileIo>();
        if(!v5_.copyReader->OpenForRead(v5_.basePath)) { FailV5("COPY base not found"); return; }
        v5_.copyBuffer.resize(64u*1024u);
    }
    auto& base=*v5_.copyReader;
    auto& buf=v5_.copyBuffer;
    uint64_t count = 0;
    while (count < m.length) {
        uint32_t n = static_cast<uint32_t>((std::min)(uint64_t(buf.size()), uint64_t(m.length) - count));
        if(v5_.window&&v5_.dirty+n>v5_.copyWindow&&!FlushDeltaWindow()){
            FailV5("COPY flush failed");return;
        }
        if (base.ReadAt(m.source + count, buf.data(), n) != n ||
            v5_.stage->WriteAt(m.dest + count, buf.data(), n) != n) {
            FailV5("COPY read/write failed");return;
        }
        if(!v5_.dirty)v5_.dirtySinceMs=GetTickCount64();
        v5_.dirty+=n;
        count += n;
    }
    v5_.cursor += m.length;
    v5_.copyBytes += m.length;
}

void ClientSession::HandleV5Check(const std::vector<uint8_t>& payload) {
    V5Check m;
    if (!Unpack(payload.data(), (uint32_t)payload.size(), m) || !v5_.active ||
        v5_.awaitingLiteral || m.path != v5_.path || !m.length ||
        m.length > kMaxChunkData || m.dest != v5_.cursor ||
        m.dest > v5_.finalSize || m.length > v5_.finalSize - m.dest) {
        FailV5("invalid literal CHECK");return;
    }
    bool need = !skipIdentical_;
    if (need && v5_.stage->Size() >= m.dest + m.length) {
        std::vector<uint8_t> old(m.length);
        std::array<uint8_t,32> sha{};
        if (v5_.stage->ReadAt(m.dest, old.data(), m.length) == m.length &&
            Sha256::HashBuffer(old.data(), old.size(), sha.data()) && sha == m.sha)
            need = false;
    }
    V5Need resp; resp.path = m.path; resp.dest = m.dest; resp.need = need;
    std::vector<uint8_t> wire; std::string err;
    FrameCodec fc(params_.sock,&sessionActivity_);
    if (!Pack(resp, wire) || !fc.SendFrame(MsgType::V5_NEED, wire.data(),
             (uint32_t)wire.size(), 30000, stop_, err)) {
        FailV5("send literal response failed: " + err);return;
    }
    if (need) {
        v5_.awaitingLiteral = true;
        v5_.literal = m;
    } else {
        v5_.cursor += m.length;
        v5_.stagedBytes += m.length;
    }
}

bool ClientSession::FlushDeltaWindow(){
    auto start=perf::Clock::now();
    const bool ok=v5_.stage->Flush();
    auto us=perf::Us(start,perf::Clock::now());
    if(params_.transferControl)params_.transferControl->ObserveStageFlush(us);
    if(perf::Enabled()){perfStageFlushUs_+=us;++perfStageFlushCount_;}
    if(ok){v5_.dirty=0;v5_.unflushedLiteralBytes=0;}
    return ok;
}

void ClientSession::HandleV5Bytes(const std::vector<uint8_t>& payload) {
    V5Bytes m;
    if (!Unpack(payload.data(), (uint32_t)payload.size(), m) || !v5_.active ||
        !v5_.awaitingLiteral || m.path != v5_.path ||
        m.dest != v5_.literal.dest || m.dest != v5_.cursor ||
        m.data.size() != v5_.literal.length) {
        FailV5("unexpected literal payload");return;
    }
    uint8_t sha[32];
    if (!Sha256::HashBuffer(m.data.data(), m.data.size(), sha) ||
        std::memcmp(sha, v5_.literal.sha.data(), 32) != 0) {
        FailV5("literal SHA mismatch");return;
    }
    if(v5_.window&&(v5_.dirty+m.data.size()>v5_.copyWindow||
        v5_.unflushedLiteralBytes+m.data.size()>v5_.window)&&!FlushDeltaWindow()){
        FailV5("persist batch failed");return;
    }
    const bool wrote=v5_.stage->WriteAt(m.dest,m.data.data(),(uint32_t)m.data.size())==m.data.size();
    if(wrote){if(!v5_.dirty)v5_.dirtySinceMs=GetTickCount64();v5_.dirty+=m.data.size();}
    // EXPERIMENTAL: postpone stage flush until N MiB. No FILE_COMMITTED can
    // be emitted until the mandatory final Flush() succeeds. Resume must
    // revalidate each staged literal's SHA before reuse after a crash.
    static const uint64_t batchThreshold=[]() -> uint64_t {
        char b[24]{};DWORD n=GetEnvironmentVariableA("FILESYNC_EXPERIMENTAL_STAGE_BATCH_MIB",b,sizeof(b));
        if(!n || n>=sizeof(b)) return 0;
        char* end=nullptr;unsigned long v=std::strtoul(b,&end,10);
        return end!=b && *end=='\0' && v>=1 && v<=16 ? uint64_t(v)*1024*1024 : 0;
    }();
    if(wrote) v5_.unflushedLiteralBytes+=m.data.size();
    // Auto mode budgets literal and total bytes. Flush a full window before
    // the next write or on FINISH, avoiding two flushes at an exact boundary.
    const bool flushed=wrote&&(v5_.window||!ShouldFlushStageLiteral(
        v5_.unflushedLiteralBytes,batchThreshold)||FlushDeltaWindow());
    if (!flushed) {
        FailV5("persist literal failed");return;
    }
    v5_.transferredBytes += m.data.size();
    v5_.cursor += m.data.size();
    v5_.awaitingLiteral = false;
}

void ClientSession::HandleV5Finish(const std::vector<uint8_t>& payload) {
    FileDoneMsg done;
    if (!ReadCompletion(payload,sourceTimes_,done) || !v5_.active ||
        v5_.awaitingLiteral || done.relPath != v5_.path ||
        done.finalSize != v5_.finalSize || v5_.cursor != v5_.finalSize ||
        std::memcmp(done.sha256, v5_.finalSha.data(), 32) != 0) {
        FailV5("FINISH before complete delta or wrong file hash");return;
    }
    if(skipIdentical_){
        const auto attrs=GetFileAttributesW(v5_.destination.c_str());
        const auto error=GetLastError();
        if(attrs!=INVALID_FILE_ATTRIBUTES||(error!=ERROR_FILE_NOT_FOUND&&error!=ERROR_PATH_NOT_FOUND)){
            CancelSession();return;
        }
        v5_=V5SessionState{};skipIdentical_=false;deletionProof_.clear();
        if(!SendRetentionSkip(done.relPath,v5AdvertisedInstanceId_))CancelSession();
        return;
    }
    const bool truncated=v5_.stage->TruncateTo(v5_.finalSize);
    v5_.copyReader.reset();
    const bool finalFlushed=truncated&&FlushDeltaWindow(); // mandatory before digest and publication
    if(!finalFlushed) {
        FailV5("staged file flush failed");return;
    }
    v5_.stage->Close();
    FileBlockReader staged(v5_.stagePath);
    uint8_t finalSha[32];
    const auto beforeFinalHash=perf::Clock::now();
    const bool hashed=ComputeFileSha256(staged,finalSha);
    if(perf::Enabled()) perfFinalShaUs_+=perf::Us(beforeFinalHash,perf::Clock::now());
    if (!hashed) { FailV5("staged file SHA256 read failed");return; }
    if (std::memcmp(finalSha, done.sha256, 32) != 0) {
        RetryBadReconstruction(done.relPath);
        return;
    }
    // Revalidate the committed base after the long staged hash, before publication.
    FileIo base;
    bool exists = !v5_.basePath.empty() && base.OpenForRead(v5_.basePath);
    if (v5_.baseSize || !std::all_of(v5_.baseSha.begin(),v5_.baseSha.end(),
        [](uint8_t v){return v==0;})) {
        if (!exists || base.Size() != v5_.baseSize) {
            FailV5("base disappeared before commit");return;
        }
        base.Close();
        FileBlockReader r(v5_.basePath,false);
        uint8_t oldSha[32];
        if (!ComputeFileSha256(r, oldSha) ||
            std::memcmp(oldSha, v5_.baseSha.data(), 32) != 0) {
            FailV5("base changed before commit");return;
        }
    } else if (exists) { FailV5("base appeared before commit");return; }
    if (!v5_.destinationExistedAtStart &&
        GetFileAttributesW(v5_.destination.c_str()) != INVALID_FILE_ATTRIBUTES) {
        FailV5("version target unexpectedly appeared; refusing overwrite"); return;
    }
    // An operator may pause a HostKey while a large SHA-256 calculation is
    // running. Do not publish new data after such a pause.
    if (params_.hostKeyPolicy && params_.hostKeyPolicy->IsPaused(HostKey())) return;
    const bool sameRelayContent = params_.latestOnlyRelay && v5_.destinationExistedAtStart &&
        std::memcmp(finalSha, v5_.baseSha.data(), 32) == 0;
    const auto beforeCommit=perf::Clock::now();
    if(sameRelayContent&&!RestoreTimes(v5_.destination,done))return;
    if (sameRelayContent) FileIo::DeleteFileQuiet(v5_.stagePath);
    const bool committed = sameRelayContent || PublishTransferStage(v5_.stagePath, v5_.destination,
                                                 v5_.destinationExistedAtStart, done.sha256,done.times,true);
    if(perf::Enabled()) perfCommitUs_+=perf::Us(beforeCommit,perf::Clock::now());
    if (!committed) {
        FailV5("atomic version commit failed");return;
    }
    const uint64_t copied = v5_.copyBytes;
    const uint64_t stagedReuse = v5_.stagedBytes;
    const std::wstring savedPath = v5_.destination;
    const std::string savedRel = savedPath.size() > clientRoot_.size()+1
        ? WideToUtf8(savedPath.substr(clientRoot_.size()+1)) : v5_.path;
    if(!RememberVerified(v5_.destination,v5AdvertisedInstanceId_,done.finalSize,done.sha256))return;
    if(!sameRelayContent && !perf::QuietSuccess()) {
        auto line=compact_log::Done(v5_.path,v5_.finalSize,v5_.transferredBytes)+retention::CompletionUtc();
        if(savedRel!=v5_.path)line+=" saved="+compact_log::Quote(savedRel);
        if(perf::Enabled())line+=" ReusedBytes="+std::to_string(copied+stagedReuse)+
            " CopiedBytes="+std::to_string(copied)+" StagedReusedBytes="+std::to_string(stagedReuse);
        LogSession(LogLevel::Info,line);
    }
    const std::string committedPath = v5_.path;
    const std::wstring actualDestination = v5_.destination;
    v5_ = V5SessionState{};
    if (actualDestination.size() > clientRoot_.size() + 1)
        NotifyTreeUpdate(WideToUtf8(actualDestination.substr(clientRoot_.size() + 1)));
    else NotifyTreeUpdate(committedPath);
    SendCommitted(done, !sameRelayContent);
}

void ClientSession::HandleV5Unchanged(const std::vector<uint8_t>& payload) {
    FileDoneMsg done;
    if (!ReadCompletion(payload,sourceTimes_,done) ||
        !transferQueue_.Active() || transferQueue_.Active()->path != done.relPath ||
        v5AdvertisedPath_ != done.relPath || v5_.active ||
        done.finalSize != v5AdvertisedSize_ ||
        std::memcmp(done.sha256, v5AdvertisedSha_.data(), 32) != 0) {
        FailV5("invalid unchanged-file confirmation");return;
    }
    if (v5AdvertisedBasePath_.empty()) {
        FailV5("unchanged base unavailable"); return;
    }
    {
        FileBlockReader base(v5AdvertisedBasePath_, false);
        uint64_t size = 0;
        if (!base.TrySize(size) || size != done.finalSize) {
            FailV5("unchanged base unavailable"); return;
        }
        uint8_t sha[32];
        if (!ComputeFileSha256(base, sha) || std::memcmp(sha, done.sha256, 32) != 0) {
            FailV5("unchanged base SHA mismatch"); return;
        }
    }
    const bool newVersion = (sourceTimes_ && physicalIndex_ != 0) || _wcsicmp(v5AdvertisedDestination_.c_str(),
                                     v5AdvertisedBasePath_.c_str()) != 0;
    if (newVersion && v5AdvertisedLegacyAdoption_) {
        std::wstring logical;
        if (!PathSanitizer::Validate(clientRoot_,done.relPath,logical) ||
            !FileVersionStore::AdoptIdenticalLegacy(params_.serverRootUtf16,clientRoot_,logical,v5AdvertisedInstanceId_,metadataRoot_)) {
            FailV5("cannot adopt identical legacy generation"); return;
        }
        physicalIndex_=0;
        if(!RestoreTimes(logical,done))return;
        if(!RememberVerified(logical,v5AdvertisedInstanceId_,done.finalSize,done.sha256))return;
        NotifyTreeUpdate(done.relPath);
        SendCommitted(done,false);
        return;
    }
    if (newVersion) {
        if (!v5AdvertisedDestinationExisted_ &&
            GetFileAttributesW(v5AdvertisedDestination_.c_str()) != INVALID_FILE_ATTRIBUTES) {
            FailV5("unchanged version target collision"); return;
        }
        std::wstring tmp;
        if (!PrepareTransferStage(v5AdvertisedDestination_, true, tmp) ||
            !SeedTransferStage(v5AdvertisedBasePath_, tmp, OPEN_ALWAYS)) {
            FailV5("cannot copy identical content into new version"); return;
        }
        FileBlockReader staged(tmp);
        uint8_t stagedSha[32];
        if (!ComputeFileSha256(staged,stagedSha) ||
            std::memcmp(stagedSha,done.sha256,32) != 0 ||
            !PublishTransferStage(tmp, v5AdvertisedDestination_,
                                  v5AdvertisedDestinationExisted_, done.sha256,done.times,true)) {
            FailV5("cannot verify/commit identical new version");return;
        }
        const std::wstring relative =
            v5AdvertisedDestination_.substr(clientRoot_.size() + 1);
        NotifyTreeUpdate(WideToUtf8(relative));
    } else {
        if(!RestoreTimes(v5AdvertisedDestination_,done))return;
        NotifyTreeUpdate(done.relPath); // unchanged: deliberately no success log
    }
    if(!RememberVerified(v5AdvertisedDestination_,v5AdvertisedInstanceId_,done.finalSize,done.sha256))return;
    if(newVersion) LogSession(LogLevel::Info, compact_log::Done(done.relPath,done.finalSize,0)+retention::CompletionUtc()+" saved="+
        compact_log::Quote(WideToUtf8(v5AdvertisedDestination_.substr(clientRoot_.size()+1))));
    SendCommitted(done,newVersion);
}

} // namespace fsyn
