#include "pch.h"
#include "ManagedUpdateTransaction.h"
#include "ClientService.h"
#include "ExeCopyWin.h"
#include "ServiceInstaller.h"

#include <limits>
#include <new>
#include <optional>
#include <set>

namespace fsyn::managed_update {
namespace {

constexpr size_t JobLength = 32;
constexpr size_t WorkerIdLength = 64;
constexpr size_t MaxWorkerCount = (std::numeric_limits<uint16_t>::max)();
constexpr size_t WorkerRecordLength = WorkerIdLength + 2;
constexpr size_t JournalHeaderLength = 8 + 1 + sizeof(DWORD) + sizeof(uint16_t) + JobLength + 3 * exe_copy::Digest{}.size();
constexpr std::array<BYTE, 8> JournalMagic{'F', 'S', 'U', 'P', 'D', '0', '0', '4'};

enum class Phase : BYTE { Applying = 1, Committed = 2, RolledBack = 3 };

struct WorkerSnapshot {
    std::wstring id;
    DWORD startup = SERVICE_DEMAND_START;
    bool running = false;
    bool delayed = false;
};

struct Journal {
    std::wstring job;
    exe_copy::Digest previous{};
    exe_copy::Digest staged{};
    exe_copy::Digest previousController{}; // Zero for a worker-only transaction.
    std::vector<WorkerSnapshot> workers;
    Phase phase = Phase::Applying;
    DWORD error = ERROR_SUCCESS;
};

struct Failure { DWORD code; };

void Require(BOOL success) {
    if (!success) {
        const DWORD error = GetLastError();
        throw Failure{error ? error : ERROR_GEN_FAILURE};
    }
}

void Check(DWORD error) {
    if (error != ERROR_SUCCESS) throw Failure{error};
}

template <typename Action>
DWORD Try(Action action) {
    try { action(); }
    catch (const Failure& failure) { return failure.code; }
    catch (const std::bad_alloc&) { return ERROR_OUTOFMEMORY; }
    catch (...) { return ERROR_GEN_FAILURE; }
    return ERROR_SUCCESS;
}

class ServiceHandle {
public:
    explicit ServiceHandle(SC_HANDLE value) : value_(value) { Require(value_ != nullptr); }
    ~ServiceHandle() { CloseServiceHandle(value_); }
    ServiceHandle(const ServiceHandle&) = delete;
    ServiceHandle& operator=(const ServiceHandle&) = delete;
    SC_HANDLE get() const { return value_; }
private:
    SC_HANDLE value_;
};

bool ValidHex(std::wstring_view text, size_t length) {
    return text.size() == length && text.find_first_not_of(L"0123456789ABCDEFabcdef") == std::wstring_view::npos;
}

bool ValidStartup(DWORD startup) {
    return startup == SERVICE_AUTO_START || startup == SERVICE_DEMAND_START || startup == SERVICE_DISABLED;
}

bool Exists(const std::wstring& path) {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return true;
    const auto error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND) return false;
    Check(error);
    return false;
}

void DeleteIfPresent(const std::wstring& path) {
    if (DeleteFileW(path.c_str())) return;
    const auto error = GetLastError();
    if (error != ERROR_FILE_NOT_FOUND) Check(error);
}

exe_copy::Digest Fingerprint(const std::wstring& path) {
    auto file = exe_copy::OpenRead(path);
    if (!file) throw Failure{ERROR_READ_FAULT};
    exe_copy::Digest digest{};
    if (!exe_copy::Hash(file.h, digest)) throw Failure{ERROR_READ_FAULT};
    return digest;
}

exe_copy::Handle CreateTransactionFile(const std::wstring& path) {
    BYTE owner[SECURITY_MAX_SID_SIZE]{};
    DWORD size = sizeof(owner);
    Require(CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, owner, &size));
    BOOL administrator = FALSE;
    Require(CheckTokenMembership(nullptr, owner, &administrator));
    if (!administrator) return exe_copy::CreateNew(path);
    SECURITY_DESCRIPTOR descriptor{};
    Require(InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION));
    Require(SetSecurityDescriptorOwner(&descriptor, owner, FALSE));
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), &descriptor, FALSE};
    exe_copy::Handle file(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, &attributes,
        CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (file && !exe_copy::PlainHandle(file.h)) file.reset();
    return file;
}

