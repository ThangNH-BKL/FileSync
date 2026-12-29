#include "pch.h"
#include "ClientService.h"
#include "ClientCopyGuard.h"
#include "ClientEngine.h"
#include "SourceRootGuard.h"
#include "ExitAuthorization.h"
#include "UiNetworkPath.h"
#include "Util.h"
#include "WinSingleInstance.h"
#include <shellapi.h>
#include <sddl.h>
#include <future>
#include <map>
#include <set>
#include <system_error>

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")

namespace fsyn::client_service {
namespace {
using exe_copy::Handle;
constexpr wchar_t Parameters[] = L"SYSTEM\\CurrentControlSet\\Services\\FileSyncClient\\Parameters";
constexpr wchar_t SourcesKey[] = L"SYSTEM\\CurrentControlSet\\Services\\FileSyncClient\\Parameters\\Sources";
constexpr wchar_t ServicesKey[] = L"SYSTEM\\CurrentControlSet\\Services\\";
constexpr DWORD PipeTimeoutMs = 5000;
std::wstring workerId;

std::wstring WorkerName(std::wstring_view id) {
    return WorkerPrefix + std::wstring(id);
}

struct ServiceHandle {
    SC_HANDLE value;
    ~ServiceHandle() { if (value) CloseServiceHandle(value); }
};

DWORD RegistryString(HKEY key, const wchar_t* subkey, const wchar_t* name, std::wstring& result) {
    DWORD bytes = 0;
    LSTATUS error = RegGetValueW(key, subkey, name,
        RRF_RT_REG_SZ, nullptr, nullptr, &bytes);
    if (error != ERROR_SUCCESS) return error;
    if (bytes <= sizeof(wchar_t) || bytes > 32768 * sizeof(wchar_t)) return ERROR_INVALID_DATA;
    std::wstring data(bytes / sizeof(wchar_t), L'\0');
    error = RegGetValueW(key, subkey, name,
        RRF_RT_REG_SZ | RRF_ZEROONFAILURE, nullptr, data.data(), &bytes);
    if (error == ERROR_SUCCESS) {
        data.resize(bytes / sizeof(wchar_t) - 1);
        if (data.empty() || data.find(L'\0') != std::wstring::npos) return ERROR_INVALID_DATA;
        result = std::move(data);
    }
    return error;
}

bool PublishReady(const std::wstring& path,const std::wstring& id) {
    const auto text=std::to_string(GetCurrentProcessId())+"\n"+WideToUtf8(id)+"\n"+
        WideToUtf8(L"FileSyncManagedPathV1")+"\n";
    Handle file(CreateFileW(path.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,
        FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_WRITE_THROUGH,nullptr));
    if(!file)return false;
    DWORD done=0;
    if(WriteFile(file.h,text.data(),static_cast<DWORD>(text.size()),&done,nullptr)&&
       done==text.size() && FlushFileBuffers(file.h))return true;
    file.reset();
    DeleteFileW(path.c_str());
    return false;
}

DWORD LoadConfig(HKEY key, const wchar_t* subkey, ClientEngine::Config& config) {
    std::wstring ip, token;
    DWORD port = 0, bytes = sizeof(port);
    DWORD error = RegGetValueW(key, subkey, L"Port",
        RRF_RT_REG_DWORD, nullptr, &port, &bytes);
    if (error != ERROR_SUCCESS) return error;
    error = RegistryString(key, subkey, L"ServerIp", ip);
    if (error != ERROR_SUCCESS) return error;
    if (!ui_path::IsIpv4(ip) || port < 1 || port > 65535) return ERROR_INVALID_DATA;
    error = RegistryString(key, subkey, L"WatchRoot", config.watchRootUtf16);
    if (error != ERROR_SUCCESS) return error;
    error = RegistryString(key, subkey, L"QueueDirectory", config.queueDirectory);
    if (error != ERROR_SUCCESS) return error;
    error = RegistryString(key, subkey, L"LogDirectory", config.logDirectory);
    if (error != ERROR_SUCCESS) return error;
    if(!workerId.empty()){
        config.sourceId=WideToUtf8(workerId);
        DWORD enabled=0,pending=0;
        const auto number=[&](const wchar_t* field,DWORD& v){
            DWORD size=sizeof(v);
            auto rc=RegGetValueW(key,subkey,field,RRF_RT_REG_DWORD,nullptr,&v,&size);
            return rc==ERROR_FILE_NOT_FOUND || (rc==ERROR_SUCCESS&&v<=1);
        };
        if(!number(L"ManagerPending",pending)||pending||!number(L"ManagerEnabled",enabled))
            return ERROR_INVALID_DATA;
        // Keep the enrollment spelling, even after opting out. The physical
        // path may change; the peer binding and WAL namespace must not.
        error=RegistryString(key,subkey,L"StableWatchRoot",config.stableWatchRoot);
        if(error!=ERROR_SUCCESS && (enabled||error!=ERROR_FILE_NOT_FOUND))return error;
        if(!config.stableWatchRoot.empty()){
            exe_copy::Digest digest{};
            if(!exe_copy::RootDigest(config.stableWatchRoot,digest) ||
               _wcsicmp(exe_copy::Hex(digest.data(),digest.size()).c_str(),workerId.c_str())!=0)
                return ERROR_INVALID_DATA;
        }
        if(enabled){
            error=RegistryString(key,subkey,L"ManagerFolderId",config.managedFolderId);
            if(error!=ERROR_SUCCESS||config.managedFolderId.size()!=40 ||
                config.managedFolderId.find_first_not_of(L"0123456789ABCDEF")!=std::wstring::npos)return ERROR_INVALID_DATA;
            const auto path=JoinPath(config.logDirectory,L"manager.ready");
            config.publishReady=[path,id=workerId]{return PublishReady(path,id);};
        }
    }
    error = RegistryString(key, subkey, L"Token", token);
    if (error != ERROR_SUCCESS) return error;
    config.serverIp = WideToUtf8(ip);
    config.port = static_cast<uint16_t>(port);
    CStringA wireToken(token.c_str()); // Same Windows code-page encoding as desktop Client and Server.
    config.token.assign(wireToken.GetString(), wireToken.GetLength());
    SecureZeroMemory(wireToken.GetBuffer(), static_cast<size_t>(wireToken.GetLength()));
    wireToken.ReleaseBuffer(0);
    SecureZeroMemory(token.data(), token.size() * sizeof(wchar_t));
    return config.token.empty() || config.token.size() > 4096 ? ERROR_INVALID_DATA : ERROR_SUCCESS;
}

std::wstring PipeName(DWORD pid, bool multi = false) {
    return (multi ? L"\\\\.\\pipe\\FileSyncClient.Sources.v1." : L"\\\\.\\pipe\\FileSyncClient.Exit.v1.")
        + std::to_wstring(pid);
}

struct ExitRequest {
    wchar_t password[129]{};
    ~ExitRequest() { SecureZeroMemory(password, sizeof(password)); }
};

class PendingIo {
public:
    Handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    OVERLAPPED operation{};

    PendingIo() { operation.hEvent = event.h; }

