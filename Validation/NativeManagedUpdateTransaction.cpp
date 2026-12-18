// Focused transaction test. NTFS and the journal are real. The SCM boundary
// and the native worker-control calls are simulated without service changes.
#include "../FileClient/pch.h"
#include "../FileClient/ManagedUpdateTransaction.h"
#include "../FileClient/ClientService.h"
#include "../FileClient/ServiceInstaller.h"
#include "ExeCopyWin.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace fsyn;
using namespace fsyn::managed_update;
namespace fs = std::filesystem;

struct MockWorker {
    std::wstring id;
    std::wstring name;
    std::wstring command;
    DWORD startup;
    bool delayed;
    bool running;
};

constexpr std::string_view Original = "MZ FileSync previous build";
constexpr std::string_view OriginalController = "MZ FileSync previous controller";
constexpr std::string_view Candidate = "MZ FileSync candidate build";
const std::wstring Job(32, L'9');
const std::wstring First(64, L'A');
const std::wstring Second(64, L'B');
TransactionPaths testPaths;
std::vector<MockWorker> mockWorkers;
std::vector<std::string> operations;
bool failStop = false;
bool failHealth = false;
bool stopAfterHealth = false;
ULONGLONG clockTicks = 0;
unsigned localCalls = 0;

void Expect(bool condition, const char* explanation) {
    if (!condition) throw std::runtime_error(explanation);
}

std::string ReadImage(const std::wstring& path) {
    std::ifstream stream(fs::path(path), std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), {}};
}

void WriteImage(const std::wstring& path, std::string_view image) {
    std::ofstream stream(fs::path(path), std::ios::binary | std::ios::trunc);
    stream.write(image.data(), static_cast<std::streamsize>(image.size()));
    stream.close();
    Expect(stream.good(), "write test executable");
}

MockWorker& Worker(SC_HANDLE service) { return *reinterpret_cast<MockWorker*>(service); }

SC_HANDLE MockOpenManager(LPCWSTR, LPCWSTR, DWORD) { return reinterpret_cast<SC_HANDLE>(1); }
BOOL MockCloseService(SC_HANDLE) { return TRUE; }
SC_HANDLE MockOpenService(SC_HANDLE, LPCWSTR name, DWORD) {
    for (auto& worker : mockWorkers) {
        if (worker.name == name) return reinterpret_cast<SC_HANDLE>(&worker);
    }
    SetLastError(ERROR_SERVICE_DOES_NOT_EXIST);
    return nullptr;
}

BOOL MockEnumServices(SC_HANDLE, SC_ENUM_TYPE, DWORD, DWORD, LPBYTE buffer, DWORD capacity,
                      LPDWORD needed, LPDWORD count, LPDWORD next, LPCWSTR) {
    Expect(capacity >= mockWorkers.size() * sizeof(ENUM_SERVICE_STATUS_PROCESSW), "mock enumeration buffer");
    auto* entries = reinterpret_cast<ENUM_SERVICE_STATUS_PROCESSW*>(buffer);
    *needed = 0;
    *next = 0;
    *count = static_cast<DWORD>(mockWorkers.size());
    for (size_t index = 0; index < mockWorkers.size(); ++index) {
        entries[index] = {};
        entries[index].lpServiceName = mockWorkers[index].name.data();
    }
    return TRUE;
}

BOOL MockQueryConfig(SC_HANDLE service, LPQUERY_SERVICE_CONFIGW buffer, DWORD capacity, LPDWORD needed) {
    *needed = sizeof(QUERY_SERVICE_CONFIGW);
    if (capacity < *needed) {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }
    auto& worker = Worker(service);
    *buffer = {};
    buffer->dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    buffer->dwStartType = worker.startup;
    buffer->lpBinaryPathName = worker.command.data();
    return TRUE;
}

BOOL MockEnumDependents(SC_HANDLE, DWORD, LPENUM_SERVICE_STATUSW, DWORD, LPDWORD bytes, LPDWORD count) {
    *bytes = 0;
    *count = 0;
    return TRUE;
}

BOOL MockQueryStatus(SC_HANDLE service, SC_STATUS_TYPE, LPBYTE buffer, DWORD, LPDWORD) {
    auto* status = reinterpret_cast<SERVICE_STATUS_PROCESS*>(buffer);
    *status = {};
    status->dwCurrentState = Worker(service).running ? SERVICE_RUNNING : SERVICE_STOPPED;
    return TRUE;
}

BOOL MockQueryConfig2(SC_HANDLE service, DWORD level, LPBYTE buffer, DWORD, LPDWORD) {
    Expect(level == SERVICE_CONFIG_DELAYED_AUTO_START_INFO, "query delayed startup");
    reinterpret_cast<SERVICE_DELAYED_AUTO_START_INFO*>(buffer)->fDelayedAutostart = Worker(service).delayed;
    return TRUE;
}