void SaveJournal(const std::wstring& path, const Journal& journal) {
    if (!ValidHex(journal.job, JobLength) || journal.workers.empty() || journal.workers.size() > MaxWorkerCount)
        throw Failure{ERROR_INVALID_DATA};

    std::vector<BYTE> data(JournalMagic.begin(), JournalMagic.end());
    data.reserve(JournalHeaderLength + journal.workers.size() * WorkerRecordLength);
    data.push_back(static_cast<BYTE>(journal.phase));
    for (size_t index = 0; index < sizeof(DWORD); ++index)
        data.push_back(static_cast<BYTE>(journal.error >> (8 * index)));
    data.push_back(static_cast<BYTE>(journal.workers.size()));
    data.push_back(static_cast<BYTE>(journal.workers.size() >> 8));
    for (const auto character : journal.job)
        data.push_back(static_cast<BYTE>(character));
    data.insert(data.end(), journal.previous.begin(), journal.previous.end());
    data.insert(data.end(), journal.staged.begin(), journal.staged.end());
    data.insert(data.end(), journal.previousController.begin(), journal.previousController.end());
    for (const auto& worker : journal.workers) {
        for (const auto character : worker.id)
            data.push_back(static_cast<BYTE>(character));
        data.push_back(static_cast<BYTE>(worker.startup));
        data.push_back(static_cast<BYTE>((worker.running ? 1 : 0) | (worker.delayed ? 2 : 0)));
    }

    // Use a fixed sibling only inside the protected, mutex-held directory.
    const auto temporary = path + L".tmp";
    DeleteIfPresent(temporary);
    auto file = CreateTransactionFile(temporary);
    if (!file) throw Failure{ERROR_WRITE_FAULT};
    DWORD written = 0;
    Require(WriteFile(file.h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr));
    if (written != data.size()) throw Failure{ERROR_WRITE_FAULT};
    Require(FlushFileBuffers(file.h));
    file.reset();
    Require(MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
}

Journal ReadJournal(const std::wstring& path) {
    auto file = exe_copy::OpenRead(path);
    if (!file) throw Failure{ERROR_INVALID_DATA};
    LARGE_INTEGER length{};
    Require(GetFileSizeEx(file.h, &length));
    if (length.QuadPart < static_cast<LONGLONG>(JournalHeaderLength) ||
        length.QuadPart > static_cast<LONGLONG>(JournalHeaderLength + MaxWorkerCount * WorkerRecordLength))
        throw Failure{ERROR_INVALID_DATA};
    std::vector<BYTE> data(static_cast<size_t>(length.QuadPart));
    DWORD read = 0;
    Require(ReadFile(file.h, data.data(), static_cast<DWORD>(data.size()), &read, nullptr));
    if (read != data.size() || !std::equal(JournalMagic.begin(), JournalMagic.end(), data.begin()))
        throw Failure{ERROR_INVALID_DATA};

    Journal journal;
    auto current = data.begin() + JournalMagic.size();
    journal.phase = static_cast<Phase>(*current++);
    if (journal.phase != Phase::Applying && journal.phase != Phase::Committed && journal.phase != Phase::RolledBack)
        throw Failure{ERROR_INVALID_DATA};
    for (size_t index = 0; index < sizeof(DWORD); ++index)
        journal.error |= static_cast<DWORD>(*current++) << (8 * index);
    size_t count = *current++;
    count |= static_cast<size_t>(*current++) << 8;
    if (count == 0 || data.size() != JournalHeaderLength + count * WorkerRecordLength)
        throw Failure{ERROR_INVALID_DATA};

    journal.job.assign(current, current + JobLength);
    current += JobLength;
    if (!ValidHex(journal.job, JobLength)) throw Failure{ERROR_INVALID_DATA};
    std::copy_n(current, journal.previous.size(), journal.previous.begin());
    current += journal.previous.size();
    std::copy_n(current, journal.staged.size(), journal.staged.begin());
    current += journal.staged.size();
    std::copy_n(current, journal.previousController.size(), journal.previousController.begin());
    current += journal.previousController.size();

    std::set<std::wstring> ids;
    journal.workers.reserve(count);
    for (size_t index = 0; index < count; ++index) {
        WorkerSnapshot worker;
        worker.id.assign(current, current + WorkerIdLength);
        current += WorkerIdLength;
        worker.startup = *current++;
        const BYTE flags = *current++;
        worker.running = (flags & 1) != 0;
        worker.delayed = (flags & 2) != 0;
        if ((flags & ~3) || !ValidHex(worker.id, WorkerIdLength) || !ValidStartup(worker.startup) ||
            (worker.delayed && worker.startup != SERVICE_AUTO_START) || !ids.insert(exe_copy::Fold(worker.id)).second)
            throw Failure{ERROR_INVALID_DATA};
        journal.workers.push_back(std::move(worker));
    }
    return journal;
}

ServiceHandle OpenWorker(SC_HANDLE manager, const std::wstring& id, DWORD access) {
    const auto name = client_service::WorkerPrefix + id;
    return ServiceHandle(OpenServiceW(manager, name.c_str(), access));
}

DWORD ValidateWorkerConfiguration(SC_HANDLE service, const std::wstring& image, const std::wstring& id) {
    DWORD size = 0;
    QueryServiceConfigW(service, nullptr, 0, &size);
    if (!size) Require(FALSE);
    std::vector<BYTE> data(size);
    auto* config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(data.data());
    Require(QueryServiceConfigW(service, config, size, &size));
    const auto imageCommand = L"\"" + image + L"\" --source-service " + id;
    if (config->dwServiceType != SERVICE_WIN32_OWN_PROCESS || !config->lpBinaryPathName ||
        CompareStringOrdinal(config->lpBinaryPathName, -1, imageCommand.c_str(), -1, TRUE) != CSTR_EQUAL ||
        !ValidStartup(config->dwStartType))
        throw Failure{ERROR_INVALID_DATA};
    if (config->lpDependencies && *config->lpDependencies)
        throw Failure{ERROR_DEPENDENT_SERVICES_RUNNING};

    DWORD dependentBytes = 0;
    DWORD dependentCount = 0;
    if (!EnumDependentServicesW(service, SERVICE_STATE_ALL, nullptr, 0, &dependentBytes, &dependentCount)) {
        const auto error = GetLastError();
        Check(error == ERROR_MORE_DATA ? ERROR_DEPENDENT_SERVICES_RUNNING : error);
    }
    if (dependentCount) throw Failure{ERROR_DEPENDENT_SERVICES_RUNNING};
    return config->dwStartType;
}

SERVICE_STATUS_PROCESS WorkerStatus(SC_HANDLE service) {
    SERVICE_STATUS_PROCESS status{};
    DWORD bytes = 0;
    Require(QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<BYTE*>(&status), sizeof(status), &bytes));
    return status;
}