    DWORD Complete(HANDLE file, BOOL immediate, DWORD& count, DWORD timeout, HANDLE stop = nullptr) {
        if (!immediate) {
            const DWORD error = GetLastError();
            if (error != ERROR_IO_PENDING) return error;
            HANDLE waits[] = {event.h, stop};
            const DWORD wait = WaitForMultipleObjects(stop ? 2 : 1, waits, FALSE, timeout);
            if (wait != WAIT_OBJECT_0) {
                const DWORD failure = wait == WAIT_TIMEOUT ? ERROR_TIMEOUT :
                    wait == WAIT_OBJECT_0 + 1 ? ERROR_OPERATION_ABORTED : GetLastError();
                CancelIoEx(file, &operation);
                GetOverlappedResult(file, &operation, &count, TRUE);
                return failure;
            }
        }
        return GetOverlappedResult(file, &operation, &count, FALSE) ? ERROR_SUCCESS : GetLastError();
    }
};

DWORD Transfer(HANDLE file, bool write, void* data, DWORD length, HANDLE stop = nullptr) {
    PendingIo io;
    if (!io.event) return GetLastError();
    DWORD count = 0;
    const BOOL immediate = write ? WriteFile(file, data, length, nullptr, &io.operation) :
        ReadFile(file, data, length, nullptr, &io.operation);
    const DWORD error = io.Complete(file, immediate, count, PipeTimeoutMs, stop);
    if (error != ERROR_SUCCESS) return error;
    return count == length ? ERROR_SUCCESS : ERROR_INVALID_DATA;
}

DWORD Listen(Handle& pipe, bool multi = false) {
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    // Local callers, including restricted desktop tokens, may authenticate.
    // The mask excludes FILE_CREATE_PIPE_INSTANCE. Remote clients and anonymous
    // tokens are rejected. The controller also verifies the SCM-assigned PID.
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(D;;GA;;;AN)(A;;GA;;;SY)(A;;GA;;;LS)(A;;GA;;;BA)(A;;0x12008B;;;WD)",
            SDDL_REVISION_1, &descriptor, nullptr)) return GetLastError();
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor, FALSE};
    pipe.reset(CreateNamedPipeW(PipeName(GetCurrentProcessId(), multi).c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, multi ? 64 * 1024u : sizeof(DWORD), multi ? 64 * 1024u : sizeof(ExitRequest::password), 0, &security));
    const DWORD error = pipe ? ERROR_SUCCESS : GetLastError();
    LocalFree(descriptor);
    return error;
}

DWORD Connect(HANDLE pipe, HANDLE stop) {
    PendingIo io;
    if (!io.event) return GetLastError();
    DWORD count = 0;
    const BOOL immediate = ConnectNamedPipe(pipe, &io.operation);
    if (!immediate && GetLastError() == ERROR_PIPE_CONNECTED) return ERROR_SUCCESS;
    return io.Complete(pipe, immediate, count, INFINITE, stop);
}

enum class StopReason { None, Windows, Password, Copy };

class HostedClient final : public IUiCallbacks {
public:
    HostedClient(HANDLE stop, const std::wstring& watchRoot) : stop_(stop), watchRoot_(watchRoot) {}
    void OnLog(LogLevel, const std::string&) override {}
    void OnConnState(ConnStateUi) override {}

    void OnClientExitForCopy(const exe_copy::Record& record) override {
        // ClientEngine already verified the authenticated TCP message. The
        // guard additionally binds the request to this image and SMB intent.
        if (reason_.load() == StopReason::None && guard.Accept(record, watchRoot_))
            RequestStop(StopReason::Copy);
    }

    void RequestStop(StopReason reason) {
        auto expected = StopReason::None;
        if (reason_.compare_exchange_strong(expected, reason)) SetEvent(stop_);
    }

    DWORD Serve(HANDLE pipe) {
        while (reason_.load() == StopReason::None) {
            DWORD error = Connect(pipe, stop_);
            if (error == ERROR_NO_DATA || error == ERROR_BROKEN_PIPE || error == ERROR_PIPE_NOT_CONNECTED) {
                DisconnectNamedPipe(pipe);
                continue;
            }
            if (error != ERROR_SUCCESS) return error;
            ExitRequest request;
            error = Transfer(pipe, false, request.password, sizeof(request.password), stop_);
            if (error == ERROR_SUCCESS) {
                const size_t length = wcsnlen_s(request.password, _countof(request.password));
                DWORD reply = length < _countof(request.password) && exit_authorization::CheckPassword(
                    std::wstring_view(request.password, length)) ? ERROR_SUCCESS : ERROR_INVALID_PASSWORD;
                SecureZeroMemory(request.password, sizeof(request.password));
                if (Transfer(pipe, true, &reply, sizeof(reply), stop_) == ERROR_SUCCESS) {
                    // DisconnectNamedPipe discards bytes the controller has
                    // not read. Wait for acknowledgment before disconnecting.
                    unsigned char acknowledged = 0;
                    Transfer(pipe, false, &acknowledged, sizeof(acknowledged), stop_);
                }
                // The controller polls SCM too, so a lost reply never makes it
                // report a successful stop before the service has stopped.
                if (reply == ERROR_SUCCESS) {
                    RequestStop(StopReason::Password);
                    return ERROR_SUCCESS;
                }
            }
            DisconnectNamedPipe(pipe);
        }
        return ERROR_SUCCESS;
    }

    StopReason Reason() const { return reason_.load(); }
    exe_copy::ClientCopyGuard guard;

private:
    HANDLE stop_;
    const std::wstring& watchRoot_;
    std::atomic<StopReason> reason_{StopReason::None};
};

struct ServiceContext {
    SERVICE_STATUS_HANDLE status = nullptr;
    HANDLE stop = nullptr;
    DWORD checkpoint = 0;

    void Report(DWORD state, DWORD error = ERROR_SUCCESS) {
        if (!status) return;
        SERVICE_STATUS value{};
        value.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
        value.dwCurrentState = state;
        value.dwWin32ExitCode = error;
        if (state == SERVICE_RUNNING) value.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
        if (state == SERVICE_START_PENDING || state == SERVICE_STOP_PENDING) {
            value.dwCheckPoint = ++checkpoint;
            value.dwWaitHint = 15000;
        }
        SetServiceStatus(status, &value);
    }
};

DWORD WINAPI ControlHandler(DWORD control, DWORD, void*, void* data) {
    auto& service = *static_cast<ServiceContext*>(data);
    if (control == SERVICE_CONTROL_STOP || control == SERVICE_CONTROL_SHUTDOWN) {
        SetEvent(service.stop);
        return ERROR_SUCCESS;
    }
    return control == SERVICE_CONTROL_INTERROGATE ? ERROR_SUCCESS : ERROR_CALL_NOT_IMPLEMENTED;
}

const char* StopDescription(StopReason reason) {
    if (reason == StopReason::Copy) return "Server copy EXE (Windows Service)";
    if (reason == StopReason::Password) return "authorized Exit (Windows Service)";
    return "Windows Service stop/shutdown";
}