BOOL MockChangeConfig(SC_HANDLE service, DWORD, DWORD startup, DWORD, LPCWSTR, LPCWSTR,
                      LPDWORD, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR) {
    Worker(service).startup = startup;
    Worker(service).delayed = false;
    return TRUE;
}

BOOL MockChangeConfig2(SC_HANDLE service, DWORD level, LPVOID data) {
    Expect(level == SERVICE_CONFIG_DELAYED_AUTO_START_INFO, "restore delayed startup");
    Worker(service).delayed = static_cast<SERVICE_DELAYED_AUTO_START_INFO*>(data)->fDelayedAutostart != FALSE;
    return TRUE;
}

ULONGLONG MockTicks() { return clockTicks += 45000; }
void MockSleep(DWORD) {}

}

#define OpenSCManagerW MockOpenManager
#define CloseServiceHandle MockCloseService
#define OpenServiceW MockOpenService
#define EnumServicesStatusExW MockEnumServices
#define QueryServiceConfigW MockQueryConfig
#define EnumDependentServicesW MockEnumDependents
#define QueryServiceStatusEx MockQueryStatus
#define QueryServiceConfig2W MockQueryConfig2
#define ChangeServiceConfigW MockChangeConfig
#define ChangeServiceConfig2W MockChangeConfig2
#define GetTickCount64 MockTicks
#define Sleep MockSleep
#include "../FileClient/ManagedUpdateTransaction.cpp"
#undef OpenSCManagerW
#undef CloseServiceHandle
#undef OpenServiceW
#undef EnumServicesStatusExW
#undef QueryServiceConfigW
#undef EnumDependentServicesW
#undef QueryServiceStatusEx
#undef QueryServiceConfig2W
#undef ChangeServiceConfigW
#undef ChangeServiceConfig2W
#undef GetTickCount64
#undef Sleep

namespace fsyn::service_installer {
DWORD RunManagedUpdateControl(std::wstring_view arguments) {
    const auto delimiter = arguments.find(L' ');
    const auto action = arguments.substr(0, delimiter);
    const auto id = arguments.substr(delimiter + 1);
    for (auto& worker : mockWorkers) {
        if (worker.id != id) continue;
        if (action == L"start") {
            if (worker.running) return ERROR_SUCCESS;
            Expect(worker.startup != SERVICE_DISABLED, "enable the worker temporarily before starting");
            const auto image = ReadImage(testPaths.worker) == Candidate ? "start-new" : "start-old";
            operations.push_back(std::string(image) + (id == First ? "-first" : "-second"));
            worker.running = true;
        } else {
            Expect(action == L"stop" || action == L"stop-checked", "expected a native stop command");
            if (action == L"stop-checked") {
                Expect(ReadImage(testPaths.worker) == Original, "installed EXE unchanged before clean stop");
                Expect(ReadImage(testPaths.staged) == Candidate, "candidate staged before clean stop");
                Expect(mockWorkers[0].startup == SERVICE_DISABLED && mockWorkers[1].startup == SERVICE_DISABLED,
                    "all worker startups disabled before first stop");
                operations.push_back("clean-stop");
                if (failStop) return ERROR_WRITE_FAULT;
            }
            worker.running = false;
        }
        return ERROR_SUCCESS;
    }
    return ERROR_SERVICE_DOES_NOT_EXIST;
}
}

namespace fsyn::client_service {
DWORD VerifyWorkerReady(std::wstring_view id) {
    Expect((id == First || id == Second) && mockWorkers[0].running && mockWorkers[1].running, "both workers must be running for readiness checks");
    if (stopAfterHealth && id == Second) mockWorkers[1].running = false;
    return failHealth && id == Second ? ERROR_NOT_READY : ERROR_SUCCESS;
}
}