std::vector<WorkerSnapshot> SnapshotWorkers(SC_HANDLE manager, const std::wstring& image) {
    constexpr std::wstring_view prefix = client_service::WorkerPrefix;
    std::vector<WorkerSnapshot> snapshot;
    std::vector<BYTE> page(256 * 1024);
    DWORD next = 0;
    for (;;) {
        DWORD bytes = 0;
        DWORD count = 0;
        const BOOL complete = EnumServicesStatusExW(manager, SC_ENUM_PROCESS_INFO, SERVICE_WIN32_OWN_PROCESS,
            SERVICE_STATE_ALL, page.data(), static_cast<DWORD>(page.size()), &bytes, &count, &next, nullptr);
        if (!complete && GetLastError() != ERROR_MORE_DATA) Require(FALSE);
        const auto* services = reinterpret_cast<const ENUM_SERVICE_STATUS_PROCESSW*>(page.data());
        for (DWORD index = 0; index < count; ++index) {
            const std::wstring_view name(services[index].lpServiceName);
            if (name.size() != prefix.size() + WorkerIdLength ||
                CompareStringOrdinal(name.data(), static_cast<int>(prefix.size()), prefix.data(),
                    static_cast<int>(prefix.size()), TRUE) != CSTR_EQUAL ||
                !ValidHex(name.substr(prefix.size()), WorkerIdLength)) continue;

            WorkerSnapshot worker;
            worker.id.assign(name.substr(prefix.size()));
            const auto service = OpenWorker(manager, worker.id, SERVICE_QUERY_CONFIG | SERVICE_QUERY_STATUS |
                SERVICE_ENUMERATE_DEPENDENTS | SERVICE_CHANGE_CONFIG | SERVICE_STOP | SERVICE_START);
            worker.startup = ValidateWorkerConfiguration(service.get(), image, worker.id);
            const auto status = WorkerStatus(service.get());
            if (status.dwCurrentState != SERVICE_RUNNING && status.dwCurrentState != SERVICE_STOPPED)
                throw Failure{ERROR_BUSY};
            worker.running = status.dwCurrentState == SERVICE_RUNNING;
            if (worker.startup == SERVICE_AUTO_START) {
                SERVICE_DELAYED_AUTO_START_INFO delayed{};
                Require(QueryServiceConfig2W(service.get(), SERVICE_CONFIG_DELAYED_AUTO_START_INFO,
                    reinterpret_cast<BYTE*>(&delayed), sizeof(delayed), &bytes));
                worker.delayed = delayed.fDelayedAutostart != FALSE;
            }
            snapshot.push_back(std::move(worker));
        }
        if (complete) return snapshot;
    }
}