DWORD FinishStop(ClientEngine& engine, HostedClient& host, ServiceContext& service) {
    service.Report(SERVICE_STOP_PENDING);
    const auto stop = [&] { engine.Stop(StopDescription(host.Reason())); };
    std::future<void> result;
    try { result = std::async(std::launch::async, stop); }
    catch (const std::system_error&) { stop(); }
    if (result.valid()) {
        while (result.wait_for(std::chrono::seconds(4)) == std::future_status::timeout)
            service.Report(SERVICE_STOP_PENDING);
        result.get();
    }
    const bool healthy = engine.LastDurableStopHealthy();
    if (host.Reason() != StopReason::Copy) host.guard.CancelAccepted();
    return healthy && host.guard.MarkStopped(healthy) ? ERROR_SUCCESS : ERROR_WRITE_FAULT;
}

DWORD RunClient(ServiceContext& service, const ClientEngine::Config& config, const std::wstring& directory) {
    if (directory.empty()) return ERROR_PATH_NOT_FOUND;
    Handle source(CreateFileW(config.watchRootUtf16.c_str(), FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!source) return GetLastError();
    source.reset();

    HostedClient host(service.stop, config.watchRootUtf16);
    if (!host.guard.Init(directory)) return ERROR_SHARING_VIOLATION;
    Handle pipe;
    const DWORD pipeError = Listen(pipe);
    if (pipeError != ERROR_SUCCESS) return pipeError;

    service.Report(SERVICE_START_PENDING);
    ClientEngine engine(config, &host);
    if (!engine.Start()) return ERROR_SERVICE_NOT_ACTIVE;
    service.Report(SERVICE_RUNNING);
    const DWORD serveError = host.Serve(pipe.h);
    host.RequestStop(StopReason::Windows);
    const DWORD stopError = FinishStop(engine, host, service);
    return stopError != ERROR_SUCCESS ? stopError :
        serveError == ERROR_OPERATION_ABORTED ? ERROR_SUCCESS : serveError;
}

// An enrollment writes a complete key before setting Published=1. Runtime
// commands never accept paths, credentials, or configuration from the pipe.
bool ValidSourceId(std::wstring_view id) {
    return !id.empty() && id.size() <= 64 &&
        std::all_of(id.begin(), id.end(), [](wchar_t c) {
            return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
                (c >= L'0' && c <= L'9') || c == L'_' || c == L'-';
        });
}

struct SourceConfig {
    std::wstring id;
    ClientEngine::Config config;
    DWORD error = ERROR_SUCCESS;
};

DWORD ReadSources(std::vector<SourceConfig>& configs) {
    HKEY handle = nullptr;
    const LSTATUS opened = RegOpenKeyExW(HKEY_LOCAL_MACHINE, SourcesKey, 0, KEY_READ, &handle);
    if (opened != ERROR_SUCCESS) return opened;
    const std::unique_ptr<std::remove_pointer_t<HKEY>, decltype(&RegCloseKey)> key(handle, RegCloseKey);
    for (DWORD index = 0;; ++index) {
        wchar_t name[256]{};
        DWORD chars = _countof(name);
        const LSTATUS found = RegEnumKeyExW(key.get(), index, name, &chars, nullptr, nullptr, nullptr, nullptr);
        if (found == ERROR_NO_MORE_ITEMS) break;
        if (found != ERROR_SUCCESS) return found;
        if (!ValidSourceId({name, chars})) continue;
        DWORD published = 0, bytes = sizeof(published);
        if (RegGetValueW(key.get(), name, L"Published", RRF_RT_REG_DWORD, nullptr, &published, &bytes)
                != ERROR_SUCCESS || published != 1) continue;
        if (configs.size() == MaxSources) return ERROR_TOO_MANY_NAMES;
        SourceConfig item;
        item.id.assign(name, chars);
        item.error = LoadConfig(key.get(), name, item.config);
        // A single bad entry is visible in the list and never prevents other
        // published sources from starting.
        if (item.error == ERROR_SUCCESS &&
            (item.config.watchRootUtf16.size() > MaxSourcePath ||
              exe_copy::NormalizeRoot(item.config.watchRootUtf16).empty()))
            item.error = ERROR_INVALID_DATA;
        item.config.centralManaged = true;
        configs.push_back(std::move(item));
    }
    return ERROR_SUCCESS;
}

enum class SourceCommand : DWORD { List = 1, Refresh, StopSelected, StartSelected, Exit };

struct SourceRequest {
    SourceCommand command{};
    DWORD count = 0;
    wchar_t ids[MaxSources][65]{};
    wchar_t password[129]{};
    ~SourceRequest() { SecureZeroMemory(password, sizeof(password)); }
};
struct SourceReply {
    DWORD error = ERROR_SUCCESS;
    DWORD count = 0;
};
struct SourceWire {
    wchar_t id[65]{};
    wchar_t watchRoot[MaxSourcePath + 1]{};
    wchar_t serverIp[16]{};
    DWORD port = 0;
    DWORD state = 0;
    DWORD error = 0;
    DWORD enabled = 0;
    DWORD running = 0;
};

enum class Work { None, Start, Disable, Shutdown };
struct WorkResult {
    DWORD error;
    bool enabled;
};

class ManagedSource final : public IUiCallbacks {
public:
    explicit ManagedSource(SourceConfig entry)
        : id_(std::move(entry.id)), config_(std::move(entry.config)), configError_(entry.error),
          error_(entry.error) {}

    void OnLog(LogLevel, const std::string&) override {}
    void OnConnState(ConnStateUi state) override { state_.store(state); }
    // One source must never stop the shared protected service or publish a
    // legacy Copy EXE receipt for a launcher.
    void OnClientExitForCopy(const exe_copy::Record&) override {}

    const std::wstring& Id() const { return id_; }
    const std::wstring& WatchRoot() const { return config_.watchRootUtf16; }
    bool Busy() const { return work_ != Work::None; }

    void BeginInitialStart() {
        if (configError_ != ERROR_SUCCESS) return;
        const auto marker = Marker();
        const DWORD attr = GetFileAttributesW(marker.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES) {
            if (attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) error_ = ERROR_INVALID_DATA;
            return;
        }
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND) {
            error_ = error;
            return;
        }
        enabled_ = true;
        Schedule(Work::Start);
    }

    void Schedule(Work work) {
        if (Busy()) return;
        if (configError_ != ERROR_SUCCESS) { error_ = configError_; return; }
        if (work == Work::Start && running_.load()) return;
        if (work == Work::Disable && !enabled_ && !running_.load()) return;
        if (work == Work::Shutdown && !engine_) return;
        work_ = work;
        error_ = ERROR_SUCCESS;
        try {
            pending_ = std::async(std::launch::async, [this, work, enabled = enabled_] {
                return Execute(work, enabled);
            });
        } catch (const std::system_error&) {
            // Resource exhaustion affects this source only.
            work_ = Work::None;
            error_ = ERROR_NOT_ENOUGH_MEMORY;
            if (work == Work::Shutdown) {
                try { error_ = Execute(work, enabled_).error; }
                catch (...) { error_ = ERROR_GEN_FAILURE; }
                shutdownError_ = error_;
            }
        }
    }

    void Poll() {
        if (!pending_.valid() || pending_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        try {
            const auto result = pending_.get();
            error_ = result.error;
            enabled_ = result.enabled;
        } catch (...) { error_ = ERROR_GEN_FAILURE; }
        if (work_ == Work::Shutdown) shutdownError_ = error_;
        work_ = Work::None;
    }

    SourceWire Snapshot() const {
        SourceWire wire;
        std::copy(id_.begin(), id_.end(), wire.id);
        if (config_.watchRootUtf16.size() <= MaxSourcePath)
            std::copy(config_.watchRootUtf16.begin(), config_.watchRootUtf16.end(), wire.watchRoot);
        auto ip = Utf8ToWide(config_.serverIp);
        if (ip.size() < std::size(wire.serverIp)) std::copy(ip.begin(), ip.end(), wire.serverIp);
        wire.port = config_.port;
        wire.state = static_cast<DWORD>(work_ == Work::Disable || work_ == Work::Shutdown ? ConnStateUi::Stopping :
            (work_ == Work::Start && !running_.load() ? ConnStateUi::Connecting : state_.load()));
        wire.error = error_;
        wire.enabled = enabled_;
        wire.running = running_.load();
        return wire;
    }

    DWORD Error() const { return error_; }
    DWORD ShutdownError() const { return shutdownError_; }
    void RejectConfig(DWORD error) { configError_ = error_ = error; }

private:
    std::wstring Marker() const { return JoinPath(config_.logDirectory, L"disabled"); }

    DWORD SetDisabled(bool disabled) {
        const auto marker = Marker();
        if (!disabled) {
            if (DeleteFileW(marker.c_str())) return ERROR_SUCCESS;
            const DWORD error = GetLastError();
            return error == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : error;
        }
        Handle file(CreateFileW(marker.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!file) {
            const DWORD error = GetLastError();
            if (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS) return error;
            return exe_copy::PlainPath(marker, false) ? ERROR_SUCCESS : ERROR_INVALID_DATA;
        }
        if (FlushFileBuffers(file.h)) return ERROR_SUCCESS;
        const DWORD error = GetLastError();
        file.reset();
        DeleteFileW(marker.c_str());
        return error;
    }

    DWORD StartEngine() {
        if(!config_.managedFolderId.empty()){
            // Allow a missing registered drive to return. Watcher and engine
            // verify the enrolled folder before accepting any data.
            const auto path=JoinPath(config_.logDirectory,L"manager.ready");
            if(!DeleteFileW(path.c_str())&&GetLastError()!=ERROR_FILE_NOT_FOUND)return GetLastError();
        }else{
            if(!exe_copy::PlainRoot(exe_copy::NormalizeRoot(config_.watchRootUtf16)))return ERROR_PATH_NOT_FOUND;
            const DWORD check=source_retry::ProbeDirectory(config_.watchRootUtf16,{});
            if(check!=ERROR_SUCCESS)return check;
        }
        auto next = std::make_unique<ClientEngine>(config_, this);
        if (!next->Start()) return ERROR_SERVICE_NOT_ACTIVE;
        engine_ = std::move(next);
        running_.store(true);
        return ERROR_SUCCESS;
    }

    DWORD StopEngine(Work reason) {
        if (!engine_) return ERROR_SUCCESS;
        engine_->Stop(reason == Work::Disable ? "authorized Stop selected (Windows Service)" :
            "Windows Service stop/shutdown");
        const bool healthy = engine_->LastDurableStopHealthy();
        engine_.reset();
        if(!config_.managedFolderId.empty())DeleteFileW(JoinPath(config_.logDirectory,L"manager.ready").c_str());
        running_.store(false);
        state_.store(ConnStateUi::Idle);
        return healthy ? ERROR_SUCCESS : ERROR_WRITE_FAULT;
    }

    WorkResult Execute(Work work, bool enabled) {
        if (work == Work::Shutdown) return {StopEngine(work), enabled};
        const bool start = work == Work::Start;
        const DWORD result = SetDisabled(!start);
        if (result != ERROR_SUCCESS) return {result, enabled};
        return {start ? StartEngine() : StopEngine(work), start};
    }

    std::wstring id_;
    ClientEngine::Config config_;
    DWORD configError_;
    DWORD error_;
    DWORD shutdownError_ = ERROR_SUCCESS;
    bool enabled_ = false;
    Work work_ = Work::None;
    std::atomic<ConnStateUi> state_{ConnStateUi::Idle};
    std::atomic<bool> running_{false};
    std::unique_ptr<ClientEngine> engine_;
    // Destroy first so worker callbacks cannot outlive this source.
    std::future<WorkResult> pending_;
};

class ManagedSources {
public:
    explicit ManagedSources(bool separateWorker = false) : separateWorker_(separateWorker) {}
    DWORD Reload() {
        std::vector<SourceConfig> configs;
        const DWORD error = ReadSources(configs);
        return error == ERROR_SUCCESS ? Add(std::move(configs)) : error;
    }

    DWORD Add(std::vector<SourceConfig> configs) {
        for (auto& config : configs) {
            if (sources_.count(config.id)) continue;
            if (sources_.size() == MaxSources) return ERROR_TOO_MANY_NAMES;
            auto source = std::make_unique<ManagedSource>(std::move(config));
            const auto canonical = exe_copy::NormalizeRoot(source->WatchRoot());
            for (const auto& [id, existing] : sources_) {
                const auto other = exe_copy::NormalizeRoot(existing->WatchRoot());
                if (!canonical.empty() && CompareStringOrdinal(canonical.c_str(), -1, other.c_str(), -1, TRUE) == CSTR_EQUAL)
                    source->RejectConfig(ERROR_ALREADY_EXISTS);
            }
            const auto id = source->Id();
            source->BeginInitialStart();
            sources_.emplace(id, std::move(source));
        }
        return ERROR_SUCCESS;
    }

    DWORD Handle(const SourceRequest& request, SourceReply& reply, std::vector<SourceWire>& rows) {
        for (auto& item : sources_) item.second->Poll();
        if (request.count > MaxSources) return ERROR_INVALID_DATA;
        switch (request.command) {
        case SourceCommand::List:
            if (request.count) return ERROR_INVALID_DATA;
            rows.reserve(sources_.size());
            for (const auto& item : sources_) rows.push_back(item.second->Snapshot());
            reply.count = static_cast<DWORD>(rows.size());
            return ERROR_SUCCESS;
        case SourceCommand::Refresh:
            return request.count ? ERROR_INVALID_DATA : separateWorker_ ? ERROR_SUCCESS : Reload();
        case SourceCommand::StopSelected:
        case SourceCommand::StartSelected:
        case SourceCommand::Exit:
            break;
        default:
            return ERROR_INVALID_DATA;
        }
        const size_t length = wcsnlen_s(request.password, _countof(request.password));
        if (length == _countof(request.password) ||
            !exit_authorization::CheckPassword({request.password, length}))
            return ERROR_INVALID_PASSWORD;
        if (request.command == SourceCommand::Exit) return request.count ? ERROR_INVALID_DATA : ERROR_SUCCESS;
        if (!request.count) return ERROR_INVALID_PARAMETER;
        std::set<ManagedSource*> selection;
        for (DWORD i = 0; i < request.count; ++i) {
            const size_t chars = wcsnlen_s(request.ids[i], std::size(request.ids[i]));
            const std::wstring id(request.ids[i], chars);
            if (!ValidSourceId(id)) return ERROR_INVALID_DATA;
            const auto target = sources_.find(id);
            if (target == sources_.end()) return ERROR_NOT_FOUND;
            if (target->second->Busy()) return ERROR_BUSY;
            selection.insert(target->second.get());
        }
        const Work work = request.command == SourceCommand::StartSelected ? Work::Start : Work::Disable;
        for (const auto target : selection) target->Schedule(work);
        return ERROR_SUCCESS;
    }

    DWORD Serve(HANDLE pipe, HANDLE stop) {
        for (;;) {
            DWORD error = Connect(pipe, stop);
            if (error == ERROR_NO_DATA || error == ERROR_BROKEN_PIPE || error == ERROR_PIPE_NOT_CONNECTED) {
                DisconnectNamedPipe(pipe);
                continue;
            }
            if (error != ERROR_SUCCESS) return error;
            SourceRequest request;
            bool exit = false;
            bool stoppedSelected = false;
            if (Transfer(pipe, false, &request, sizeof(request), stop) == ERROR_SUCCESS) {
                SourceReply reply;
                std::vector<SourceWire> rows;
                reply.error = Handle(request, reply, rows);
                SecureZeroMemory(request.password, sizeof(request.password));
                exit = reply.error == ERROR_SUCCESS && request.command == SourceCommand::Exit;
                stoppedSelected = reply.error == ERROR_SUCCESS && separateWorker_ &&
                    request.command == SourceCommand::StopSelected;
                error = Transfer(pipe, true, &reply, sizeof(reply), stop);
                for (auto& row : rows) {
                    if (error != ERROR_SUCCESS) break;
                    error = Transfer(pipe, true, &row, sizeof(row), stop);
                }
                if (error == ERROR_SUCCESS) {
                    unsigned char acknowledged = 0;
                    Transfer(pipe, false, &acknowledged, sizeof(acknowledged), stop);
                }
            }
            DisconnectNamedPipe(pipe);
            if (exit) return ERROR_SUCCESS;
            if (stoppedSelected && sources_.size() == 1) {
                auto& source = *sources_.begin()->second;
                while (source.Busy() && WaitForSingleObject(stop, 25) == WAIT_TIMEOUT) source.Poll();
                if (WaitForSingleObject(stop, 0) == WAIT_OBJECT_0) return ERROR_SUCCESS;
                if (!source.Busy() && source.Error() == ERROR_SUCCESS) return ERROR_SUCCESS;
            }
        }
    }

    DWORD Finish(ServiceContext& service) {
        service.Report(SERVICE_STOP_PENDING);
        auto wait = [&] {
            auto lastReport = GetTickCount64();
            for (;;) {
                bool pending = false;
                for (const auto& item : sources_) {
                    item.second->Poll();
                    pending = pending || item.second->Busy();
                }
                if (!pending) break;
                if (GetTickCount64() - lastReport >= 4000) {
                    service.Report(SERVICE_STOP_PENDING);
                    lastReport = GetTickCount64();
                }
                Sleep(25);
            }
        };
        wait(); // finish accepted Start/Stop operations before whole-service stop
        for (const auto& item : sources_) item.second->Schedule(Work::Shutdown);
        wait();
        DWORD error = ERROR_SUCCESS;
        for (const auto& item : sources_) {
            if (item.second->ShutdownError() != ERROR_SUCCESS) error = item.second->ShutdownError();
            else if (item.second->Error() == ERROR_WRITE_FAULT) error = ERROR_WRITE_FAULT;
        }
        return error;
    }

private:
    std::map<std::wstring, std::unique_ptr<ManagedSource>> sources_;
    bool separateWorker_;
};

DWORD RunManaged(ServiceContext& service, std::vector<SourceConfig> configs, bool separateWorker = false) {
    Handle pipe;
    const DWORD pipeError = Listen(pipe, true);
    if (pipeError != ERROR_SUCCESS) return pipeError;
    ManagedSources hosted(separateWorker);
    const DWORD loaded = hosted.Add(std::move(configs));
    if (loaded != ERROR_SUCCESS) return loaded;
    service.Report(SERVICE_RUNNING);
    const DWORD error = hosted.Serve(pipe.h, service.stop);
    const DWORD stopped = hosted.Finish(service);
    return stopped != ERROR_SUCCESS ? stopped : error == ERROR_OPERATION_ABORTED ? ERROR_SUCCESS : error;
}

void WINAPI ServiceMain(DWORD, wchar_t**) {
    Handle stop(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const DWORD eventError = stop ? ERROR_SUCCESS : GetLastError();
    // The dispatcher may still be serving an SCM callback as ServiceMain ends.
    static ServiceContext service;
    service.stop = stop.release();
    const auto name = workerId.empty() ? std::wstring(Name) : WorkerName(workerId);
    service.status = RegisterServiceCtrlHandlerExW(name.c_str(), ControlHandler, &service);
    if (!service.status) return;
    service.Report(SERVICE_START_PENDING);
    DWORD error = eventError;
    if (error == ERROR_SUCCESS) {
        try {
            std::vector<SourceConfig> configs;
            if (!workerId.empty()) {
                SourceConfig item;
                item.id = workerId;
                const auto parameters = ServicesKey + name + L"\\Parameters";
                error = LoadConfig(HKEY_LOCAL_MACHINE, parameters.c_str(), item.config);
                if (error == ERROR_SUCCESS) {
                    item.config.centralManaged = true;
                    configs.push_back(std::move(item));
                    error = RunManaged(service, std::move(configs), true);
                }
            } else {
            error = ReadSources(configs);
            if (error == ERROR_SUCCESS) error = RunManaged(service, std::move(configs));
            else if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
                ClientEngine::Config config;
                error = LoadConfig(HKEY_LOCAL_MACHINE, Parameters, config);
                if (error == ERROR_SUCCESS)
                    error = RunClient(service, config, LocalDirectory(win_instance::ExecutableDirectory()));
            }
            }
        }
        catch (...) { error = ERROR_GEN_FAILURE; }
    }
    service.Report(SERVICE_STOPPED, error);
}

DWORD SendExit(DWORD serverPid, std::wstring_view password) {
    Handle pipe(CreateFileW(PipeName(serverPid).c_str(), GENERIC_READ | FILE_WRITE_DATA,
        0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
    if (!pipe) return GetLastError();
    ULONG ownerPid = 0;
    if (!GetNamedPipeServerProcessId(pipe.h, &ownerPid)) return GetLastError();
    if (ownerPid != serverPid) return ERROR_ACCESS_DENIED;

    ExitRequest request;
    password.copy(request.password, password.size());
    const DWORD writeError = Transfer(pipe.h, true, request.password, sizeof(request.password));
    SecureZeroMemory(request.password, sizeof(request.password));
    if (writeError != ERROR_SUCCESS) return writeError;
    DWORD reply = ERROR_GEN_FAILURE;
    const DWORD readError = Transfer(pipe.h, false, &reply, sizeof(reply));
    if (readError == ERROR_SUCCESS) {
        unsigned char acknowledged = 1;
        Transfer(pipe.h, true, &acknowledged, sizeof(acknowledged));
    }
    return readError == ERROR_SUCCESS ? reply : readError;
}

DWORD SendSourceCommand(DWORD serverPid, SourceCommand command, std::wstring_view password,
                        const std::vector<std::wstring>& ids, std::vector<SourceStatus>* sources = nullptr) {
    if (ids.size() > MaxSources) return ERROR_INVALID_PARAMETER;
    if (password.size() > 128) return ERROR_INVALID_PASSWORD;
    SourceRequest request;
    request.command = command;
    request.count = static_cast<DWORD>(ids.size());
    for (size_t i = 0; i < ids.size(); ++i) {
        if (!ValidSourceId(ids[i])) return ERROR_INVALID_PARAMETER;
        std::copy(ids[i].begin(), ids[i].end(), request.ids[i]);
    }

    const auto name = PipeName(serverPid, true);
    const auto connect = [&] {
        return CreateFileW(name.c_str(), GENERIC_READ | FILE_WRITE_DATA, 0, nullptr, OPEN_EXISTING,
            FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
    };
    Handle pipe(connect());
    if (!pipe && GetLastError() == ERROR_PIPE_BUSY && WaitNamedPipeW(name.c_str(), 2000))
        pipe.reset(connect());
    if (!pipe) return GetLastError();
    ULONG ownerPid = 0;
    if (!GetNamedPipeServerProcessId(pipe.h, &ownerPid)) return GetLastError();
    if (ownerPid != serverPid) return ERROR_ACCESS_DENIED;

    password.copy(request.password, password.size());
    DWORD error = Transfer(pipe.h, true, &request, sizeof(request));
    SecureZeroMemory(request.password, sizeof(request.password));
    if (error != ERROR_SUCCESS) return error;
    SourceReply reply;
    error = Transfer(pipe.h, false, &reply, sizeof(reply));
    if (error != ERROR_SUCCESS) return error;
    if (reply.count > MaxSources || (reply.count && (!sources || reply.error != ERROR_SUCCESS)))
        return ERROR_INVALID_DATA;

    std::vector<SourceStatus> rows;
    for (DWORD i = 0; i < reply.count; ++i) {
        SourceWire row;
        error = Transfer(pipe.h, false, &row, sizeof(row));
        if (error != ERROR_SUCCESS) return error;
        const auto idLength = wcsnlen_s(row.id, std::size(row.id));
        const auto rootLength = wcsnlen_s(row.watchRoot, std::size(row.watchRoot));
        const auto ipLength = wcsnlen_s(row.serverIp, std::size(row.serverIp));
        if (!ValidSourceId({row.id, idLength}) || rootLength == std::size(row.watchRoot) ||
            ipLength == std::size(row.serverIp) || row.port > 65535 ||
            row.state > static_cast<DWORD>(ConnStateUi::Stopping) || row.enabled > 1 || row.running > 1)
            return ERROR_INVALID_DATA;
        rows.push_back({std::wstring(row.id, idLength), std::wstring(row.watchRoot, rootLength),
            static_cast<ConnStateUi>(row.state), row.error, row.enabled != 0, row.running != 0,
            std::wstring(row.serverIp, ipLength), static_cast<uint16_t>(row.port)});
    }
    unsigned char acknowledged = 1;
    Transfer(pipe.h, true, &acknowledged, sizeof(acknowledged));
    if (sources && reply.error == ERROR_SUCCESS) *sources = std::move(rows);
    return reply.error;
}

DWORD SendActiveCommand(SourceCommand command, std::wstring_view password, const std::vector<std::wstring>& ids,
                        std::vector<SourceStatus>* sources = nullptr) {
    SERVICE_STATUS_PROCESS status{};
    const DWORD error = Query(status);
    if (error != ERROR_SUCCESS) return error;
    if (status.dwCurrentState != SERVICE_RUNNING || !status.dwProcessId) return ERROR_SERVICE_NOT_ACTIVE;
    return SendSourceCommand(status.dwProcessId, command, password, ids, sources);
}
}

DWORD RunDispatcher(std::wstring_view sourceId) {
    if (!sourceId.empty() && !ValidSourceId(sourceId)) return ERROR_INVALID_PARAMETER;
    workerId = sourceId;
    auto name = sourceId.empty() ? std::wstring(Name) : WorkerName(sourceId);
    SERVICE_TABLE_ENTRYW table[] = {{name.data(), ServiceMain}, {nullptr, nullptr}};
    return StartServiceCtrlDispatcherW(table) ? ERROR_SUCCESS : GetLastError();
}

std::wstring LocalDirectory(std::wstring directory) {
    if (directory.rfind(L"\\\\?\\", 0) == 0) directory.erase(0, 4);
    return exe_copy::NormalizeRoot(std::move(directory));
}

bool CopyBlocksController(const std::wstring& directory) {
    Handle guard(CreateFileW(exe_copy::GuardPath(directory).c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (guard) return false;
    const DWORD error = GetLastError();
    return error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION;
}

bool OwnsDirectory(const std::wstring& directory) {
    if (directory.empty()) return false;
    ServiceHandle manager{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)};
    if (!manager.value) return false;
    ServiceHandle service{OpenServiceW(manager.value, Name, SERVICE_QUERY_CONFIG)};
    if (!service.value) return false;
    DWORD bytes = 0;
    QueryServiceConfigW(service.value, nullptr, 0, &bytes);
    if (!bytes) return false;
    std::vector<unsigned char> buffer(bytes);
    auto* config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buffer.data());
    if (!QueryServiceConfigW(service.value, config, bytes, &bytes)) return false;
    int argc = 0;
    wchar_t** args = CommandLineToArgvW(config->lpBinaryPathName, &argc);
    bool owns = false;
    if (args && argc == 2 && wcscmp(args[1], L"--service") == 0) {
        const auto configured = instance_identity::NormalizeDirectory(args[0]);
        const auto prefix = instance_identity::NormalizeDirectory(directory) + L"\\";
        owns = configured == prefix + L"fileclient.exe" || configured == prefix + L"fileclientcontrol.exe";
    }
    if (args) LocalFree(args);
    return owns;
}

DWORD Query(SERVICE_STATUS_PROCESS& status) {
    ServiceHandle manager{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)};
    if (!manager.value) return GetLastError();
    ServiceHandle service{OpenServiceW(manager.value, Name, SERVICE_QUERY_STATUS)};
    if (!service.value) return GetLastError();
    DWORD bytes = 0;
    return QueryServiceStatusEx(service.value, SC_STATUS_PROCESS_INFO,
        reinterpret_cast<BYTE*>(&status), sizeof(status), &bytes) ? ERROR_SUCCESS : GetLastError();
}

DWORD Start() {
    ServiceHandle manager{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)};
    if (!manager.value) return GetLastError();
    ServiceHandle service{OpenServiceW(manager.value, Name, SERVICE_START)};
    if (!service.value) return GetLastError();
    if (StartServiceW(service.value, 0, nullptr)) return ERROR_SUCCESS;
    const DWORD error = GetLastError();
    return error == ERROR_SERVICE_ALREADY_RUNNING ? ERROR_SUCCESS : error;
}

namespace {
struct WorkerStatus {
    std::wstring id;
    SERVICE_STATUS_PROCESS status{};
};

DWORD ListWorkers(std::vector<WorkerStatus>& workers) {
    ServiceHandle manager{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE)};
    if (!manager.value) return GetLastError();
    DWORD next = 0;
    std::vector<BYTE> page(256 * 1024);
    for (;;) {
        DWORD bytes = 0, count = 0;
        const BOOL complete = EnumServicesStatusExW(manager.value, SC_ENUM_PROCESS_INFO,
            SERVICE_WIN32_OWN_PROCESS, SERVICE_STATE_ALL, page.data(),
            static_cast<DWORD>(page.size()), &bytes, &count, &next, nullptr);
        if (!complete && GetLastError() != ERROR_MORE_DATA) return GetLastError();
        const auto items = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(page.data());
        for (DWORD i = 0; i < count; ++i) {
            const std::wstring_view name(items[i].lpServiceName);
            const std::wstring_view prefix(WorkerPrefix);
            if (name.substr(0, prefix.size()) != prefix || !ValidSourceId(name.substr(prefix.size()))) continue;
            workers.push_back({std::wstring(name.substr(prefix.size())), items[i].ServiceStatusProcess});
        }
        if (complete) return ERROR_SUCCESS;
    }
}

DWORD StartWorker(const std::wstring& id, SERVICE_STATUS_PROCESS& status) {
    ServiceHandle manager{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)};
    if (!manager.value) return GetLastError();
    ServiceHandle service{OpenServiceW(manager.value, WorkerName(id).c_str(), SERVICE_START | SERVICE_QUERY_STATUS)};
    if (!service.value) return GetLastError();
    if (!StartServiceW(service.value, 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING)
        return GetLastError();
    const auto deadline = GetTickCount64() + 10000;
    do {
        DWORD bytes = 0;
        if (!QueryServiceStatusEx(service.value, SC_STATUS_PROCESS_INFO,
                reinterpret_cast<BYTE*>(&status), sizeof(status), &bytes)) return GetLastError();
        if (status.dwCurrentState == SERVICE_RUNNING) return ERROR_SUCCESS;
        if (status.dwCurrentState == SERVICE_STOPPED)
            return status.dwWin32ExitCode ? status.dwWin32ExitCode : ERROR_SERVICE_NOT_ACTIVE;
        Sleep(100);
    } while (GetTickCount64() < deadline);
    return ERROR_TIMEOUT;
}

DWORD ChangeSelected(std::wstring_view password, const std::vector<std::wstring>& ids, bool start) {
    if (!exit_authorization::CheckPassword(password)) return ERROR_INVALID_PASSWORD;
    if (ids.empty()) return ERROR_INVALID_PARAMETER;
    std::vector<WorkerStatus> workers;
    const DWORD error = ListWorkers(workers);
    if (error != ERROR_SUCCESS) return error;
    const auto action = start ? SourceCommand::StartSelected : SourceCommand::StopSelected;
    if (workers.empty()) return SendActiveCommand(action, password, ids);
    std::vector<WorkerStatus*> selection;
    for (const auto& id : ids) {
        const auto item = std::find_if(workers.begin(), workers.end(),
            [&](const auto& worker) { return worker.id == id; });
        if (item == workers.end()) return ERROR_NOT_FOUND;
        if (std::find(selection.begin(), selection.end(), &*item) == selection.end()) selection.push_back(&*item);
    }
    DWORD firstError = ERROR_SUCCESS;
    for (auto* worker : selection) {
        // A different Control window may be draining this service. Don't
        // turn its temporary stop into a manual stop or start it mid-commit.
        // The maintenance helper rechecks SCM + the disabled marker too.
        const auto gateName = L"Global\\FileSyncClient_Managing_" + worker->id;
        exe_copy::Handle gate(OpenMutexW(SYNCHRONIZE, FALSE, gateName.c_str()));
        if (gate || GetLastError() != ERROR_FILE_NOT_FOUND) {
            if (firstError == ERROR_SUCCESS) firstError = ERROR_BUSY;
            continue;
        }
        auto& status = worker->status;
        DWORD result = ERROR_SUCCESS;
        if (start && status.dwCurrentState != SERVICE_RUNNING) result = StartWorker(worker->id, status);
        if (result == ERROR_SUCCESS && status.dwCurrentState == SERVICE_RUNNING && status.dwProcessId)
            result = SendSourceCommand(status.dwProcessId, action, password, {worker->id}, nullptr);
        else if (result == ERROR_SUCCESS && status.dwCurrentState != SERVICE_STOPPED)
            result = ERROR_BUSY;
        if (firstError == ERROR_SUCCESS && result != ERROR_SUCCESS) firstError = result;
    }
    return firstError;
}
}

DWORD RequestExit(std::wstring_view password) {
    if (password.empty() || password.size() > 128) return ERROR_INVALID_PASSWORD;
    SERVICE_STATUS_PROCESS status{};
    const DWORD error = Query(status);
    if (error != ERROR_SUCCESS) return error;
    if (status.dwCurrentState != SERVICE_RUNNING || !status.dwProcessId) return ERROR_SERVICE_NOT_ACTIVE;
    const DWORD managed = SendSourceCommand(status.dwProcessId, SourceCommand::Exit, password, {});
    return managed == ERROR_FILE_NOT_FOUND || managed == ERROR_PATH_NOT_FOUND ?
        SendExit(status.dwProcessId, password) : managed;
}

// Use the local published inventory even if the service cannot currently
// start. Never query a running worker over IPC while holding Enrollment.
DWORD RegisteredPaths(std::vector<SourceStatus>& sources, bool tolerateOtherErrors) {
    sources.clear();
    std::vector<WorkerStatus> workers;
    if (const auto error = ListWorkers(workers)) return error;
    for (const auto& worker : workers) {
        SourceStatus row;
        row.id = worker.id;
        const auto key = ServicesKey + WorkerName(worker.id) + L"\\SourceDisplay";
        if (const auto error = RegistryString(HKEY_LOCAL_MACHINE, key.c_str(), L"WatchRoot", row.watchRoot)) {
            if (tolerateOtherErrors) continue;
            return error;
        }
        sources.push_back(std::move(row));
    }
    return ERROR_SUCCESS;
}

DWORD ListSources(std::vector<SourceStatus>& sources) {
    sources.clear();
    std::vector<WorkerStatus> workers;
    const DWORD error = ListWorkers(workers);
    if (error != ERROR_SUCCESS) return error;
    if (workers.empty()) {
        const auto legacy = SendActiveCommand(SourceCommand::List, {}, {}, &sources);
        return legacy == ERROR_SERVICE_DOES_NOT_EXIST || legacy == ERROR_SERVICE_NOT_ACTIVE ? ERROR_SUCCESS : legacy;
    }
    for (const auto& worker : workers) {
        const auto& state = worker.status;
        std::vector<SourceStatus> live;
        if (state.dwCurrentState == SERVICE_RUNNING && state.dwProcessId &&
            SendSourceCommand(state.dwProcessId, SourceCommand::List, {}, {}, &live) == ERROR_SUCCESS &&
            live.size() == 1 && live.front().id == worker.id) {
            sources.push_back(std::move(live.front()));
            continue;
        }
        SourceStatus row;
        row.id = worker.id;
        const auto key = ServicesKey + WorkerName(worker.id) + L"\\SourceDisplay";
        if (RegistryString(HKEY_LOCAL_MACHINE, key.c_str(), L"WatchRoot", row.watchRoot) != ERROR_SUCCESS)
            row.watchRoot = WorkerName(worker.id);
        RegistryString(HKEY_LOCAL_MACHINE, key.c_str(), L"ServerIp", row.serverIp);
        DWORD port = 0, bytes = sizeof(port);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"Port", RRF_RT_REG_DWORD,
                nullptr, &port, &bytes) == ERROR_SUCCESS && port <= 65535) row.port = static_cast<uint16_t>(port);
        row.enabled = state.dwCurrentState != SERVICE_STOPPED;
        row.running = state.dwCurrentState == SERVICE_RUNNING;
        row.state = state.dwCurrentState == SERVICE_STOP_PENDING ? ConnStateUi::Stopping : ConnStateUi::Idle;
        if (state.dwCurrentState == SERVICE_STOPPED) row.error = state.dwWin32ExitCode;
        sources.push_back(std::move(row));
    }
    std::sort(sources.begin(), sources.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    return ERROR_SUCCESS;
}