namespace {
DWORD LocalWorkerControl(std::wstring_view arguments) {
    ++localCalls;
    return service_installer::RunManagedUpdateControl(arguments);
}

void ResetScenario() {
    operations.clear();
    failStop = false;
    failHealth = false;
    stopAfterHealth = false;
    localCalls = 0;
    mockWorkers = {
        {First, client_service::WorkerPrefix + First, L"\"" + testPaths.worker + L"\" --source-service " + First,
            SERVICE_AUTO_START, true, true},
        {Second, client_service::WorkerPrefix + Second, L"\"" + testPaths.worker + L"\" --source-service " + Second,
            SERVICE_DEMAND_START, false, false}
    };
    WriteImage(testPaths.worker, Original);
    WriteImage(testPaths.controller, OriginalController);
    WriteImage(testPaths.staged, Candidate);
}

void CheckFinalState(std::string_view installed, std::string_view controller = OriginalController,
    bool allRunning = false, DWORD secondStartup = SERVICE_DEMAND_START) {
    Expect(ReadImage(testPaths.worker) == installed, "correct executable remains installed");
    Expect(ReadImage(testPaths.controller) == controller, "correct controller remains installed");
    Expect(mockWorkers[0].running && mockWorkers[1].running == allRunning,
        "start all workers on success and restore exact prior worker states on failure");
    Expect(mockWorkers[0].startup == SERVICE_AUTO_START && mockWorkers[0].delayed, "preserve delayed automatic startup");
    Expect(mockWorkers[1].startup == secondStartup && !mockWorkers[1].delayed, "restore the second worker startup type");
}

void ExerciseUpdate() {
    ResetScenario();
    Expect(ApplyTransaction(testPaths, Job, First, Fingerprint(testPaths.staged), false).state == State::Updated,
        "remote worker-only update successful");
    CheckFinalState(Candidate, OriginalController, true);
    Expect(operations == std::vector<std::string>{"clean-stop", "start-new-first", "start-new-second"},
        "clean stop precedes replacement and both worker starts");
    Expect(ReadImage(testPaths.backup) == Original, "previous image retained until result publication");
    Expect(!Exists(testPaths.controllerBackup) && !Exists(testPaths.controllerStaged),
        "a worker-only update leaves the installed controller out of the transaction");
    Expect(RecoverTransaction(testPaths).state == State::Updated, "committed result recovered");
    Expect(AcknowledgeTransaction(testPaths) == ERROR_SUCCESS, "committed journal acknowledged");
    Expect(!Exists(testPaths.journal) && !Exists(testPaths.backup) && !Exists(testPaths.controllerBackup),
        "committed artifacts cleaned");

    ResetScenario();
    const auto digest = Fingerprint(testPaths.staged);
    Expect(ApplyTransaction(testPaths, Job, std::wstring(64, L'C'), digest).state == State::Rejected, "reject unknown source");
    Expect(ApplyTransaction(testPaths, Job, {}, digest).state == State::Rejected, "reject empty remote source");
    Expect(ApplyTransaction(testPaths, Job, First, Fingerprint(testPaths.worker)).state == State::Rejected, "reject mismatched package");
    Expect(ApplyLocalTransaction(testPaths, Job, digest, nullptr).state == State::Rejected, "reject missing local authorization callback");
    CheckFinalState(Original);
    Expect(operations.empty() && !Exists(testPaths.journal), "reject before service changes");

    mockWorkers.clear();
    const auto emptyWorkers = ApplyLocalTransaction(testPaths, Job, digest, LocalWorkerControl);
    Expect(emptyWorkers.state == State::Rejected && emptyWorkers.error == ERROR_NOT_FOUND,
        "reject local apply without enrolled workers");
    Expect(!localCalls && !Exists(testPaths.journal) && ReadImage(testPaths.worker) == Original &&
        ReadImage(testPaths.controller) == OriginalController, "empty local snapshot leaves both images untouched");

    ResetScenario();
    mockWorkers[1].startup = SERVICE_DISABLED;
    Expect(ApplyLocalTransaction(testPaths, Job, Fingerprint(testPaths.staged), LocalWorkerControl).state == State::Updated,
        "local update successful");
    CheckFinalState(Candidate, Candidate, true, SERVICE_DISABLED);
    Expect(ReadImage(testPaths.controllerBackup) == OriginalController, "local update retains the previous controller backup");
    Expect(localCalls == 4 && operations == std::vector<std::string>{"clean-stop", "start-new-first", "start-new-second"},
        "local callback starts all workers and restores an originally Disabled startup type");
    Expect(AcknowledgeTransaction(testPaths) == ERROR_SUCCESS, "local update acknowledged");

    ResetScenario();
    WriteImage(testPaths.worker, Candidate);
    Expect(ApplyTransaction(testPaths, Job, First, Fingerprint(testPaths.staged), false).state == State::Updated,
        "same-image update successful");
    CheckFinalState(Candidate, OriginalController, true);
    Expect(operations == std::vector<std::string>{"start-new-second"} && !Exists(testPaths.backup) &&
        !Exists(testPaths.controllerBackup), "same-image update starts the stopped worker without stopping or swapping");
    Expect(AcknowledgeTransaction(testPaths) == ERROR_SUCCESS, "same-image update acknowledged");

    ResetScenario();
    WriteImage(testPaths.worker, Candidate);
    failHealth = true;
    const auto sameImageOutcome = ApplyTransaction(testPaths, Job, First, Fingerprint(testPaths.staged), false);
    Expect(sameImageOutcome.state == State::RolledBack && sameImageOutcome.error == ERROR_NOT_READY,
        "same-image activation failure restores the prior state without replacement");
    CheckFinalState(Candidate);
    Expect(AcknowledgeTransaction(testPaths) == ERROR_SUCCESS, "same-image rollback acknowledged");

    ResetScenario();
    stopAfterHealth = true;
    const auto exitedOutcome = ApplyTransaction(testPaths, Job, First, Fingerprint(testPaths.staged), false);
    Expect(exitedOutcome.state == State::RolledBack && exitedOutcome.error == ERROR_SERVICE_NOT_ACTIVE,
        "a worker exiting after its health check triggers rollback before commit");
    CheckFinalState(Original);
    Expect(AcknowledgeTransaction(testPaths) == ERROR_SUCCESS, "post-health rollback acknowledged");

    ResetScenario();
    failStop = true;
    const auto stopOutcome = ApplyTransaction(testPaths, Job, First, Fingerprint(testPaths.staged));
    Expect(stopOutcome.state == State::RolledBack && stopOutcome.error == ERROR_WRITE_FAULT, "failed clean stop recovered");
    CheckFinalState(Original);
    Expect(operations == std::vector<std::string>{"clean-stop"}, "failed stop preserves previous executable");
    Expect(AcknowledgeTransaction(testPaths) == ERROR_SUCCESS, "stop failure acknowledged");

    ResetScenario();
    failHealth = true;
    const auto healthOutcome = ApplyTransaction(testPaths, Job, First, Fingerprint(testPaths.staged), false);
    Expect(healthOutcome.state == State::RolledBack && healthOutcome.error == ERROR_NOT_READY, "unhealthy candidate rolled back");
    CheckFinalState(Original);
    Expect(operations == std::vector<std::string>{"clean-stop", "start-new-first", "start-new-second", "start-old-first"},
        "health failure restarts only the originally Running worker with the previous executable");
    Expect(AcknowledgeTransaction(testPaths) == ERROR_SUCCESS, "health rollback acknowledged");

    ResetScenario();
    Journal pending;
    pending.job = Job;
    pending.previous = Fingerprint(testPaths.worker);
    pending.previousController = Fingerprint(testPaths.controller);
    pending.staged = Fingerprint(testPaths.staged);
    pending.workers = {
        WorkerSnapshot{First, SERVICE_AUTO_START, true, true},
        WorkerSnapshot{Second, SERVICE_DEMAND_START, false, false}
    };
    SaveJournal(testPaths.journal, pending);
    Expect(AcknowledgeTransaction(testPaths) == ERROR_BUSY, "applying journal must not be deleted");
    Expect(MoveFileExW(testPaths.worker.c_str(), testPaths.backup.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE, "simulate interrupted replacement");
    Expect(MoveFileExW(testPaths.controller.c_str(), testPaths.controllerBackup.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE,
        "simulate interrupted controller replacement");
    mockWorkers[0].running = false;
    mockWorkers[0].startup = SERVICE_DISABLED;
    mockWorkers[1].startup = SERVICE_DISABLED;
    Expect(RecoverTransaction(testPaths, LocalWorkerControl).state == State::RolledBack,
        "interrupted local replacement recovers both missing images");
    Expect(localCalls != 0, "interrupted local recovery uses authorized maintenance callback");
    CheckFinalState(Original);
    Expect(AcknowledgeTransaction(testPaths) == ERROR_SUCCESS, "interrupted job acknowledged");
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 2;
    exe_copy::Id random{};
    if (!exe_copy::Random(random)) return 2;
    const auto folder = fs::path(argv[1]) / (L"NativeManagedUpdate-" + exe_copy::Hex(random.data(), random.size()));
    if (!CreateDirectoryW(folder.c_str(), nullptr)) return 2;
    testPaths = {(folder / L"FileClient.exe").wstring(), (folder / L"FileClient.update.pending").wstring(),
        (folder / L"FileClient.previous.exe").wstring(), (folder / L"transaction.bin").wstring(),
        (folder / L"FileClientControl.exe").wstring(), (folder / L"FileClientControl.update.pending").wstring(),
        (folder / L"FileClientControl.previous.exe").wstring()};
    int result = 0;
    try {
        ExerciseUpdate();
        std::cout << "PASS: remote worker-only and local dual-image updates, start all, same-image activation, authorization, and rollback.\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        result = 1;
    } catch (const Failure& error) {
        std::cerr << "Unexpected transaction error " << error.code << '\n';
        result = 1;
    }
    for (const auto& path : {testPaths.worker, testPaths.staged, testPaths.backup, testPaths.backup + L".restore",
        testPaths.controller, testPaths.controllerStaged, testPaths.controllerBackup, testPaths.controllerBackup + L".restore",
        testPaths.journal, testPaths.journal + L".tmp"})
        DeleteFileW(path.c_str());
    RemoveDirectoryW(folder.c_str());
    return result;
}