void SetStartup(SC_HANDLE service, DWORD startup) {
    Require(ChangeServiceConfigW(service, SERVICE_NO_CHANGE, startup, SERVICE_NO_CHANGE,
        nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr));
}

void ConfigureStartup(SC_HANDLE manager, const std::wstring& image, const WorkerSnapshot& worker, DWORD startup) {
    const auto service = OpenWorker(manager, worker.id, SERVICE_QUERY_CONFIG | SERVICE_ENUMERATE_DEPENDENTS | SERVICE_CHANGE_CONFIG);
    const auto current = ValidateWorkerConfiguration(service.get(), image, worker.id);
    if (current != startup) SetStartup(service.get(), startup);
    if (startup == SERVICE_AUTO_START) {
        SERVICE_DELAYED_AUTO_START_INFO delayed{worker.delayed ? TRUE : FALSE};
        Require(ChangeServiceConfig2W(service.get(), SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &delayed));
    }
}

void Quiesce(SC_HANDLE manager, const std::wstring& image, const std::vector<WorkerSnapshot>& workers,
    bool checkCleanStop, WorkerControl control) {
    for (const auto& worker : workers)
        ConfigureStartup(manager, image, worker, SERVICE_DISABLED);
    for (const auto& worker : workers) {
        const auto command = (checkCleanStop && worker.running ? L"stop-checked " : L"stop ") + worker.id;
        Check(control(command));
    }
}

void StartWorker(SC_HANDLE manager, const std::wstring& image, const WorkerSnapshot& worker, WorkerControl control) {
    const auto service = OpenWorker(manager, worker.id, SERVICE_QUERY_CONFIG | SERVICE_QUERY_STATUS |
        SERVICE_ENUMERATE_DEPENDENTS | SERVICE_CHANGE_CONFIG);
    if (ValidateWorkerConfiguration(service.get(), image, worker.id) == SERVICE_DISABLED &&
        WorkerStatus(service.get()).dwCurrentState != SERVICE_RUNNING)
        SetStartup(service.get(), SERVICE_DEMAND_START);
    Check(control(L"start " + worker.id));
}

void VerifyStartedWorkers(const std::vector<WorkerSnapshot>& workers) {
    for (const auto& worker : workers) {
        const auto deadline = GetTickCount64() + 40000;
        for (;;) {
            const auto error = client_service::VerifyWorkerReady(worker.id);
            if (error == ERROR_SUCCESS) break;
            if (GetTickCount64() >= deadline) Check(error);
            Sleep(500);
        }
    }
}

void RestoreOldWorkers(SC_HANDLE manager, const std::wstring& image, const std::vector<WorkerSnapshot>& workers,
    WorkerControl control) {
    DWORD first = ERROR_SUCCESS;
    const auto collect = [&](DWORD error) {
        if (first == ERROR_SUCCESS) first = error;
    };
    // Finish all independent recoveries even if one worker changed externally.
    for (const auto& worker : workers) {
        collect(Try([&] {
            if (worker.running) StartWorker(manager, image, worker, control);
            else Check(control(L"stop " + worker.id));
        }));
    }
    for (const auto& worker : workers)
        collect(Try([&] { ConfigureStartup(manager, image, worker, worker.startup); }));
    Check(first);
}