DWORD RefreshSources() {
    return SendActiveCommand(SourceCommand::Refresh, {}, {});
}

DWORD RequestStop(std::wstring_view password, const std::vector<std::wstring>& ids) {
    return ChangeSelected(password, ids, false);
}

DWORD RequestStart(std::wstring_view password, const std::vector<std::wstring>& ids) {
    return ChangeSelected(password, ids, true);
}

DWORD CheckWorkersStopped() {
    std::vector<WorkerStatus> workers;
    if (const auto error = ListWorkers(workers)) return error;
    if (workers.empty()) return ERROR_SERVICE_DOES_NOT_EXIST;
    for (const auto& worker : workers)
        if (worker.status.dwCurrentState != SERVICE_STOPPED) return ERROR_SERVICE_CANNOT_ACCEPT_CTRL;
    return ERROR_SUCCESS;
}

DWORD ListStoppedClientFolders(std::vector<SourceStatus>& sources) {
    sources.clear();
    std::vector<WorkerStatus> workers;
    if (const auto error = ListWorkers(workers)) return error;
    for (const auto& worker : workers) {
        if (worker.status.dwCurrentState != SERVICE_STOPPED) continue;
        SourceStatus source;
        source.id = worker.id;
        const auto key = ServicesKey + WorkerName(worker.id) + L"\\SourceDisplay";
        source.error = RegistryString(HKEY_LOCAL_MACHINE, key.c_str(), L"WatchRoot", source.watchRoot);
        sources.push_back(std::move(source));
    }
    return ERROR_SUCCESS;
}