bool Matches(const std::wstring& path, const exe_copy::Digest& hash) {
    bool match = false;
    if (Exists(path)) Try([&] { match = Fingerprint(path) == hash; });
    return match;
}

void RestoreImage(const std::wstring& path, const std::wstring& backup, const exe_copy::Digest& hash) {
    if (Matches(path, hash)) return;
    if (Fingerprint(backup) != hash) throw Failure{ERROR_CRC};
    // Retain the verified backup until recovery has been published. Moving a
    // disposable copy also covers a missing target after a partial ReplaceFile.
    const auto recovery = backup + L".restore";
    DeleteIfPresent(recovery);
    Require(CopyFileW(backup.c_str(), recovery.c_str(), TRUE));
    if (Exists(path))
        Require(ReplaceFileW(path.c_str(), recovery.c_str(), nullptr, 0, nullptr, nullptr));
    else
        Require(MoveFileExW(recovery.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH));
    if (Fingerprint(path) != hash) throw Failure{ERROR_CRC};
}

void ReplaceImage(const std::wstring& path, const std::wstring& staged, const std::wstring& backup,
    const exe_copy::Digest& hash) {
    Require(ReplaceFileW(path.c_str(), staged.c_str(), backup.c_str(), 0, nullptr, nullptr));
    if (Fingerprint(path) != hash) throw Failure{ERROR_CRC};
}

Outcome RollBack(const TransactionPaths& paths, Journal& journal, DWORD reason, WorkerControl control) {
    const auto error = Try([&] {
        const ServiceHandle services(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
        if (!Matches(paths.worker, journal.previous)) {
            if (Fingerprint(paths.backup) != journal.previous) throw Failure{ERROR_CRC};
            Quiesce(services.get(), paths.worker, journal.workers, false, control);
            RestoreImage(paths.worker, paths.backup, journal.previous);
        }
        const auto serviceError = Try([&] { RestoreOldWorkers(services.get(), paths.worker, journal.workers, control); });
        if (exe_copy::Nonzero(journal.previousController))
            RestoreImage(paths.controller, paths.controllerBackup, journal.previousController);
        Check(serviceError);
        journal.phase = Phase::RolledBack;
        journal.error = reason;
        SaveJournal(paths.journal, journal);
    });
    if (error) return {State::RecoveryRequired, journal.job, error};
    return {State::RolledBack, journal.job, reason};
}

Outcome Apply(const TransactionPaths& paths, std::wstring_view job, std::optional<std::wstring_view> sourceId,
    const exe_copy::Digest& stagedDigest, bool updateController, WorkerControl control) {
    Journal journal;
    journal.job.assign(job);
    DWORD error = Try([&] {
        if (!ValidHex(job, JobLength) || (sourceId && !ValidHex(*sourceId, WorkerIdLength)))
            throw Failure{ERROR_INVALID_DATA};
        if (!control) throw Failure{ERROR_INVALID_PARAMETER};
        if (Exists(paths.journal) || Exists(paths.backup) || Exists(paths.controllerBackup)) throw Failure{ERROR_BUSY};
        if (Fingerprint(paths.staged) != stagedDigest) throw Failure{ERROR_CRC};
        journal.previous = Fingerprint(paths.worker);
        if (updateController) journal.previousController = Fingerprint(paths.controller);
        journal.staged = stagedDigest;
        const ServiceHandle services(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_ENUMERATE_SERVICE));
        journal.workers = SnapshotWorkers(services.get(), paths.worker);
        if (journal.workers.empty()) throw Failure{ERROR_NOT_FOUND};
        if (sourceId && std::none_of(journal.workers.begin(), journal.workers.end(), [&](const auto& worker) {
            return CompareStringOrdinal(worker.id.data(), static_cast<int>(worker.id.size()), sourceId->data(),
                static_cast<int>(sourceId->size()), TRUE) == CSTR_EQUAL;
        })) throw Failure{ERROR_NOT_FOUND};
        if (updateController && journal.previousController != journal.staged) {
            DeleteIfPresent(paths.controllerStaged);
            auto source = exe_copy::OpenRead(paths.staged);
            auto destination = CreateTransactionFile(paths.controllerStaged);
            if (!source || !destination || !exe_copy::CopyHandle(source.h, destination.h))
                throw Failure{ERROR_WRITE_FAULT};
        }
        SaveJournal(paths.journal, journal);
    });
    if (error) return {State::Rejected, journal.job, error};
    error = Try([&] {
        const ServiceHandle services(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
        if (Fingerprint(paths.worker) != journal.previous || Fingerprint(paths.staged) != journal.staged ||
            (updateController && Fingerprint(paths.controller) != journal.previousController))
            throw Failure{ERROR_CRC};
        if (journal.previous != journal.staged)
            Quiesce(services.get(), paths.worker, journal.workers, true, control);
        if (updateController && journal.previousController != journal.staged) {
            if (Fingerprint(paths.controllerStaged) != journal.staged) throw Failure{ERROR_CRC};
            ReplaceImage(paths.controller, paths.controllerStaged, paths.controllerBackup, journal.staged);
        }
        if (journal.previous != journal.staged)
            ReplaceImage(paths.worker, paths.staged, paths.backup, journal.staged);
        for (const auto& worker : journal.workers)
            StartWorker(services.get(), paths.worker, worker, control);
        VerifyStartedWorkers(journal.workers);
        for (const auto& worker : journal.workers)
            ConfigureStartup(services.get(), paths.worker, worker, worker.startup);
        for (const auto& worker : journal.workers) {
            const auto service = OpenWorker(services.get(), worker.id, SERVICE_QUERY_STATUS);
            const auto status = WorkerStatus(service.get());
            if (status.dwCurrentState != SERVICE_RUNNING)
                throw Failure{status.dwWin32ExitCode ? status.dwWin32ExitCode : ERROR_SERVICE_NOT_ACTIVE};
        }
        journal.phase = Phase::Committed;
        SaveJournal(paths.journal, journal);
    });
    if (error) return RollBack(paths, journal, error, control);
    return {State::Updated, journal.job, ERROR_SUCCESS};
}

}