// Only a previously authorized move can explain a registration whose ID
// differs from the path digest. A copied identity file alone is insufficient.
DWORD VerifyUpdateFolder(const std::wstring& id,const std::wstring& folder) {
    if(!ValidSourceId(id))return ERROR_INVALID_PARAMETER;
    const auto key=ServicesKey+WorkerName(id)+L"\\Parameters";
    const auto matches=[&](const std::wstring& entry){
        exe_copy::Digest digest{};
        return exe_copy::RootDigest(entry,digest) &&
            _wcsicmp(exe_copy::Hex(digest.data(),digest.size()).c_str(),id.c_str())==0;
    };
    if(matches(folder) && GetFileAttributesW(JoinPath(folder,L".FileSyncIdentity").c_str())==INVALID_FILE_ATTRIBUTES &&
       GetLastError()==ERROR_FILE_NOT_FOUND)return ERROR_SUCCESS;
    std::wstring stable,physical,fingerprint;
    const auto read=[&](const wchar_t* field,std::wstring& result){
        return RegistryString(HKEY_LOCAL_MACHINE,key.c_str(),field,result);
    };
    if(const auto e=read(L"StableWatchRoot",stable))return e;
    if(const auto e=read(L"WatchRoot",physical))return e;
    if(const auto e=read(L"ManagerFolderId",fingerprint))return e;
    if(!matches(stable)||fingerprint.size()!=40 ||
       _wcsicmp(exe_copy::NormalizeRoot(physical).c_str(),folder.c_str())!=0)return ERROR_BAD_PATHNAME;
    for(const auto field:{L"ManagerPending",L"ManagerJournal"}){
        DWORD value=0,size=sizeof(value);
        const auto error=RegGetValueW(HKEY_LOCAL_MACHINE,key.c_str(),field,RRF_RT_REG_DWORD,nullptr,&value,&size);
        if(error!=ERROR_FILE_NOT_FOUND && (error||value))return ERROR_BUSY;
    }
    return source_retry::ProbeDirectory(folder,fingerprint,std::string(id.begin(),id.end()));
}