Outcome ApplyTransaction(const TransactionPaths& paths, std::wstring_view job,
                         std::wstring_view sourceId, const exe_copy::Digest& stagedDigest, bool updateController) {
    return Apply(paths, job, sourceId, stagedDigest, updateController, service_installer::RunManagedUpdateControl);
}

Outcome ApplyLocalTransaction(const TransactionPaths& paths, std::wstring_view job,
                              const exe_copy::Digest& stagedDigest, WorkerControl control) {
    return Apply(paths, job, std::nullopt, stagedDigest, true, control);
}

Outcome RecoverTransaction(const TransactionPaths& paths, WorkerControl control) {
    Journal journal;
    bool present = false;
    const auto error = Try([&] {
        present = Exists(paths.journal);
        if (present) journal = ReadJournal(paths.journal);
    });
    if (error) return {State::RecoveryRequired, journal.job, error};
    if (!present) return {};
    if (journal.phase == Phase::RolledBack) return {State::RolledBack, journal.job, journal.error};
    if (journal.phase == Phase::Committed) return {State::Updated, journal.job, ERROR_SUCCESS};
    return RollBack(paths, journal, ERROR_OPERATION_ABORTED,
        control ? control : service_installer::RunManagedUpdateControl);
}

DWORD AcknowledgeTransaction(const TransactionPaths& paths) {
    return Try([&] {
        if (!Exists(paths.journal)) return;
        if (ReadJournal(paths.journal).phase == Phase::Applying) throw Failure{ERROR_BUSY};
        DeleteIfPresent(paths.staged);
        DeleteIfPresent(paths.backup);
        DeleteIfPresent(paths.backup + L".restore");
        DeleteIfPresent(paths.controllerStaged);
        DeleteIfPresent(paths.controllerBackup);
        DeleteIfPresent(paths.controllerBackup + L".restore");
        DeleteIfPresent(paths.journal + L".tmp");
        DeleteIfPresent(paths.journal);
    });
}

}