DWORD CheckWorkerStopped(const std::wstring& id) {
    ServiceHandle manager{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)};
    if (!manager.value) return GetLastError();
    ServiceHandle service{OpenServiceW(manager.value, WorkerName(id).c_str(), SERVICE_QUERY_STATUS)};
    if (!service.value) return GetLastError();
    SERVICE_STATUS_PROCESS status{};
    DWORD bytes = 0;
    if (!QueryServiceStatusEx(service.value, SC_STATUS_PROCESS_INFO,
        reinterpret_cast<BYTE*>(&status), sizeof(status), &bytes)) return GetLastError();
    return status.dwCurrentState == SERVICE_STOPPED ? ERROR_SUCCESS : ERROR_SERVICE_CANNOT_ACCEPT_CTRL;
}

DWORD VerifyWorkerReady(std::wstring_view sourceId) {
    if (!ValidSourceId(sourceId)) return ERROR_INVALID_PARAMETER;
    ServiceHandle manager{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)};
    if (!manager.value) return GetLastError();
    ServiceHandle service{OpenServiceW(manager.value, WorkerName(sourceId).c_str(), SERVICE_QUERY_STATUS)};
    if (!service.value) return GetLastError();
    SERVICE_STATUS_PROCESS state{};
    DWORD bytes = 0;
    if (!QueryServiceStatusEx(service.value, SC_STATUS_PROCESS_INFO,
        reinterpret_cast<BYTE*>(&state), sizeof(state), &bytes)) return GetLastError();
    if (state.dwCurrentState != SERVICE_RUNNING || !state.dwProcessId) return ERROR_SERVICE_NOT_ACTIVE;
    std::vector<SourceStatus> rows;
    const auto error = SendSourceCommand(state.dwProcessId, SourceCommand::List, {}, {}, &rows);
    if (error != ERROR_SUCCESS) return error;
    if (rows.size() != 1 || rows.front().id != sourceId) return ERROR_INVALID_DATA;
    if (rows.front().error != ERROR_SUCCESS) return rows.front().error;
    return !rows.front().enabled || rows.front().running ? ERROR_SUCCESS : ERROR_NOT_READY;
}
}
