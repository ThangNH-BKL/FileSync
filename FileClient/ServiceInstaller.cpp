#include "pch.h"
#include "ServiceInstaller.h"
#include "ClientVisuals.h"
#include "InstallationAcl.h"
#include "../FileSyncManager/ManagerHost.h"
#include "ClientLaunchProfile.h"
#include "ClientService.h"
#include "ManagedUpdateAgent.h"
#include "ManagedUpdateSetup.h"
#include "ManagedUpdateTransaction.h"
#include "ManagedUpdateTrust.h"
#include "ExeCopyWin.h"
#include "DirectExeReplace.h"
#include "LogFolderPolicy.h"
#include "UiNetworkPath.h"
#include "WinSingleInstance.h"
#include <aclapi.h>
#include <sddl.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <atlbase.h>
#include <array>
#include <filesystem>
#include <future>

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")

namespace fsyn::service_installer {
namespace {
namespace fs = std::filesystem;
constexpr wchar_t Title[] = L"FileSync Client Service";
constexpr wchar_t ServiceAccount[] = L"NT AUTHORITY\\LocalService";
constexpr wchar_t SourcesParameters[] =
    L"SYSTEM\\CurrentControlSet\\Services\\FileSyncClient\\Parameters\\Sources";
constexpr wchar_t ControlName[] = L"FileClientControl.exe";
constexpr wchar_t WorkerImageName[] = L"FileClient.exe";
constexpr wchar_t ServicesKey[] = L"SYSTEM\\CurrentControlSet\\Services\\";
constexpr wchar_t EnrollmentArgument[] = L"--enroll-source ";
constexpr wchar_t EnrollmentPipePrefix[] = L"\\\\.\\pipe\\FileSyncClient.Enroll.";
constexpr DWORD RecoveryDelayMs = 60000;
constexpr DWORD RecoveryResetSeconds = 86400;

struct SetupError {
    std::wstring message;
    DWORD code;
};
void Check(DWORD error, std::wstring_view message) {
    if (error != ERROR_SUCCESS) throw SetupError{std::wstring(message), error};
}
void Require(BOOL ok, const wchar_t* message) {
    if (!ok) Check(GetLastError(), message);
}

struct CloseService {
    void operator()(SC_HANDLE handle) const noexcept { CloseServiceHandle(handle); }
};
using Service = std::unique_ptr<SC_HANDLE__, CloseService>;
struct FreeLocal {
    void operator()(void* value) const noexcept { LocalFree(value); }
};
using LocalMemory = std::unique_ptr<void, FreeLocal>;
struct CloseRegistry {
    void operator()(HKEY value) const noexcept { RegCloseKey(value); }
};
using RegistryKey = std::unique_ptr<HKEY__, CloseRegistry>;

void ShowError(const SetupError& error, HWND owner = nullptr) {
    std::wstring detail = error.message;
    detail += L"\r\n\r\nWindows error " + std::to_wstring(error.code) + L".";
    MessageBoxW(owner, detail.c_str(), Title, MB_OK | MB_ICONERROR);
}

fs::path CurrentImage() {
    std::vector<wchar_t> path(32768);
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) Check(ERROR_BAD_PATHNAME, L"Cannot determine the Client executable path.");
    return std::wstring(path.data(), length);
}

fs::path KnownFolder(REFKNOWNFOLDERID id, HANDLE user = nullptr) {
    PWSTR buffer = nullptr;
    const HRESULT result = SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, user, &buffer);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owner(buffer, CoTaskMemFree);
    if (FAILED(result) || !buffer) Check(static_cast<DWORD>(result), L"Cannot locate the Windows data folder.");
    return buffer;
}

bool PathEquals(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()),
        b.c_str(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

bool AtOrUnder(const fs::path& child, const fs::path& parent) {
    auto current = child.begin();
    for (const auto& part : parent) {
        if (current == child.end() || !PathEquals(current->wstring(), part.wstring())) return false;
        ++current;
    }
    return true;
}

DWORD Attributes(const fs::path& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES) return attributes;
    const DWORD error = GetLastError();
    if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
        Check(error, L"Cannot inspect a setup path.");
    return INVALID_FILE_ATTRIBUTES;
}

bool Plain(const fs::path& path, bool directory) {
    const DWORD attributes = Attributes(path);
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
        bool(attributes & FILE_ATTRIBUTE_DIRECTORY) == directory;
}

bool TrustedSid(PSID sid) {
    return IsWellKnownSid(sid, WinLocalSystemSid) || IsWellKnownSid(sid, WinBuiltinAdministratorsSid);
}

std::wstring DescribeSid(PSID sid) {
    LPWSTR value = nullptr;
    if (!ConvertSidToStringSidW(sid, &value)) return L"unknown SID";
    const LocalMemory release(value);
    if (IsWellKnownSid(sid, WinBuiltinUsersSid)) return std::wstring(L"Users / ") + value;
    if (IsWellKnownSid(sid, WinAuthenticatedUserSid)) return std::wstring(L"Authenticated Users / ") + value;
    if (IsWellKnownSid(sid, WinWorldSid)) return std::wstring(L"Everyone / ") + value;
    return value;
}

std::wstring DescribeRights(DWORD rights) {
    std::wstring result;
    if (rights & FILE_DELETE_CHILD) result += L" DELETE_CHILD";
    if (rights & DELETE) result += L" DELETE";
    if (rights & WRITE_DAC) result += L" WRITE_DAC";
    if (rights & WRITE_OWNER) result += L" WRITE_OWNER";
    if (rights & FILE_WRITE_DATA) result += L" WRITE_DATA/ADD_FILE";
    if (rights & FILE_APPEND_DATA) result += L" APPEND_DATA/ADD_SUBDIRECTORY";
    if (rights & FILE_WRITE_ATTRIBUTES) result += L" WRITE_ATTRIBUTES";
    if (rights & FILE_WRITE_EA) result += L" WRITE_EA";
    return result;
}

// Use a service image whose files and parent entries ordinary users cannot
// replace. Restrict the application DLL search directory as well.
void CheckProtectedPath(const fs::path& path, DWORD changeRights, PSID permittedService = nullptr) {
    PACL acl = nullptr;
    PSID ownerSid = nullptr;
    PSECURITY_DESCRIPTOR security = nullptr;
    const DWORD result = GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT,
        OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &ownerSid, nullptr, &acl, nullptr, &security);
    const LocalMemory release(security);
    const auto location = L"\r\nPath: " + path.wstring();
    Check(result, L"Cannot read installation permissions." + location);
    if (!ownerSid || !acl) Check(ERROR_ACCESS_DENIED, L"Missing owner or access-control list." + location);
    PSID installerSid = nullptr;
    Require(ConvertStringSidToSidW(L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464",
        &installerSid), L"Cannot resolve the Windows TrustedInstaller identity.");
    const LocalMemory releaseInstaller(installerSid);
    const auto trusted = [&](PSID sid) { return TrustedSid(sid) || EqualSid(sid, installerSid); };
    if (!trusted(ownerSid)) Check(ERROR_ACCESS_DENIED,
        L"Untrusted installation owner: " + DescribeSid(ownerSid) + location);

    const auto decision = installation_acl::Inspect(acl, changeRights, [&](PSID sid) {
        return trusted(sid) || (permittedService && EqualSid(sid, permittedService));
    });
    if (decision.sid) {
        Check(decision.error, L"Service installation blocked by permissions." + location +
            L"\r\nAccount: " + DescribeSid(decision.sid) + L"\r\nRights:" + DescribeRights(decision.rights) +
            L"\r\nChecked by: " + CurrentImage().wstring());
    }
    Check(decision.error, L"Invalid or unsupported installation permissions." + location);
}

fs::path ControlImage() {
    return KnownFolder(FOLDERID_ProgramFiles) / client_service::Name / ControlName;
}

bool UsesControlImage(const fs::path& image) {
    Service manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    if (!manager) return false;
    Service service(OpenServiceW(manager.get(), client_service::Name, SERVICE_QUERY_CONFIG));
    if (!service) return false;
    DWORD size = 0;
    QueryServiceConfigW(service.get(), nullptr, 0, &size);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) return false;
    std::vector<BYTE> data(size);
    const auto config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(data.data());
    if (!QueryServiceConfigW(service.get(), config, size, &size)) return false;
    int count = 0;
    auto args = CommandLineToArgvW(config->lpBinaryPathName, &count);
    const LocalMemory release(args);
    return args && count == 2 && PathEquals(args[0], image.wstring()) && wcscmp(args[1], L"--service") == 0;
}

void ValidateControlFolder(const fs::path& folder, bool allowMissingFolder = false) {
    if (!exe_copy::SafeRoot(folder.wstring()))
        Check(ERROR_BAD_PATHNAME, L"Invalid FileSync installation path.\r\n\r\nPath: " + folder.wstring());
    auto current = folder.root_path();
    if (GetDriveTypeW(current.c_str()) != DRIVE_FIXED)
        Check(ERROR_BAD_PATHNAME, L"FileSync requires a fixed local drive.\r\n\r\nDrive: " + current.wstring());
    bool missing = false;
    for (const auto& component : folder.relative_path()) {
        current /= component;
        const DWORD flags = GetFileAttributesW(current.c_str());
        if (flags == INVALID_FILE_ATTRIBUTES) {
            const DWORD error = GetLastError();
            if (allowMissingFolder && current == folder && error == ERROR_FILE_NOT_FOUND) {
                missing = true;
                break;
            }
            Check(error, L"Cannot access the FileSync installation directory.\r\n\r\nPath: " + current.wstring());
        }
        if (!(flags & FILE_ATTRIBUTE_DIRECTORY))
            Check(ERROR_DIRECTORY, L"The installation path contains a file in place of a directory.\r\n\r\nPath: " + current.wstring());
        if (flags & FILE_ATTRIBUTE_REPARSE_POINT)
            Check(ERROR_REPARSE_POINT_ENCOUNTERED, L"The installation path contains a junction or other reparse point.\r\n\r\nPath: " + current.wstring());
    }
    const DWORD replace = DELETE | WRITE_DAC | WRITE_OWNER;
    if (!missing) CheckProtectedPath(folder, replace | FILE_DELETE_CHILD | FILE_ADD_FILE | FILE_WRITE_ATTRIBUTES);
    for (auto parent = folder.parent_path(); !parent.empty(); parent = parent.parent_path()) {
        CheckProtectedPath(parent, installation_acl::ParentRights(parent == parent.root_path()));
        if (parent == parent.root_path()) break;
    }
}

void ValidateControlImage(const fs::path& image) {
    ValidateControlFolder(image.parent_path());
    if (!PathEquals(image.wstring(), ControlImage().wstring()) || !Plain(image, false))
        Check(ERROR_BAD_PATHNAME, L"The FileSync controller must be a regular executable in its Program Files folder.");
    const DWORD replace = DELETE | WRITE_DAC | WRITE_OWNER;
    CheckProtectedPath(image, replace | FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_ATTRIBUTES | FILE_WRITE_EA);
}

void RequireSystemAccount() {
    HANDLE rawToken = nullptr;
    Require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &rawToken), L"Cannot identify the update process.");
    const exe_copy::Handle token(rawToken);
    DWORD size = 0;
    GetTokenInformation(token.h, TokenUser, nullptr, 0, &size);
    if (!size) Check(ERROR_ACCESS_DENIED, L"Cannot read the update account.");
    std::vector<BYTE> data(size);
    Require(GetTokenInformation(token.h, TokenUser, data.data(), size, &size), L"Cannot read the update account.");
    const auto* user = reinterpret_cast<const TOKEN_USER*>(data.data());
    if (!IsWellKnownSid(user->User.Sid, WinLocalSystemSid))
        Check(ERROR_ACCESS_DENIED, L"The update controller requires LocalSystem.");
}

void ValidateUpdateWorker(SC_HANDLE service, const fs::path& worker, const std::wstring& id, bool starting) {
    DWORD size = 0;
    QueryServiceConfigW(service, nullptr, 0, &size);
    if (!size) Check(GetLastError(), L"Cannot inspect the FileSync worker.");
    std::vector<BYTE> data(size);
    const auto config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(data.data());
    Require(QueryServiceConfigW(service, config, size, &size), L"Cannot inspect the FileSync worker.");
    const auto expected = L"\"" + worker.wstring() + L"\" --source-service " + id;
    if (config->dwServiceType != SERVICE_WIN32_OWN_PROCESS || !config->lpBinaryPathName ||
        !PathEquals(config->lpBinaryPathName, expected))
        Check(ERROR_INVALID_DATA, L"The worker image does not match the enrolled FileSync service.");
    if (config->lpDependencies && *config->lpDependencies)
        Check(ERROR_DEPENDENT_SERVICES_RUNNING, L"The FileSync worker has dependencies.");
    DWORD dependentBytes = 0, dependentCount = 0;
    if (!EnumDependentServicesW(service, SERVICE_STATE_ALL, nullptr, 0, &dependentBytes, &dependentCount)) {
        Check(GetLastError() == ERROR_MORE_DATA ? ERROR_DEPENDENT_SERVICES_RUNNING : GetLastError(),
            L"Cannot verify that the FileSync worker has no dependents.");
    }
    if (dependentCount)
        Check(ERROR_DEPENDENT_SERVICES_RUNNING, L"Another service depends on the FileSync worker.");
    // A rollback may have to stop a worker while repairing a missing image.
    if (starting || Attributes(worker) != INVALID_FILE_ATTRIBUTES) {
        if (!exe_copy::OpenRead(worker.wstring()))
            Check(ERROR_INVALID_DATA, L"The worker image must be a regular executable with one link.");
        CheckProtectedPath(worker, DELETE | WRITE_DAC | WRITE_OWNER | FILE_WRITE_DATA |
            FILE_APPEND_DATA | FILE_WRITE_ATTRIBUTES | FILE_WRITE_EA);
    }
}

SERVICE_STATUS_PROCESS UpdateWorkerStatus(SC_HANDLE service) {
    SERVICE_STATUS_PROCESS status{};
    DWORD size = 0;
    Require(QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<BYTE*>(&status),
        sizeof(status), &size), L"Cannot query the FileSync worker state.");
    return status;
}

SERVICE_STATUS_PROCESS WaitForWorker(SC_HANDLE service, DWORD wanted, ULONGLONG deadline) {
    for (;;) {
        const auto status = UpdateWorkerStatus(service);
        if (status.dwCurrentState == wanted) return status;
        if (wanted == SERVICE_RUNNING && status.dwCurrentState == SERVICE_STOPPED)
            Check(status.dwWin32ExitCode ? status.dwWin32ExitCode : ERROR_SERVICE_NOT_ACTIVE,
                L"The FileSync worker stopped during startup.");
        if (GetTickCount64() >= deadline) Check(ERROR_TIMEOUT, L"The FileSync worker did not reach the required state.");
        Sleep(100);
    }
}

void StopUpdateWorker(SC_HANDLE service, bool checkExit) {
    const auto deadline = GetTickCount64() + 120000;
    auto status = UpdateWorkerStatus(service);
    if (status.dwCurrentState == SERVICE_START_PENDING) {
        do {
            if (GetTickCount64() >= deadline) Check(ERROR_TIMEOUT, L"The FileSync worker is still starting.");
            Sleep(100);
            status = UpdateWorkerStatus(service);
        } while (status.dwCurrentState == SERVICE_START_PENDING);
    }
    exe_copy::Handle process;
    if (status.dwCurrentState != SERVICE_STOPPED && status.dwProcessId) {
        process.reset(OpenProcess(SYNCHRONIZE, FALSE, status.dwProcessId));
        if (!process) {
            const DWORD error = GetLastError();
            status = UpdateWorkerStatus(service);
            if (status.dwCurrentState != SERVICE_STOPPED)
                Check(error, L"Cannot wait for the FileSync worker process to exit.");
        }
    }
    if (status.dwCurrentState != SERVICE_STOPPED && status.dwCurrentState != SERVICE_STOP_PENDING) {
        SERVICE_STATUS result{};
        if (!ControlService(service, SERVICE_CONTROL_STOP, &result)) {
            const DWORD error = GetLastError();
            status = UpdateWorkerStatus(service);
            if (status.dwCurrentState != SERVICE_STOPPED && status.dwCurrentState != SERVICE_STOP_PENDING)
                Check(error, L"Cannot stop the FileSync worker.");
        }
    }
    status = WaitForWorker(service, SERVICE_STOPPED, deadline);
    if (process) {
        const auto now = GetTickCount64();
        const DWORD result = WaitForSingleObject(process.h, now < deadline ? static_cast<DWORD>(deadline - now) : 0);
        if (result != WAIT_OBJECT_0)
            Check(result == WAIT_FAILED ? GetLastError() : ERROR_TIMEOUT, L"The FileSync worker process did not exit.");
    }
    if (checkExit) Check(status.dwWin32ExitCode, L"The FileSync worker reported a shutdown error.");
}

void StartUpdateWorker(SC_HANDLE service) {
    const auto status = UpdateWorkerStatus(service);
    if (status.dwCurrentState == SERVICE_RUNNING) return;
    if (status.dwCurrentState == SERVICE_STOP_PENDING)
        WaitForWorker(service, SERVICE_STOPPED, GetTickCount64() + 120000);
    if (status.dwCurrentState != SERVICE_START_PENDING &&
        !StartServiceW(service, 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING)
        Check(GetLastError(), L"Cannot start the FileSync worker.");
    WaitForWorker(service, SERVICE_RUNNING, GetTickCount64() + 60000);
}

void ConfigureRecovery(SC_HANDLE service) {
    // Recover crashes and forced termination. A stop reported to SCM (including
    // authorized Copy EXE and Stop in Services) remains a Windows stop.
    SERVICE_FAILURE_ACTIONS_FLAG flag{FALSE};
    Require(ChangeServiceConfig2W(service, SERVICE_CONFIG_FAILURE_ACTIONS_FLAG, &flag),
        L"Cannot set crash-only service recovery.");
    SC_ACTION actions[]{{SC_ACTION_RESTART, RecoveryDelayMs},
        {SC_ACTION_RESTART, RecoveryDelayMs}, {SC_ACTION_NONE, 0}};
    SERVICE_FAILURE_ACTIONSW recovery{RecoveryResetSeconds, nullptr, nullptr,
        static_cast<DWORD>(std::size(actions)), actions};
    Require(ChangeServiceConfig2W(service, SERVICE_CONFIG_FAILURE_ACTIONS, &recovery),
        L"Cannot configure automatic service recovery.");
}

void EnableAutomatic(SC_HANDLE service) {
    Require(ChangeServiceConfigW(service, SERVICE_NO_CHANGE, SERVICE_AUTO_START,
        SERVICE_NO_CHANGE, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr),
        L"Cannot enable FileSyncClient startup with Windows.");
}

std::wstring ServiceSid(const std::wstring& serviceName) {
    const auto account = L"NT SERVICE\\" + serviceName;
    DWORD sidBytes = 0, nameChars = 0;
    SID_NAME_USE use{};
    LookupAccountNameW(nullptr, account.c_str(), nullptr, &sidBytes, nullptr, &nameChars, &use);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) Check(GetLastError(), L"Cannot look up the service SID.");
    std::vector<BYTE> sid(sidBytes);
    std::vector<wchar_t> name(nameChars);
    Require(LookupAccountNameW(nullptr, account.c_str(), sid.data(), &sidBytes, name.data(), &nameChars, &use),
        L"Cannot look up the service SID.");
    LPWSTR text = nullptr;
    Require(ConvertSidToStringSidW(sid.data(), &text), L"Cannot encode the service SID.");
    const LocalMemory release(text);
    return text;
}

LocalMemory Descriptor(const std::wstring& sddl) {
    PSECURITY_DESCRIPTOR result = nullptr;
    Require(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(),
        SDDL_REVISION_1, &result, nullptr), L"Cannot create protected service permissions.");
    return LocalMemory(result);
}

void MakeFolder(const fs::path& path, SECURITY_ATTRIBUTES* security = nullptr) {
    if (CreateDirectoryW(path.c_str(), security)) return;
    const DWORD error = GetLastError();
    if (error != ERROR_ALREADY_EXISTS || !Plain(path, true))
        Check(error, L"Cannot create a regular service folder.");
}

void GrantService(const fs::path& path, const std::wstring& serviceSid, DWORD rights) {
    auto directory = exe_copy::Handle(CreateFileW(path.c_str(), READ_CONTROL | WRITE_DAC | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!directory) Check(GetLastError(), L"Cannot open the source folder to grant FileSync read access.\r\n\r\nFolder: " + path.wstring());
    BY_HANDLE_FILE_INFORMATION info{};
    std::wstring actual(32768, L'\0');
    const DWORD length = GetFinalPathNameByHandleW(directory.h, actual.data(),
        static_cast<DWORD>(actual.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!GetFileInformationByHandle(directory.h, &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) || length <= 4 || length >= actual.size() ||
        !PathEquals(actual.substr(4, length - 4), path.wstring()))
        Check(ERROR_BAD_PATHNAME, L"The source folder changed during enrollment.");
    PACL existing = nullptr, merged = nullptr;
    PSECURITY_DESCRIPTOR security = nullptr;
    const DWORD read = GetSecurityInfo(directory.h, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
        nullptr, nullptr, &existing, nullptr, &security);
    const LocalMemory release(security);
    Check(read, L"Cannot inspect folder permissions.\r\n\r\nPath: " + path.wstring());
    if (!existing) Check(ERROR_ACCESS_DENIED, L"Service folders must have a Windows access-control list.");
    PSID sid = nullptr;
    Require(ConvertStringSidToSidW(serviceSid.c_str(), &sid), L"Cannot read the service SID.");
    const LocalMemory releaseSid(sid);
    EXPLICIT_ACCESSW entry{};
    entry.grfAccessPermissions = rights;
    entry.grfAccessMode = GRANT_ACCESS;
    entry.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
    BuildTrusteeWithSidW(&entry.Trustee, sid);
    const DWORD merge = SetEntriesInAclW(1, &entry, existing, &merged);
    const LocalMemory releaseAcl(merged);
    Check(merge, L"Cannot build folder permissions.");
    Check(SetSecurityInfo(directory.h, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
        nullptr, nullptr, merged, nullptr),
        L"Cannot set the Windows permissions for the FileSync service.\r\n\r\nFolder: " + path.wstring());
}

std::wstring QueueName(std::wstring_view root, std::wstring_view server, unsigned port) {
    // Match ClientEngine's scope, including the exact absolute root spelling.
    const auto scope = std::wstring(root) + L"|" + std::wstring(server) + L"|" + std::to_wstring(port);
    uint64_t hash = 14695981039346656037ull;
    for (const wchar_t code : scope) {
        hash ^= static_cast<uint16_t>(code);
        hash *= 1099511628211ull;
    }
    return std::to_wstring(hash) + L".wal";
}

void CopyWalFile(const fs::path& from, const fs::path& to) {
    auto input = exe_copy::OpenRead(from.wstring());
    if (!input) Check(ERROR_ACCESS_DENIED, L"Cannot safely open a desktop WAL file.");
    auto output = exe_copy::CreateNew(to.wstring());
    if (!output || !exe_copy::CopyHandle(input.h, output.h))
        Check(ERROR_WRITE_FAULT, L"Cannot copy a desktop WAL file. The original is unchanged.");
}

void CopyQueue(const fs::path& from, const fs::path& to, const std::wstring& name, bool requested) {
    const auto original = from / name;
    const std::wstring segmented = name + L".seg32";
    const auto originalSegments = from / segmented;
    const bool hasLegacy = Attributes(original) != INVALID_FILE_ATTRIBUTES;
    const bool hasSegments = Attributes(originalSegments) != INVALID_FILE_ATTRIBUTES;
    if (!hasLegacy && !hasSegments) {
        if (requested) Check(ERROR_FILE_NOT_FOUND,
            L"No matching desktop WAL. Use the previous Windows account and the exact Server IP, port and Watch folder.");
        return;
    }
    if (!requested) Check(ERROR_ALREADY_EXISTS,
        L"A matching desktop WAL exists. Select Import desktop WAL to preserve its pending events.");
    if (!exe_copy::PlainRoot(from.wstring()) || (hasLegacy && !Plain(original, false)) ||
        (hasSegments && !Plain(originalSegments, true)))
        Check(ERROR_BAD_PATHNAME, L"The desktop WAL must be in regular files and folders.");
    const auto destination = to / name;
    const auto destinationSegments = to / segmented;
    const DWORD destinationAttributes = Attributes(destination);
    const DWORD segmentAttributes = Attributes(destinationSegments);
    if (destinationAttributes != INVALID_FILE_ATTRIBUTES || segmentAttributes != INVALID_FILE_ATTRIBUTES) {
        if ((destinationAttributes != INVALID_FILE_ATTRIBUTES && !Plain(destination, false)) ||
            (segmentAttributes != INVALID_FILE_ATTRIBUTES && !Plain(destinationSegments, true)))
            Check(ERROR_BAD_PATHNAME, L"The existing service WAL must be in regular files and folders.");
        if (MessageBoxW(nullptr,
            L"The service already has a WAL for this source. Resume setup using it? Both queues will be kept.",
            Title, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES)
            Check(ERROR_CANCELLED, L"Setup cancelled. Both WAL queues have been kept.");
        return;
    }

    const auto lockPath = from / (name + L".lock");
    exe_copy::Handle lock(CreateFileW(lockPath.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    Require(lock.h != INVALID_HANDLE_VALUE, L"Cannot access the desktop WAL lock.");
    if (!exe_copy::PlainHandle(lock.h)) Check(ERROR_BAD_PATHNAME, L"The desktop WAL lock is not a regular file.");
    OVERLAPPED lockRange{};
    Require(LockFileEx(lock.h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &lockRange),
        L"Close the old desktop Client using Exit before importing its WAL.");
    // SegmentedEventLog imports the legacy file only when a segmented WAL
    // does not yet exist. Publish whichever is authoritative, atomically.
    if (hasSegments) {
        exe_copy::Id id{};
        if (!exe_copy::Random(id)) Check(ERROR_GEN_FAILURE, L"Cannot name a WAL import staging folder.");
        const auto stage = to / (L"import-" + exe_copy::Hex(id.data(), id.size()));
        Require(CreateDirectoryW(stage.c_str(), nullptr), L"Cannot create the WAL import staging folder.");
        for (const auto& item : fs::directory_iterator(originalSegments)) {
            const auto file = item.path();
            if (file.filename() != L"FORMAT" && file.extension() != L".seg") continue;
            CopyWalFile(file, stage / file.filename());
        }
        if (!Plain(stage / L"FORMAT", false)) Check(ERROR_INVALID_DATA, L"The desktop WAL format marker is missing.");
        Require(MoveFileExW(stage.c_str(), destinationSegments.c_str(), MOVEFILE_WRITE_THROUGH),
            L"Cannot publish the imported desktop WAL.");
    } else {
        exe_copy::Id id{};
        if (!exe_copy::Random(id)) Check(ERROR_GEN_FAILURE, L"Cannot name a WAL import staging file.");
        const auto stage = to / (L"import-" + exe_copy::Hex(id.data(), id.size()) + L".wal");
        CopyWalFile(original, stage);
        Require(MoveFileExW(stage.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH),
            L"Cannot publish the imported desktop WAL.");
    }
}

struct Settings {
    std::wstring ip, watch, token;
    DWORD port = 9797;
    bool importQueue = false;
    ~Settings() { SecureZeroMemory(token.data(), token.size() * sizeof(wchar_t)); }
};

RegistryKey ProtectedRegistryKey(HKEY parent, const std::wstring& name, const std::wstring& serviceSid,
        DWORD* disposition = nullptr) {
    auto descriptor = Descriptor(L"O:BAD:P(A;CI;KA;;;SY)(A;CI;KA;;;BA)(A;CI;KR;;;" + serviceSid + L")");
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor.get(), FALSE};
    HKEY handle = nullptr;
    Check(RegCreateKeyExW(parent, name.c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE,
        &security, &handle, disposition),
        L"Cannot create the service configuration.");
    return RegistryKey(handle);
}

bool IsPublished(HKEY source) {
    DWORD published = 0, size = sizeof(published);
    return RegGetValueW(source, nullptr, L"Published", RRF_RT_REG_DWORD, nullptr, &published, &size) ==
        ERROR_SUCCESS && published == 1;
}

void WriteConfig(HKEY key, const Settings& settings, const fs::path& queue, const fs::path& logs) {
    const auto setString = [&](const wchar_t* name, const std::wstring& value) {
        Check(RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
            static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))), L"Cannot write the service configuration.");
    };
    setString(L"ServerIp", settings.ip);
    setString(L"WatchRoot", settings.watch);
    setString(L"QueueDirectory", queue.wstring());
    setString(L"LogDirectory", logs.wstring());
    Check(RegSetValueExW(key, L"Port", 0, REG_DWORD,
        reinterpret_cast<const BYTE*>(&settings.port), sizeof(settings.port)), L"Cannot write the Server port.");
    setString(L"Token", settings.token);
    const DWORD published = 1; // Bare keys from interrupted setup are invisible to the service.
    Check(RegSetValueExW(key, L"Published", 0, REG_DWORD,
        reinterpret_cast<const BYTE*>(&published), sizeof(published)), L"Cannot publish the source.");
}

void WriteSourceDisplay(HKEY key, const Settings& settings) {
    const auto setString = [&](const wchar_t* name, const std::wstring& value) {
        Check(RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
            static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))), L"Cannot write source display information.");
    };
    setString(L"ServerIp", settings.ip);
    setString(L"WatchRoot", settings.watch);
    Check(RegSetValueExW(key, L"Port", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&settings.port),
        sizeof(settings.port)), L"Cannot write source display information.");
}

std::wstring ReadSetupString(HKEY key, const wchar_t* name) {
    DWORD bytes = 0;
    Check(RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, nullptr, &bytes),
        L"Cannot read the previous source configuration.");
    if (bytes < sizeof(wchar_t) || bytes > 32768 * sizeof(wchar_t))
        Check(ERROR_INVALID_DATA, L"The previous source configuration is invalid.");
    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    Check(RegGetValueW(key, nullptr, name, RRF_RT_REG_SZ, nullptr, value.data(), &bytes),
        L"Cannot read the previous source configuration.");
    value.resize(bytes / sizeof(wchar_t) - 1);
    return value;
}

void StartAndWait(SC_HANDLE service) {
    Require(StartServiceW(service, 0, nullptr), L"Cannot start FileSyncClient. Check its log and folder permissions.");
    const ULONGLONG deadline = GetTickCount64() + 45000;
    while (GetTickCount64() < deadline) {
        SERVICE_STATUS status{};
        Require(QueryServiceStatus(service, &status), L"Cannot check the service after startup.");
        if (status.dwCurrentState == SERVICE_RUNNING) return;
        if (status.dwCurrentState == SERVICE_STOPPED)
            Check(status.dwWin32ExitCode ? status.dwWin32ExitCode : ERROR_SERVICE_NOT_ACTIVE,
                L"FileSyncClient stopped during startup. Check the Client service log.");
        Sleep(250);
    }
    Check(ERROR_TIMEOUT, L"FileSyncClient did not finish startup within 45 seconds.");
}

std::wstring SourceDirectory(const std::wstring& requested) {
    const auto watch = exe_copy::NormalizeRoot(requested);
    if (watch.empty() || !exe_copy::PlainRoot(watch) || GetDriveTypeW(fs::path(watch).root_path().c_str()) != DRIVE_FIXED ||
        log_folder::ExcludedDirectory(watch)) Check(ERROR_BAD_PATHNAME, L"Choose a regular local Watch folder outside Log and Logs.");
    auto directory = exe_copy::Handle(CreateFileW(watch.c_str(), 0,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    Require(static_cast<bool>(directory), L"Cannot open the source folder.");
    std::wstring canonical(32768, L'\0');
    const DWORD length = GetFinalPathNameByHandleW(directory.h, canonical.data(),
        static_cast<DWORD>(canonical.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (length <= 4 || length >= canonical.size() || canonical.compare(0, 4, L"\\\\?\\") != 0)
        Check(ERROR_BAD_PATHNAME, L"Cannot resolve the source folder to a local path.");
    canonical.resize(length);
    canonical.erase(0, 4);
    if (!exe_copy::PlainRoot(canonical)) Check(ERROR_BAD_PATHNAME, L"The source path is not a regular local folder.");
    return canonical;
}

std::wstring SourceId(const std::wstring& watch) {
    exe_copy::Digest directoryId{};
    if (!exe_copy::RootDigest(watch, directoryId))
        Check(ERROR_GEN_FAILURE, L"Cannot identify the source folder.");
    return exe_copy::Hex(directoryId.data(), directoryId.size());
}

std::wstring WorkerCommand(const fs::path& image, const std::wstring& id) {
    return L"\"" + image.wstring() + L"\" --source-service " + id;
}

void ValidateEnrollmentImage(const fs::path& image) {
    if (!FolderService || PathEquals(image.wstring(), ControlImage().wstring())) {
        ValidateControlImage(image);
        return;
    }
    ValidateControlFolder(image.parent_path());
    if (!PathEquals(image.filename().wstring(), WorkerImageName) ||
        image.wstring().find(L'%') != std::wstring::npos || !exe_copy::OpenRead(image.wstring()))
        Check(ERROR_BAD_PATHNAME, L"Use a regular FileClient.exe in a protected local folder without % in its path.");
    CheckProtectedPath(image, DELETE | WRITE_DAC | WRITE_OWNER | FILE_WRITE_DATA |
        FILE_APPEND_DATA | FILE_WRITE_ATTRIBUTES | FILE_WRITE_EA);
}

// Never retarget a worker already registered to the Program Files edition.
bool FolderWorkerInstalled(const fs::path& image, const std::wstring& id) {
    Service manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    Require(manager != nullptr, L"Cannot inspect the service manager.");
    const auto name = client_service::WorkerPrefix + id;
    Service service(OpenServiceW(manager.get(), name.c_str(), SERVICE_QUERY_CONFIG));
    if (!service) {
        const DWORD error = GetLastError();
        if (error == ERROR_SERVICE_DOES_NOT_EXIST) return false;
        Check(error, L"Cannot check the registered folder service.");
    }
    DWORD size = 0;
    QueryServiceConfigW(service.get(), nullptr, 0, &size);
    if (!size) Check(ERROR_INVALID_DATA, L"Cannot determine the registered service configuration.");
    std::vector<BYTE> buffer(size);
    auto config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buffer.data());
    Require(QueryServiceConfigW(service.get(), config, size, &size), L"Cannot inspect the registered service.");
    if (config->dwServiceType != SERVICE_WIN32_OWN_PROCESS || !config->lpBinaryPathName ||
        !PathEquals(config->lpBinaryPathName, WorkerCommand(image, id)) ||
        !config->lpServiceStartName || !PathEquals(config->lpServiceStartName, ServiceAccount))
        Check(ERROR_SERVICE_EXISTS, L"This folder already uses another service configuration. Open its existing controller.");
    return true;
}

// A marker is a hint, never authority to create a worker or change its command.
std::wstring RegisteredSourceAt(const std::wstring& watch, bool enrolling = false) {
    const auto marker = fs::path(watch) / L".FileSyncIdentity";
    std::wstring marked;
    if (Attributes(marker) != INVALID_FILE_ATTRIBUTES) {
        exe_copy::Handle file(CreateFileW(marker.c_str(), GENERIC_READ, FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        BY_HANDLE_FILE_INFORMATION info{};
        DWORD size = 0;
        char data[64]{};
        if (!file || !GetFileInformationByHandle(file.h, &info) || info.nNumberOfLinks != 1 ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
            info.nFileSizeHigh || info.nFileSizeLow != sizeof(data) ||
            !ReadFile(file.h, data, sizeof(data), &size, nullptr) || size != sizeof(data))
            Check(ERROR_INVALID_DATA, L"Cannot verify the source marker. Check FileSync Manager.");
        marked.assign(data, data + sizeof(data));
        if (marked.find_first_not_of(L"0123456789ABCDEF") != std::wstring::npos)
            Check(ERROR_INVALID_DATA, L"Invalid FileSync source marker.");
    }
    const auto original = SourceId(watch);
    std::vector<client_service::SourceStatus> rows;
    Check(client_service::RegisteredPaths(rows), L"Cannot verify registered Client folders.");
    std::wstring match;
    for (const auto& row : rows) {
        const auto other = exe_copy::NormalizeRoot(row.watchRoot);
        if (PathEquals(other, watch)) {
            if (!match.empty() || (!marked.empty() && !PathEquals(marked, row.id)))
                Check(ERROR_DUP_NAME, L"Conflicting FileSync source identity. Check FileSync Manager.");
            match = row.id;
        } else if (PathEquals(row.id, original) || (!marked.empty() && PathEquals(row.id, marked)) ||
                   AtOrUnder(other, watch) || AtOrUnder(watch, other)) {
            Check(ERROR_ALREADY_EXISTS, L"Folder or source ID overlaps an existing registration. Check FileSync Manager.\r\n" + row.watchRoot);
        } else if (enrolling) {
            // Check under the enrollment lock with elevated read access. A
            // moved worker still owns its original tree on the Server.
            const auto key = std::wstring(ServicesKey) + client_service::WorkerPrefix + row.id + L"\\Parameters";
            DWORD bytes = 0;
            auto rc = RegGetValueW(HKEY_LOCAL_MACHINE,key.c_str(),L"StableWatchRoot",RRF_RT_REG_SZ,nullptr,nullptr,&bytes);
            if (rc == ERROR_FILE_NOT_FOUND) continue;
            Check(rc,L"Cannot check the existing source's original Watch folder.");
            if (bytes <= sizeof(wchar_t) || bytes > 32768 * sizeof(wchar_t) || bytes % sizeof(wchar_t))
                Check(ERROR_INVALID_DATA,L"Invalid original Watch folder.");
            std::wstring old(bytes / sizeof(wchar_t),L'\0');
            Check(RegGetValueW(HKEY_LOCAL_MACHINE,key.c_str(),L"StableWatchRoot",RRF_RT_REG_SZ,nullptr,old.data(),&bytes),
                L"Cannot read the original Watch folder.");
            old.resize(bytes / sizeof(wchar_t) - 1);
            if (!PathEquals(SourceId(old),row.id) || AtOrUnder(old,watch) || AtOrUnder(watch,old))
                Check(ERROR_ALREADY_EXISTS,L"Another Client still uses this original data path on the Server.\r\n" + old);
        }
    }
    if (match.empty() && !marked.empty())
        Check(ERROR_NOT_FOUND, L"Source moved or copied. Verify this folder using FileSync Manager before registration.");
    return match;
}

bool ManualStopMarker(const fs::path& marker) {
    const auto attributes = Attributes(marker);
    if (attributes == INVALID_FILE_ATTRIBUTES) return false;
    if (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))
        Check(ERROR_INVALID_DATA, L"Cannot safely verify the stopped state.\r\nPath: " + marker.wstring());
    return true;
}

bool BlocksInitialStart(DWORD managerError) {
    // Do not fall back to unmanaged synchronization when ownership of this
    // data tree is ambiguous or an enrollment/move may still be pending.
    return managerError == ERROR_ALREADY_EXISTS || managerError == ERROR_DUP_NAME ||
        managerError == ERROR_FILE_INVALID || managerError == ERROR_WRONG_DISK ||
        managerError == ERROR_INVALID_DATA || managerError == ERROR_BUSY;
}

void Enroll(const Settings& settings, const fs::path& legacy, std::wstring& managerWarning) {
    const fs::path image = CurrentImage();
    const bool localWorker = FolderService && !PathEquals(image.wstring(), ControlImage().wstring());
    ValidateEnrollmentImage(image);
    const auto watch = SourceDirectory(settings.watch);
    const auto dataRoot = KnownFolder(FOLDERID_ProgramData) / client_service::Name;
    const auto folder = image.parent_path();
    if (AtOrUnder(dataRoot, watch) || AtOrUnder(watch, dataRoot))
        Check(ERROR_INVALID_PARAMETER, L"Choose a Watch folder separate from the FileSync state folder.");
    if (localWorker) {
        if (!PathEquals(folder.wstring(), watch))
            Check(ERROR_INVALID_PARAMETER, L"The folder service can only register the directory containing this FileClient.exe.");
    } else if (AtOrUnder(folder, watch) || AtOrUnder(watch, folder)) {
        Check(ERROR_INVALID_PARAMETER, L"Choose a Watch folder separate from the FileSync program folder.");
    }
    const auto id = SourceId(watch);
    const auto sourceState = dataRoot / L"Workers" / id;
    const auto queue = sourceState / L"event_queues";
    const auto logs = sourceState / L"Logs";

    exe_copy::Handle setupLock(CreateMutexW(nullptr, FALSE, L"Global\\FileSyncClient_Enrollment"));
    Require(static_cast<bool>(setupLock), L"Cannot acquire the setup mutex.");
    const DWORD wait = WaitForSingleObject(setupLock.h, 30000);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED)
        Check(ERROR_BUSY, L"Another FileSync source enrollment is in progress.");
    struct Unlock { HANDLE mutex; ~Unlock() { ReleaseMutex(mutex); } } unlock{setupLock.h};

    const auto existingId = RegisteredSourceAt(watch, true);
    if (!existingId.empty() && (!PathEquals(existingId, id) ||
        Attributes(fs::path(watch) / L".FileSyncIdentity") != INVALID_FILE_ATTRIBUTES))
        Check(ERROR_SERVICE_EXISTS, L"Managed source already enrolled. Use its existing controller.");

    const std::wstring instance = L"Global\\" + instance_identity::ClientKeyForDirectory(L"\\\\?\\" + watch);
    SetLastError(ERROR_SUCCESS);
    exe_copy::Handle desktop(CreateMutexW(nullptr, TRUE, instance.c_str()));
    if (!desktop || GetLastError() == ERROR_ALREADY_EXISTS)
        Check(ERROR_BUSY, L"Close the desktop Client of this folder using Exit before adding its source.");

    Service manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE));
    Require(manager != nullptr, L"Administrator rights are required to install FileSyncClient.");
    constexpr DWORD serviceAccess = SERVICE_CHANGE_CONFIG | SERVICE_QUERY_STATUS | SERVICE_START | DELETE;
    Service prior(OpenServiceW(manager.get(), client_service::Name, SERVICE_QUERY_STATUS | SERVICE_CHANGE_CONFIG));
    if (prior) {
        if (!UsesControlImage(image)) Check(ERROR_SERVICE_EXISTS, L"Remove the legacy single-source service before enrolling.");
        SERVICE_STATUS status{};
        Require(QueryServiceStatus(prior.get(), &status), L"Cannot check the previous service.");
        if (status.dwCurrentState != SERVICE_STOPPED)
            Check(ERROR_BUSY, L"Stop the previous shared service safely before enrolling individual workers.");
        Require(ChangeServiceConfigW(prior.get(), SERVICE_NO_CHANGE, SERVICE_DISABLED,
            SERVICE_NO_CHANGE, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr),
            L"Cannot disable startup of the previous shared service.");
    } else if (GetLastError() != ERROR_SERVICE_DOES_NOT_EXIST) {
        Check(GetLastError(), L"Cannot inspect the previous service.");
    }

    const auto workerImage = localWorker ? image : folder / WorkerImageName;
    if (!localWorker && Attributes(workerImage) == INVALID_FILE_ATTRIBUTES)
        Require(CopyFileW(image.c_str(), workerImage.c_str(), TRUE), L"Cannot install the worker executable.");
    if (!Plain(workerImage, false)) Check(ERROR_BAD_PATHNAME, L"The service worker executable is invalid.");
    CheckProtectedPath(workerImage, DELETE | WRITE_DAC | WRITE_OWNER | FILE_WRITE_DATA |
        FILE_APPEND_DATA | FILE_WRITE_ATTRIBUTES | FILE_WRITE_EA);

    const auto serviceName = client_service::WorkerPrefix + id;
    const auto serviceKey = ServicesKey + serviceName;
    Service service(OpenServiceW(manager.get(), serviceName.c_str(), serviceAccess));
    const bool fresh = !service;
    if (localWorker && !fresh)
        Check(ERROR_SERVICE_EXISTS, L"The source was already registered. Reopen FileClient.exe to manage it.");
    if (fresh) {
        Check(GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST ? ERROR_SUCCESS : GetLastError(),
            L"Cannot open the existing FileSyncClient service.");
        // The manual startup type leaves an incomplete installation dormant.
        const auto arguments = WorkerCommand(workerImage, id);
        const auto display = L"FileSync Client | " + watch.substr(0, 235) + L" | " + id.substr(0, 8);
        service.reset(CreateServiceW(manager.get(), serviceName.c_str(), display.c_str(),
            serviceAccess, SERVICE_WIN32_OWN_PROCESS, SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL, arguments.c_str(),
            nullptr, nullptr, nullptr, ServiceAccount, nullptr));
        Require(service != nullptr, L"Cannot register FileSyncClient.");
    }
    bool configured = false;
    try {
        if (fresh) {
            SERVICE_SID_INFO sidType{SERVICE_SID_TYPE_UNRESTRICTED};
            Require(ChangeServiceConfig2W(service.get(), SERVICE_CONFIG_SERVICE_SID_INFO, &sidType),
                L"Cannot enable the dedicated service SID.");
            wchar_t description[] = L"Synchronizes one enrolled FileSync source folder.";
            SERVICE_DESCRIPTIONW describe{description};
            Require(ChangeServiceConfig2W(service.get(), SERVICE_CONFIG_DESCRIPTION, &describe),
                L"Cannot set the FileSyncClient description.");
        }
        const auto sid = ServiceSid(serviceName);
        auto source = ProtectedRegistryKey(HKEY_LOCAL_MACHINE, serviceKey + L"\\Parameters", sid);
        const bool alreadyPublished = IsPublished(source.get());
        if (alreadyPublished) {
            std::array<wchar_t, client_service::MaxSourcePath + 1> previous{};
            DWORD bytes = sizeof(previous);
            Check(RegGetValueW(source.get(), nullptr, L"WatchRoot", RRF_RT_REG_SZ,
                nullptr, previous.data(), &bytes), L"Cannot read the existing source.");
            if (!PathEquals(SourceDirectory(previous.data()), watch))
                Check(ERROR_ALREADY_EXISTS, L"This source identifier is already used by a different folder.");
        }
        auto descriptor = Descriptor(L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1301bf;;;" + sid + L")");
        SECURITY_ATTRIBUTES security{sizeof(security), descriptor.get(), FALSE};
        const auto dataParent = dataRoot.parent_path();
        if (!exe_copy::PlainRoot(dataParent.wstring()))
            Check(ERROR_BAD_PATHNAME, L"ProgramData must be a regular Windows folder.");
        PSID permission = nullptr;
        Require(ConvertStringSidToSidW(sid.c_str(), &permission), L"Cannot read the service SID.");
        const LocalMemory releaseSid(permission);
        const DWORD changeRights = DELETE | WRITE_DAC | WRITE_OWNER | FILE_DELETE_CHILD |
            FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY | FILE_WRITE_ATTRIBUTES | FILE_WRITE_EA;
        if (!alreadyPublished) {
            auto parentAcl = Descriptor(L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)");
            SECURITY_ATTRIBUTES parentSecurity{sizeof(parentSecurity), parentAcl.get(), FALSE};
            MakeFolder(dataRoot, &parentSecurity);
            CheckProtectedPath(dataRoot, WRITE_DAC | WRITE_OWNER | FILE_DELETE_CHILD);
            const auto workersRoot = dataRoot / L"Workers";
            MakeFolder(workersRoot, &parentSecurity);
            CheckProtectedPath(workersRoot, changeRights);
            for (const auto& protectedFolder : {sourceState, queue, logs}) {
                MakeFolder(protectedFolder, &security);
                CheckProtectedPath(protectedFolder, WRITE_DAC | WRITE_OWNER);
                CheckProtectedPath(protectedFolder, changeRights, permission);
            }
            GrantService(watch, sid, FILE_GENERIC_READ | FILE_GENERIC_EXECUTE);
            const auto oldKey = std::wstring(SourcesParameters) + L"\\" + id;
            HKEY oldHandle = nullptr;
            const auto oldError = RegOpenKeyExW(HKEY_LOCAL_MACHINE, oldKey.c_str(), 0, KEY_READ, &oldHandle);
            RegistryKey old(oldHandle);
            Settings migrated;
            const Settings* chosen = &settings;
            auto previousQueue = legacy;
            bool import = settings.importQueue;
            if (oldError == ERROR_SUCCESS && IsPublished(old.get())) {
                migrated.watch = ReadSetupString(old.get(), L"WatchRoot");
                migrated.ip = ReadSetupString(old.get(), L"ServerIp");
                migrated.token = ReadSetupString(old.get(), L"Token");
                DWORD bytes = sizeof(migrated.port);
                Check(RegGetValueW(old.get(), nullptr, L"Port", RRF_RT_REG_DWORD, nullptr,
                    &migrated.port, &bytes), L"Cannot read the previous Server port.");
                if (!PathEquals(SourceDirectory(migrated.watch), watch))
                    Check(ERROR_INVALID_DATA, L"The previous source points to another folder.");
                previousQueue = ReadSetupString(old.get(), L"QueueDirectory");
                if (!PathEquals(previousQueue.wstring(), (dataRoot / L"Sources" / id / L"event_queues").wstring()))
                    Check(ERROR_BAD_PATHNAME, L"The previous service WAL is outside its expected folder.");
                chosen = &migrated;
                import = Attributes(previousQueue / QueueName(migrated.watch,migrated.ip,migrated.port)) != INVALID_FILE_ATTRIBUTES ||
                    Attributes(previousQueue / (QueueName(migrated.watch,migrated.ip,migrated.port) + L".seg32")) != INVALID_FILE_ATTRIBUTES;
                const auto previousDisabled = dataRoot / L"Sources" / id / L"Logs" / L"disabled";
                const auto disabled = logs / L"disabled";
                if (ManualStopMarker(previousDisabled) && !ManualStopMarker(disabled))
                    Require(CopyFileW(previousDisabled.c_str(), disabled.c_str(), TRUE),
                        L"Cannot preserve the previous source's stopped state.");
            } else if (oldError != ERROR_SUCCESS && oldError != ERROR_FILE_NOT_FOUND && oldError != ERROR_PATH_NOT_FOUND) {
                Check(oldError, L"Cannot read the previous service source for migration.");
            }
            CopyQueue(previousQueue, queue, QueueName(chosen->watch, chosen->ip, chosen->port), import);
            auto display = ProtectedRegistryKey(HKEY_LOCAL_MACHINE, serviceKey + L"\\SourceDisplay", L"IU");
            WriteSourceDisplay(display.get(), *chosen);
            WriteConfig(source.get(), *chosen, queue, logs);
        }
        configured = true;
        SERVICE_STATUS status{};
        Require(QueryServiceStatus(service.get(), &status), L"Cannot check the service after enrollment.");
        if (alreadyPublished && status.dwCurrentState == SERVICE_STOPPED) return;
        ConfigureRecovery(service.get());
        // The worker reads ManagerFolderId only when it starts. This thread
        // owns the enrollment mutex. Do not launch another enrollment helper.
        std::wstring managerDetail;
        const DWORD managerError = alreadyPublished ? ERROR_SUCCESS :
            filesync_manager::EnableNewSource(id, managerDetail);
        if (BlocksInitialStart(managerError)) {
            managerWarning = L"Client registration retained. Startup was not requested because the source could not be verified.\r\n" +
                watch + L"\r\n\r\n" + managerDetail + L"\r\nWindows error " + std::to_wstring(managerError) +
                L".\r\n\r\nResolve the conflict and run Check Manager before enabling or starting this Client. Keep the service and queue.";
            return;
        }
        // An imported stop marker belongs to the operator. Preserve it and
        // let Start selected resume the Client with its existing WAL.
        const bool stoppedByUser = !alreadyPublished && ManualStopMarker(logs / L"disabled");
        if (status.dwCurrentState == SERVICE_STOPPED) {
            if (!stoppedByUser) StartAndWait(service.get());
        } else if (status.dwCurrentState != SERVICE_RUNNING) {
            Check(ERROR_BUSY, L"Source saved. Wait for the service to finish starting or stopping.");
        }
        EnableAutomatic(service.get());
        std::wstring readyDetail;
        const DWORD readyError = !alreadyPublished && !stoppedByUser && !managerError ?
            filesync_manager::ConfirmNewSource(id, readyDetail) : ERROR_SUCCESS;
        if (managerError != ERROR_SUCCESS) {
            managerWarning = L"Client registered. Automatic folder tracking needs attention.\r\n" + watch +
                (stoppedByUser ? L"\r\nManual stop preserved." : L"\r\nWatch folder readiness has not been verified.") +
                L"\r\n\r\nManager check before Client startup\r\n" + managerDetail +
                L"\r\nWindows error " + std::to_wstring(managerError) +
                L".\r\n\r\nSelect this source in Control and use Check Manager, then Enable Manager after resolving the issue. Keep the existing service.";
        } else if (readyError != ERROR_SUCCESS) {
            managerWarning = L"Client registered. Watch folder readiness could not be confirmed.\r\n" + watch +
                L"\r\n\r\n" + readyDetail + L"\r\nWindows error " + std::to_wstring(readyError) +
                L".\r\n\r\nKeep this service and queue. Review Client status and run Check Manager in Control.";
        }
    } catch (...) {
        if (fresh && !configured) DeleteService(service.get());
        throw;
    }
}

class SetupDialog final : public CDialogEx {
public:
    explicit SetupDialog(Settings& settings) : CDialogEx(IDD_SERVICE_INSTALL), settings_(settings) {}
protected:
    BOOL OnInitDialog() override {
        CDialogEx::OnInitDialog();
        fsyn::client_ui::Form(*this);
        GetDlgItem(IDC_INSTALL_TOKEN)->SendMessage(EM_LIMITTEXT, 4096);
        GetDlgItem(IDC_INSTALL_SERVER)->SendMessage(EM_LIMITTEXT, 15);
        GetDlgItem(IDC_INSTALL_PORT)->SendMessage(EM_LIMITTEXT, 5);
        GetDlgItem(IDC_INSTALL_ROOT)->SendMessage(EM_SETREADONLY, TRUE);
        SetDlgItemTextW(IDC_INSTALL_SERVER, settings_.ip.c_str());
        SetDlgItemTextW(IDC_INSTALL_PORT, std::to_wstring(settings_.port).c_str());
        SetDlgItemTextW(IDC_INSTALL_ROOT, settings_.watch.c_str());
        SetDlgItemTextW(IDC_INSTALL_TOKEN, settings_.token.c_str());
        CheckDlgButton(IDC_INSTALL_IMPORT, settings_.importQueue ? BST_CHECKED : BST_UNCHECKED);
        return TRUE;
    }

    std::wstring Text(int id) {
        const auto* widget = GetDlgItem(id);
        if (!widget) return {};
        std::wstring value(static_cast<size_t>(widget->GetWindowTextLengthW()) + 1, L'\0');
        value.resize(GetDlgItemTextW(id, value.data(), static_cast<int>(value.size())));
        return value;
    }

    void OnOK() override {
        const auto port = Text(IDC_INSTALL_PORT);
        settings_.ip = Text(IDC_INSTALL_SERVER);
        if (!ui_path::IsIpv4(settings_.ip) || port.empty() || port.find_first_not_of(L"0123456789") != std::wstring::npos ||
            (settings_.port = wcstoul(port.c_str(), nullptr, 10)) == 0 || settings_.port > 65535) {
            MessageBox(L"Enter the Server IPv4 address and a port from 1 to 65535.", Title, MB_ICONERROR);
            return;
        }
        SecureZeroMemory(settings_.token.data(), settings_.token.size() * sizeof(wchar_t));
        settings_.token = Text(IDC_INSTALL_TOKEN);
        const int tokenBytes = WideCharToMultiByte(CP_ACP, 0, settings_.token.data(),
            static_cast<int>(settings_.token.size()), nullptr, 0, nullptr, nullptr);
        if (tokenBytes <= 0 || tokenBytes > 4096) {
            MessageBox(L"Enter the Server sync token.", Title, MB_ICONERROR);
            return;
        }
        SetDlgItemTextW(IDC_INSTALL_TOKEN, L"");
        settings_.importQueue = IsDlgButtonChecked(IDC_INSTALL_IMPORT) == BST_CHECKED;
        CDialogEx::OnOK();
    }
private:
    Settings& settings_;
};

void ShellFileOperation(const fs::path& directory, const fs::path& source, const wchar_t* newName) {
    const HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(apartment)) Check(static_cast<DWORD>(apartment), L"Cannot start the Windows File Explorer installer.");
    struct Uninitialize { ~Uninitialize() { CoUninitialize(); } } uninitialize;
    const auto checked = [](HRESULT result) {
        if (FAILED(result)) Check(static_cast<DWORD>(result), L"Windows File Explorer could not install the protected controller.");
    };
    CComPtr<IFileOperation> operation;
    checked(operation.CoCreateInstance(CLSID_FileOperation));
    checked(operation->SetOperationFlags(FOF_NOCONFIRMATION | FOF_RENAMEONCOLLISION | FOF_NOERRORUI |
        FOF_NOCONFIRMMKDIR | FOFX_SHOWELEVATIONPROMPT | FOFX_NOCOPYHOOKS));
    CComPtr<IShellItem> target;
    checked(SHCreateItemFromParsingName(directory.c_str(), nullptr, IID_PPV_ARGS(&target)));
    if (source.empty()) {
        checked(operation->NewItem(target, FILE_ATTRIBUTE_DIRECTORY, newName, nullptr, nullptr));
    } else {
        CComPtr<IShellItem> file;
        checked(SHCreateItemFromParsingName(source.c_str(), nullptr, IID_PPV_ARGS(&file)));
        checked(operation->CopyItem(file, target, newName, nullptr));
    }
    checked(operation->PerformOperations());
    BOOL aborted = FALSE;
    checked(operation->GetAnyOperationsAborted(&aborted));
    if (aborted) Check(ERROR_CANCELLED, L"Installation was cancelled.");
}

void InstallControl(const fs::path& target, bool enrolledService) {
    if (enrolledService && Attributes(target) != INVALID_FILE_ATTRIBUTES) {
        ValidateControlImage(target);
        return; // Never replace an installed controller from a data directory.
    }
    const auto source = CurrentImage();
    if ((!PathEquals(source.filename().wstring(), WorkerImageName) && !PathEquals(source.filename().wstring(), client_launch::ZlineImage)) ||
        !exe_copy::PlainRoot(source.parent_path().wstring()))
        Check(ERROR_BAD_PATHNAME, L"Run the FileClient.exe release directly from a regular local folder.");
    auto pinned = exe_copy::OpenRead(source.wstring());
    exe_copy::Digest before{}, copied{};
    if (!pinned || !exe_copy::Hash(pinned.h, before))
        Check(ERROR_ACCESS_DENIED, L"Cannot verify the FileClient.exe release.");
    const auto prompt = L"Install FileClientControl in Program Files with the FileSync Manager Windows service? Manager starts with Windows and tracks registered folders on their original NTFS volume. Approve only a trusted release.\r\n\r\nFile: " +
        source.wstring() + L"\r\nSHA-256: " + exe_copy::Hex(before.data(), before.size());
    if (MessageBoxW(nullptr, prompt.c_str(), Title, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES)
        Check(ERROR_CANCELLED, L"Installation was cancelled.");
    const auto folder = target.parent_path();
    if (Attributes(folder) == INVALID_FILE_ATTRIBUTES && !CreateDirectoryW(folder.c_str(), nullptr)) {
        const DWORD createError = GetLastError();
        if (createError == ERROR_ACCESS_DENIED || createError == ERROR_ELEVATION_REQUIRED)
            ShellFileOperation(folder.parent_path(), {}, client_service::Name);
        else if (createError != ERROR_ALREADY_EXISTS)
            Check(createError, L"Cannot create the FileSync installation folder.\r\n\r\nPath: " + folder.wstring());
        if (Attributes(folder) == INVALID_FILE_ATTRIBUTES)
            Check(ERROR_PATH_NOT_FOUND, L"Windows did not create the FileSync installation folder.\r\n\r\nPath: " + folder.wstring());
    }
    ValidateControlFolder(target.parent_path());
    // An earlier interrupted copy is still untrusted until it matches this
    // launch's pinned release. Never elevate a leftover just because it exists.
    if (Attributes(target) == INVALID_FILE_ATTRIBUTES)
        ShellFileOperation(target.parent_path(), source, ControlName);
    ValidateControlImage(target);
    auto installed = exe_copy::OpenRead(target.wstring());
    if (!installed || !exe_copy::Hash(installed.h, copied) || before != copied)
        Check(ERROR_INVALID_DATA, L"The installed image differs from the verified release. Ask an administrator to review the installed file.");
}

std::wstring UserSid(HANDLE token) {
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<BYTE> data(size);
    Require(size != 0 && GetTokenInformation(token, TokenUser, data.data(), size, &size), L"Cannot identify the opening account.");
    LPWSTR value = nullptr;
    Require(ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(data.data())->User.Sid, &value),
        L"Cannot encode the opening account.");
    const LocalMemory release(value);
    return value;
}

struct Enrollment {
    DWORD size = sizeof(Enrollment);
    DWORD port = 0;
    DWORD importQueue = 0;
    wchar_t ip[16]{};
    wchar_t watch[client_service::MaxSourcePath + 1]{};
    wchar_t token[4097]{};
    ~Enrollment() { SecureZeroMemory(token, sizeof(token)); }
};

DWORD FinishPipe(HANDLE pipe, OVERLAPPED& operation, BOOL done, DWORD transferred, DWORD expected, DWORD timeout) {
    if (!done) {
        const DWORD first = GetLastError();
        if (first != ERROR_IO_PENDING) return first;
        const DWORD wait = WaitForSingleObject(operation.hEvent, timeout);
        if (wait != WAIT_OBJECT_0) {
            CancelIoEx(pipe, &operation);
            GetOverlappedResult(pipe, &operation, &transferred, TRUE);
            return wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : ERROR_GEN_FAILURE;
        }
        if (!GetOverlappedResult(pipe, &operation, &transferred, FALSE)) return GetLastError();
    }
    return transferred == expected ? ERROR_SUCCESS : ERROR_INVALID_DATA;
}

DWORD Exchange(HANDLE pipe, bool writing, void* data, DWORD bytes, DWORD timeout = 15000) {
    exe_copy::Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event) return GetLastError();
    OVERLAPPED operation{};
    operation.hEvent = event.h;
    DWORD transferred = 0;
    const BOOL done = writing ? WriteFile(pipe, data, bytes, &transferred, &operation) :
        ReadFile(pipe, data, bytes, &transferred, &operation);
    return FinishPipe(pipe, operation, done, transferred, bytes, timeout);
}

void LaunchEnrollment(const fs::path& image, const Settings& settings) {
    HANDLE rawToken = nullptr;
    Require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &rawToken), L"Cannot identify the opening account.");
    const exe_copy::Handle token(rawToken);
    const auto descriptor = Descriptor(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;" + UserSid(token.h) + L")");
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor.get(), FALSE};
    exe_copy::Id nonce{};
    if (!exe_copy::Random(nonce)) Check(ERROR_GEN_FAILURE, L"Cannot create an enrollment request.");
    const auto key = exe_copy::Hex(nonce.data(), nonce.size());
    const auto endpoint = EnrollmentPipePrefix + key;
    exe_copy::Handle pipe(CreateNamedPipeW(endpoint.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
        FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS,
        1, sizeof(DWORD), sizeof(Enrollment), 0, &security));
    Require(static_cast<bool>(pipe), L"Cannot open the private enrollment channel.");
    const auto argument = EnrollmentArgument + key;
    const auto folder = image.parent_path();
    SHELLEXECUTEINFOW launch{};
    launch.cbSize = sizeof(launch);
    launch.fMask = SEE_MASK_NOASYNC | SEE_MASK_NOCLOSEPROCESS;
    launch.lpVerb = L"runas";
    launch.lpFile = image.c_str();
    launch.lpParameters = argument.c_str();
    launch.lpDirectory = folder.c_str();
    launch.nShow = SW_SHOWNORMAL;
    Require(ShellExecuteExW(&launch), L"Cannot approve enrollment with administrator rights.");
    const exe_copy::Handle helper(launch.hProcess);
    Require(static_cast<bool>(helper), L"Cannot identify the elevated controller.");

    exe_copy::Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    Require(static_cast<bool>(event), L"Cannot prepare the enrollment connection.");
    OVERLAPPED connection{};
    connection.hEvent = event.h;
    const BOOL connected = ConnectNamedPipe(pipe.h, &connection);
    if (!connected && GetLastError() != ERROR_PIPE_CONNECTED)
        Check(FinishPipe(pipe.h, connection, connected, 0, 0, 15000), L"The elevated controller did not connect.");
    ULONG client = 0;
    if (!GetNamedPipeClientProcessId(pipe.h, &client) || client != GetProcessId(helper.h))
        Check(ERROR_ACCESS_DENIED, L"The elevation connection was not from the expected controller.");
    Enrollment request;
    request.port = settings.port;
    request.importQueue = settings.importQueue ? 1 : 0;
    if (settings.ip.size() >= std::size(request.ip) || settings.watch.size() >= std::size(request.watch) ||
        settings.token.size() >= std::size(request.token) || wcscpy_s(request.ip, settings.ip.c_str()) ||
        wcscpy_s(request.watch, settings.watch.c_str()) || wcscpy_s(request.token, settings.token.c_str()))
        Check(ERROR_INVALID_DATA, L"The source settings exceed supported limits.");
    Check(Exchange(pipe.h, true, &request, sizeof(request)), L"Cannot send the source settings.");
    SecureZeroMemory(request.token, sizeof(request.token));
    DWORD result = ERROR_GEN_FAILURE;
    // Includes the enrollment lock, Manager startup, worker startup and its
    // separate local watch-folder readiness check.
    Check(Exchange(pipe.h, false, &result, sizeof(result), 240000), L"No enrollment result was returned. Check the controller for details.");
    if (result != ERROR_SUCCESS) Check(ERROR_CANCELLED, L"The source was not added.");
}

void ProcessEnrollment(std::wstring_view key) {
    if (key.size() != sizeof(exe_copy::Id) * 2 || key.find_first_not_of(L"0123456789ABCDEF") != std::wstring_view::npos)
        Check(ERROR_INVALID_PARAMETER, L"Invalid enrollment request.");
    ValidateEnrollmentImage(CurrentImage());
    const auto endpoint = EnrollmentPipePrefix + std::wstring(key);
    exe_copy::Handle pipe(CreateFileW(endpoint.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
        OPEN_EXISTING, FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
    Require(static_cast<bool>(pipe), L"Cannot connect to the opening FileClient.");
    DWORD outcome = ERROR_GEN_FAILURE;
    std::wstring managerWarning;
    std::wstring failure;
    try {
        ULONG parent = 0;
        Require(GetNamedPipeServerProcessId(pipe.h, &parent), L"Cannot identify the opening FileClient.");
        exe_copy::Handle caller(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, parent));
        Require(static_cast<bool>(caller), L"Cannot identify the opening account.");
        HANDLE callerToken = nullptr;
        Require(OpenProcessToken(caller.h, TOKEN_QUERY | TOKEN_IMPERSONATE, &callerToken),
            L"Cannot read the opening account.");
        const exe_copy::Handle token(callerToken);
        Enrollment request;
        Check(Exchange(pipe.h, false, &request, sizeof(request)), L"Cannot read the enrollment request.");
        if (request.size != sizeof(request) || request.ip[15] || request.watch[client_service::MaxSourcePath] ||
            request.token[4096] || !request.token[0] || !ui_path::IsIpv4(std::wstring_view(request.ip)) ||
            !request.port || request.port > 65535 || request.importQueue > 1)
            Check(ERROR_INVALID_DATA, L"The enrollment request has invalid source settings.");
        Settings settings{request.ip, request.watch, request.token, request.port, request.importQueue == 1};
        SecureZeroMemory(request.token, sizeof(request.token));
        const auto legacy = KnownFolder(FOLDERID_LocalAppData, token.h) / L"FileSync" / L"event_queues";
        Enroll(settings, legacy, managerWarning);
        outcome = ERROR_SUCCESS;
    } catch (const SetupError& error) {
        outcome = error.code;
        failure = error.message;
    } catch (const std::exception&) {
        failure = L"Cannot complete enrollment. Existing source data have been retained.";
    }
    // Keep the pipe around until the caller consumes the one-word reply.
    if (Exchange(pipe.h, true, &outcome, sizeof(outcome)) == ERROR_SUCCESS) FlushFileBuffers(pipe.h);
    // User interaction must not hold the enrollment mutex or delay the pipe reply.
    if (outcome != ERROR_SUCCESS) ShowError({failure, outcome});
    else if (!managerWarning.empty())
        MessageBoxW(nullptr, managerWarning.c_str(), Title, MB_OK | MB_ICONWARNING);
}

void OpenController(const fs::path& image) {
    const auto folder = image.parent_path();
    const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", image.c_str(), nullptr,
        folder.c_str(), SW_SHOWNORMAL));
    if (result <= 32) Check(static_cast<DWORD>(result), L"Cannot open the FileSync controller.");
}

struct UpdateFolders {
    fs::path controller = ControlImage();
    fs::path client = controller.parent_path();
    fs::path privateRoot = KnownFolder(FOLDERID_ProgramFiles) / L"FileSyncManagedUpdate";
    fs::path host = privateRoot / L"FileSyncUpdateHost.exe";
    fs::path staging = client / L"FileSyncUpdates";
    fs::path legacyStaging = client.parent_path() / L"FileSyncUpdates";
};

struct UpdateLock {
    exe_copy::Handle handle;
    explicit UpdateLock(DWORD timeout) {
        const auto descriptor = Descriptor(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)");
        SECURITY_ATTRIBUTES security{sizeof(security), descriptor.get(), FALSE};
        handle.reset(CreateMutexW(&security, FALSE, L"Global\\FileSyncClient_Enrollment"));
        Require(static_cast<bool>(handle), L"Cannot open the FileSync maintenance lock.");
        const auto wait = WaitForSingleObject(handle.h, timeout);
        if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED)
            Check(wait == WAIT_TIMEOUT ? ERROR_BUSY : GetLastError(), L"Wait for the current update or enrollment and retry.");
    }
    ~UpdateLock() { ReleaseMutex(handle.h); }
};

constexpr DWORD FileChangeRights = DELETE | WRITE_DAC | WRITE_OWNER | FILE_WRITE_DATA |
    FILE_APPEND_DATA | FILE_WRITE_ATTRIBUTES | FILE_WRITE_EA;

void ValidateOptionalUpdateFile(const fs::path& path) {
    if (Attributes(path) == INVALID_FILE_ATTRIBUTES) return;
    if (!Plain(path, false)) Check(ERROR_INVALID_DATA, L"An update state file is not a regular file.");
    CheckProtectedPath(path, FileChangeRights);
}

void ValidateUpdateState(const UpdateFolders& folders) {
    ValidateControlFolder(folders.privateRoot);
    ValidateControlFolder(folders.client);
    ValidateOptionalUpdateFile(folders.privateRoot / L"approved-sha256.txt");
    ValidateOptionalUpdateFile(folders.privateRoot / L"publisher-sha256.txt");
    ValidateOptionalUpdateFile(folders.privateRoot / L"transaction-v4.bin");
    ValidateOptionalUpdateFile(folders.privateRoot / L"local-transaction-v4.bin");
    ValidateOptionalUpdateFile(folders.privateRoot / L"FileClient.previous-v4.exe");
    ValidateOptionalUpdateFile(folders.privateRoot / L"FileClientControl.previous-v4.exe");
    ValidateOptionalUpdateFile(folders.privateRoot / L"FileClient.local-previous-v4.exe");
    ValidateOptionalUpdateFile(folders.privateRoot / L"FileClientControl.local-previous-v4.exe");
    ValidateOptionalUpdateFile(folders.client / WorkerImageName);
    ValidateOptionalUpdateFile(folders.client / L"FileClient.update.pending");
    ValidateOptionalUpdateFile(folders.client / L"FileClientControl.update.pending");
    ValidateOptionalUpdateFile(folders.controller);
}

void ValidateUpdateHostImage(const UpdateFolders& folders, const fs::path& image) {
    if (!PathEquals(image.wstring(), folders.host.wstring()) || !Plain(image, false))
        Check(ERROR_BAD_PATHNAME, L"The update host must run from its protected FileSync folder.");
    ValidateControlFolder(folders.privateRoot);
    CheckProtectedPath(image, FileChangeRights);
}

void ValidateUpdateInbox(const UpdateFolders& folders) {
    ValidateControlFolder(folders.privateRoot / L"Status");
    if (Attributes(folders.staging) != INVALID_FILE_ATTRIBUTES)
        ValidateControlFolder(folders.staging);
}

void RequireElevatedAdmin() {
    BYTE group[SECURITY_MAX_SID_SIZE]{};
    DWORD length = sizeof(group);
    Require(CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, group, &length), L"Cannot identify Windows Administrators.");
    BOOL admin = FALSE;
    Require(CheckTokenMembership(nullptr, group, &admin), L"Cannot check administrator permissions.");
    if (!admin) Check(ERROR_ELEVATION_REQUIRED, L"Run this command from an elevated Command Prompt.");
}

void InstallUpdateImage(const fs::path& target) {
    ValidateControlFolder(target.parent_path());
    const auto source = CurrentImage();
    if ((!PathEquals(source.filename().wstring(), ControlName) && !PathEquals(source.filename().wstring(), WorkerImageName) && !PathEquals(source.filename().wstring(), client_launch::ZlineImage)) ||
        !exe_copy::PlainRoot(source.parent_path().wstring()))
        Check(ERROR_BAD_PATHNAME, L"Run FileClient.exe directly from the trusted release folder.");
    auto input = exe_copy::OpenRead(source.wstring());
    exe_copy::Digest releaseHash{}, installedHash{};
    if (!input || !exe_copy::Hash(input.h, releaseHash))
        Check(ERROR_ACCESS_DENIED, L"Cannot verify the packaged FileClientControl.exe.");
    const bool installed = Attributes(target) != INVALID_FILE_ATTRIBUTES;
    if (installed) {
        ValidateOptionalUpdateFile(target);
        auto previous = exe_copy::OpenRead(target.wstring());
        if (!previous || !exe_copy::Hash(previous.h, installedHash))
            Check(ERROR_ACCESS_DENIED, L"Cannot read the installed controller. Use Exit Control if it is running.");
        if (releaseHash == installedHash) return;
    }
    exe_copy::Id nonce{};
    if (!exe_copy::Random(nonce)) Check(ERROR_GEN_FAILURE, L"Cannot prepare a controller update file.");
    const auto base = target.wstring() + L"." + exe_copy::Hex(nonce.data(), nonce.size());
    const auto stage = base + L".tmp";
    const auto backup = base + L".bak";
    auto output = exe_copy::CreateNew(stage);
    if (!output) Check(GetLastError(), L"Cannot prepare the controller update file.");
    struct RemoveStage { const std::wstring& path; ~RemoveStage() { DeleteFileW(path.c_str()); } } cleanup{stage};
    exe_copy::Digest copied{};
    if (!exe_copy::CopyHandle(input.h, output.h) || !exe_copy::Hash(output.h, copied) || copied != releaseHash)
        Check(ERROR_WRITE_FAULT, L"Cannot copy the verified controller.");
    output.reset();
    Check(managed_update::SetUpdateFileOwner(stage), L"Cannot assign ownership of the staged controller to Administrators.");
    CheckProtectedPath(stage, FileChangeRights);
    const bool replaced = installed ? !!ReplaceFileW(target.c_str(), stage.c_str(), backup.c_str(), 0, nullptr, nullptr) :
        !!MoveFileExW(stage.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH);
    if (!replaced) {
        const DWORD error = GetLastError();
        if (installed && Attributes(target) == INVALID_FILE_ATTRIBUTES && Plain(backup, false))
            MoveFileExW(backup.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH);
        Check(error, L"Cannot replace the FileSync update executable. Close Control and wait for the update task to finish.");
    }
    ValidateOptionalUpdateFile(target);
    if (installed) DeleteFileW(backup.c_str());
}

void AddUpdateTrust(const fs::path& path, std::wstring_view hex) {
    if (hex.size() != 64 || hex.find_first_not_of(L"0123456789ABCDEFabcdef") != std::wstring_view::npos)
        Check(ERROR_INVALID_PARAMETER, L"An approved hash or publisher fingerprint must be a 64-digit SHA-256 value.");
    ValidateOptionalUpdateFile(path);
    std::string contents;
    if (Attributes(path) != INVALID_FILE_ATTRIBUTES) {
        auto file = exe_copy::OpenRead(path.wstring());
        LARGE_INTEGER length{};
        if (!file || !GetFileSizeEx(file.h, &length) || length.QuadPart < 0 || length.QuadPart > 32768)
            Check(ERROR_INVALID_DATA, L"Cannot read the protected update trust configuration.");
        contents.resize(static_cast<size_t>(length.QuadPart));
        DWORD read = 0;
        if (length.QuadPart && (!ReadFile(file.h, contents.data(), static_cast<DWORD>(contents.size()), &read, nullptr) ||
            read != contents.size())) Check(ERROR_READ_FAULT, L"Cannot read the protected update trust configuration.");
    }
    std::string digest;
    digest.reserve(hex.size());
    for (const auto c : exe_copy::Fold(std::wstring(hex))) digest.push_back(static_cast<char>(c));
    if (contents.find(digest) != std::string::npos) return;
    if (!contents.empty() && contents.back() != '\n') contents += '\n';
    contents += digest + "\n";
    if (contents.size() > 32768) Check(ERROR_BUFFER_OVERFLOW, L"The update trust configuration is full.");
    Check(managed_update::WriteUpdateFile(path, contents, true), L"Cannot store the protected update trust configuration.");
}

DWORD ChangeUpdateWorker(const fs::path& worker, std::wstring_view arguments) {
    Service manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    Require(manager != nullptr, L"Cannot connect to the Windows Service Control Manager.");
    // "FSC2" distinguishes an update-capable controller from an old GUI that exits with zero.
    if (arguments == L"probe") return 0x46534332u;

    const auto delimiter = arguments.find(L' ');
    if (delimiter == std::wstring_view::npos) return ERROR_INVALID_PARAMETER;
    const auto action = arguments.substr(0, delimiter);
    const auto start = action == L"start";
    if (!start && action != L"stop" && action != L"stop-checked") return ERROR_INVALID_PARAMETER;
    const auto id = std::wstring(arguments.substr(delimiter + 1));
    if (id.size() != 64 || id.find_first_not_of(L"0123456789ABCDEFabcdef") != std::wstring::npos)
        return ERROR_INVALID_PARAMETER;
    const auto name = client_service::WorkerPrefix + id;
    const DWORD access = SERVICE_QUERY_CONFIG | SERVICE_QUERY_STATUS | SERVICE_ENUMERATE_DEPENDENTS |
        (start ? SERVICE_START : SERVICE_STOP);
    Service service(OpenServiceW(manager.get(), name.c_str(), access));
    Require(service != nullptr, L"Cannot open the enrolled FileSync worker.");
    ValidateUpdateWorker(service.get(), worker, id, start);
    if (start) StartUpdateWorker(service.get());
    else StopUpdateWorker(service.get(), action == L"stop-checked");
    return ERROR_SUCCESS;
}

DWORD ControlLocalUpdateWorker(std::wstring_view arguments) {
    try {
        return ChangeUpdateWorker(ControlImage().parent_path() / WorkerImageName, arguments);
    } catch (const SetupError& error) {
        return error.code;
    } catch (const std::bad_alloc&) {
        return ERROR_OUTOFMEMORY;
    } catch (...) {
        return ERROR_GEN_FAILURE;
    }
}

managed_update::TransactionPaths LocalTransactionPaths(const UpdateFolders& folders) {
    return {(folders.client / WorkerImageName).wstring(),
        (folders.client / L"FileClient.update.pending").wstring(),
        (folders.privateRoot / L"FileClient.local-previous-v4.exe").wstring(),
        (folders.privateRoot / L"local-transaction-v4.bin").wstring(),
        folders.controller.wstring(),
        (folders.client / L"FileClientControl.update.pending").wstring(),
        (folders.privateRoot / L"FileClientControl.local-previous-v4.exe").wstring()};
}

void RequireNoAgentTransaction(const UpdateFolders& folders) {
    for (const auto* name : {L"transaction.json", L"transaction-v3.bin", L"transaction-v4.bin"}) {
        if (Attributes(folders.privateRoot / name) != INVALID_FILE_ATTRIBUTES)
            Check(ERROR_BUSY, L"An earlier FileSync agent update is pending recovery. Let that update finish first.");
    }
}

void StageLocalWorker(const managed_update::TransactionPaths& paths, HANDLE source, const exe_copy::Digest& expected) {
    if (!DeleteFileW(paths.staged.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND)
        Check(GetLastError(), L"Cannot clear the previous FileSync staging file.");
    const auto descriptor = Descriptor(L"O:BA");
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor.get(), FALSE};
    auto target = exe_copy::Handle(CreateFileW(paths.staged.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
        &security, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!target || !exe_copy::PlainHandle(target.h))
        Check(ERROR_WRITE_FAULT, L"Cannot prepare the new FileClient.exe.");
    exe_copy::Digest actual{};
    if (!exe_copy::CopyHandle(source, target.h) || !exe_copy::Hash(target.h, actual) || actual != expected)
        Check(ERROR_CRC, L"The prepared FileClient.exe does not match the verified release.");
}

void CheckReplaceableController(const fs::path& controller) {
    auto image = exe_copy::Handle(CreateFileW(controller.c_str(), DELETE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    Require(static_cast<bool>(image), L"Use Exit Control to close FileClientControl.exe before applying the update.");
}

void FinishLocalUpdate(const managed_update::TransactionPaths& paths, const managed_update::Outcome& result) {
    using managed_update::State;
    if (result.state == State::Updated || result.state == State::RolledBack) {
        Check(managed_update::AcknowledgeTransaction(paths), L"Could not finalize the FileSync update record. Reopen the staged FileClient.exe to finish.");
        if (result.state == State::RolledBack)
            Check(result.error ? result.error : ERROR_OPERATION_ABORTED, L"Update failed. The previous EXEs and service states were restored.");
        return;
    }
    if (result.state == State::Rejected) {
        if (Attributes(paths.journal) == INVALID_FILE_ATTRIBUTES) DeleteFileW(paths.staged.c_str());
        Check(result.error ? result.error : ERROR_GEN_FAILURE, L"FileSync rejected the update before stopping services.");
    }
    Check(result.error ? result.error : ERROR_RETRY,
        L"FileSync still needs to recover. Keep the staged FileClient.exe and run it again as administrator.");
}
}

bool IsStagedUpdateImage() {
    try {
        const UpdateFolders folders;
        return PathEquals(CurrentImage().wstring(), (folders.legacyStaging / WorkerImageName).wstring());
    } catch (...) { return false; }
}

void ChooseInstalledClientCopy(HWND owner, const std::wstring& path) {
    try {
        const auto image = CurrentImage();
        ValidateControlImage(image);
        const auto destination = image.parent_path() / WorkerImageName;
        if (PathEquals(path, destination.wstring())) {
            MessageBoxW(owner, L"The selected EXE is already the installed FileClient.exe.", Title, MB_OK | MB_ICONINFORMATION);
            return;
        }
        if (const auto error = client_service::CheckWorkersStopped())
            Check(error, L"Use Stop all and wait for every FileSync service to stop. All sources use the same installed EXE.");
        auto input = exe_copy::OpenRead(path);
        if (!input) Check(ERROR_ACCESS_DENIED, L"Cannot read the selected FileClient.exe.");
        Check(exe_copy::ValidateFileClientImage(input.h), L"Select a valid FileClient.exe for Release x64.");
        exe_copy::Digest digest{};
        if (!exe_copy::Hash(input.h, digest))
            Check(ERROR_READ_FAULT, L"Cannot verify the selected FileClient.exe.");
        const auto parameters = std::wstring(CopyInstalledArgument) + L" \"" + path + L"\" " +
            exe_copy::Hex(digest.data(), digest.size());
        SHELLEXECUTEINFOW launch{};
        launch.cbSize = sizeof(launch);
        launch.fMask = SEE_MASK_NOASYNC;
        launch.hwnd = owner;
        launch.lpVerb = L"runas";
        launch.lpFile = image.c_str();
        launch.lpParameters = parameters.c_str();
        launch.nShow = SW_SHOWNORMAL;
        if (!ShellExecuteExW(&launch)) {
            const auto error = GetLastError();
            if (error != ERROR_CANCELLED) Check(error, L"Cannot start the elevated FileClient copy.");
        }
    } catch (const SetupError& error) {
        ShowError(error, owner);
    } catch (...) {
        ShowError({L"Cannot prepare the FileClient copy.", ERROR_GEN_FAILURE}, owner);
    }
}

DWORD RunInstalledClientCopy() {
    try {
        RequireElevatedAdmin();
        const auto controller = CurrentImage();
        ValidateControlImage(controller);
        int count = 0;
        auto args = CommandLineToArgvW(GetCommandLineW(), &count);
        const LocalMemory release(args);
        if (!args || count != 4) Check(ERROR_INVALID_PARAMETER, L"Select FileClient.exe from the Control window.");
        const fs::path source(args[2]);
        const auto destination = controller.parent_path() / WorkerImageName;
        if (!source.is_absolute())
            Check(ERROR_BAD_PATHNAME, L"Select the release EXE by its full path.");
        if (PathEquals(source.wstring(), destination.wstring())) return ERROR_SUCCESS;
        auto file = exe_copy::OpenRead(source.wstring());
        if (!file) Check(ERROR_ACCESS_DENIED, L"Cannot read the selected FileClient.exe under administrator rights.");
        Check(exe_copy::ValidateFileClientImage(file.h), L"Select a valid FileClient.exe for Release x64.");
        exe_copy::Digest digest{};
        if (!exe_copy::Hash(file.h, digest) || !PathEquals(exe_copy::Hex(digest.data(), digest.size()), args[3]))
            Check(ERROR_CRC, L"The release changed after selection. Select the file again.");
        std::wstring backup;
        {
            const UpdateLock lock(30000);
            RequireNoAgentTransaction(UpdateFolders{});
            ValidateOptionalUpdateFile(destination);
            if (const auto error = client_service::CheckWorkersStopped())
                Check(error, L"Use Stop all and wait for every FileSync service to stop.");
            const auto error = exe_copy::ReplaceInstalledFile(file.h, digest, destination.wstring(),
                client_service::CheckWorkersStopped, backup);
            if (error) {
                auto detail = std::wstring(L"Cannot replace ") + destination.wstring();
                if (!backup.empty()) detail += L"\r\nBackup: " + backup;
                Check(error, detail);
            }
        }
        auto message = L"Updated " + destination.wstring() + L". Use Start selected when ready.";
        if (!backup.empty()) message += L"\r\nBackup: " + backup;
        MessageBoxW(nullptr, message.c_str(), Title, MB_OK | MB_ICONINFORMATION);
        return ERROR_SUCCESS;
    } catch (const SetupError& error) {
        ShowError(error);
        return error.code;
    } catch (...) {
        ShowError({L"Cannot replace the installed FileClient.exe.", ERROR_GEN_FAILURE});
        return ERROR_GEN_FAILURE;
    }
}

void CopyStoppedClientFolders(HWND owner, const std::wstring& path) {
    try {
        ValidateControlImage(CurrentImage());
        auto input = exe_copy::OpenRead(path);
        if (!input) Check(ERROR_ACCESS_DENIED, L"Cannot read the selected EXE.");
        Check(exe_copy::ValidateFileClientImage(input.h), L"Select a valid FileClient release EXE for x64.");
        exe_copy::Digest digest{};
        if (!exe_copy::Hash(input.h, digest)) Check(ERROR_READ_FAULT, L"Cannot verify the selected EXE.");
        std::vector<client_service::SourceStatus> sources;
        Check(client_service::ListStoppedClientFolders(sources), L"Cannot read the stopped FileSync services.");
        if (sources.empty()) {
            MessageBoxW(owner, L"Stop the FileSync sources you want to update and wait for them to stop.",
                Title, MB_OK | MB_ICONINFORMATION);
            return;
        }

        size_t copied = 0, alreadyCurrent = 0, failed = 0, retainedBackups = 0;
        std::wstring details;
        for (const auto& source : sources) {
            std::wstring backup;
            try {
                Check(source.error, L"Cannot read the registered Watch folder.");
                const auto folder = SourceDirectory(source.watchRoot);
                Check(client_service::VerifyUpdateFolder(source.id,folder),
                    L"Cannot verify the stopped source's location. Check FileSync Manager and administrator access.");
                auto destination = fs::path(folder) / WorkerImageName;
                if (Attributes(destination) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND)
                    destination = fs::path(folder) / client_launch::ZlineImage;
                const auto checkStopped = [&] {
                    if(const auto e=client_service::CheckWorkerStopped(source.id))return e;
                    return client_service::VerifyUpdateFolder(source.id,folder);
                };
                Check(checkStopped(), L"The service is no longer stopped.");
                if (PathEquals(destination.wstring(), path)) {
                    ++alreadyCurrent;
                    continue;
                }
                Check(exe_copy::ReplaceInstalledFile(input.h, digest, destination.wstring(), checkStopped,
                    backup, exe_copy::ExeDestination::ClientFolder), L"Cannot replace FileClient.exe.");
                ++copied;
                if (!backup.empty()) ++retainedBackups;
            } catch (const SetupError& error) {
                ++failed;
                if (failed <= 8) {
                    details += L"\r\n" + (source.watchRoot.empty() ? source.id : source.watchRoot) +
                        L"\r\n" + error.message + L" (Windows error " + std::to_wstring(error.code) + L")\r\n";
                    if (!backup.empty()) details += L"Backup: " + backup + L"\r\n";
                }
            }
        }
        auto message = L"Updated " + std::to_wstring(copied) + L" folder(s).";
        if(copied)message+=L"\r\nFor managed folder services, select the stopped sources and click Enable Manager to approve the new EXE before the next move.";
        if (alreadyCurrent) message += L" Selected file already in " + std::to_wstring(alreadyCurrent) + L" folder(s).";
        if (failed) message += L" Failed in " + std::to_wstring(failed) + L" folder(s).\r\n" + details;
        if (retainedBackups) message += L" Backups were retained next to " + std::to_wstring(retainedBackups) + L" replaced file(s).";
        MessageBoxW(owner, message.c_str(), Title, MB_OK | (failed ? MB_ICONWARNING : MB_ICONINFORMATION));
    } catch (const SetupError& error) {
        ShowError(error, owner);
    } catch (...) {
        ShowError({L"Cannot finish copying EXEs to the stopped Client folders.", ERROR_GEN_FAILURE}, owner);
    }
}

DWORD RunStagedUpdate() {
    try {
        RequireElevatedAdmin();
        const UpdateFolders folders;
        if (!IsStagedUpdateImage()) Check(ERROR_BAD_PATHNAME, L"Open FileClient.exe from Program Files\\FileSyncUpdates.");
        ValidateControlFolder(folders.legacyStaging);
        const auto source = CurrentImage();
        ValidateOptionalUpdateFile(source);
        auto input = exe_copy::OpenRead(source.wstring());
        exe_copy::Digest releaseHash{};
        if (!input || !exe_copy::Hash(input.h, releaseHash))
            Check(ERROR_READ_FAULT, L"Cannot read the staged FileClient.exe.");
        {
            const UpdateLock lock(30000);
            std::wstring detail;
            const auto prepared = managed_update::PrepareNativeAgentStateDirectory(folders.privateRoot, detail);
            Check(prepared, detail.empty() ? L"Cannot prepare FileSync rollback storage." : detail);
            ValidateUpdateState(folders);
            RequireNoAgentTransaction(folders);
            const auto paths = LocalTransactionPaths(folders);
            const auto recovered = managed_update::RecoverTransaction(paths, ControlLocalUpdateWorker);
            if (recovered.state != managed_update::State::NoTransaction) {
                FinishLocalUpdate(paths, recovered);
            } else {
                ValidateControlImage(folders.controller);
                if (!Plain(folders.client / WorkerImageName, false))
                    Check(ERROR_FILE_NOT_FOUND, L"Enroll at least one FileSync source as a Windows Service before updating.");
                const auto hash = exe_copy::Hex(releaseHash.data(), releaseHash.size());
                const auto message = L"Update FileClient.exe and FileClientControl.exe on this PC? Use the SHA-256 "
                    L"from your verified release to confirm the file.\r\n\r\nSHA-256: " + hash;
                if (MessageBoxW(nullptr, message.c_str(), Title, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES)
                    return ERROR_CANCELLED;
                CheckReplaceableController(folders.controller);
                exe_copy::Id job{};
                if (!exe_copy::Random(job)) Check(ERROR_GEN_FAILURE, L"Cannot create the FileSync update request.");
                StageLocalWorker(paths, input.h, releaseHash);
                FinishLocalUpdate(paths, managed_update::ApplyLocalTransaction(
                    paths, exe_copy::Hex(job.data(), job.size()), releaseHash, ControlLocalUpdateWorker));
            }
        }
        MessageBoxW(nullptr, L"FileClient.exe and FileClientControl.exe are up to date. All enrolled FileSync services were started.",
            Title, MB_OK | MB_ICONINFORMATION);
        return ERROR_SUCCESS;
    } catch (const SetupError& error) {
        ShowError(error);
        return error.code;
    } catch (const std::bad_alloc&) {
        return ERROR_OUTOFMEMORY;
    } catch (...) {
        ShowError({L"Cannot apply the FileSync update.", ERROR_GEN_FAILURE});
        return ERROR_GEN_FAILURE;
    }
}

DWORD RunManagedUpdateControl(std::wstring_view arguments) {
    try {
        RequireSystemAccount();
        const UpdateFolders folders;
        const auto image = CurrentImage();
        if (PathEquals(image.wstring(), folders.host.wstring())) ValidateUpdateHostImage(folders, image);
        else ValidateControlImage(image);
        if (!exe_copy::OpenRead(image.wstring()))
            Check(ERROR_INVALID_DATA, L"The installed update controller must have exactly one link.");
        return ChangeUpdateWorker(folders.client / WorkerImageName, arguments);
    } catch (const SetupError& error) {
        return error.code;
    } catch (const std::bad_alloc&) {
        return ERROR_OUTOFMEMORY;
    } catch (...) {
        return ERROR_GEN_FAILURE;
    }
}

DWORD RunNativeUpdateAgent() {
    try {
        RequireSystemAccount();
        const UpdateFolders folders;
        ValidateUpdateHostImage(folders, CurrentImage());
        const UpdateLock lock(15000);
        ValidateUpdateState(folders);
        if (Attributes(folders.privateRoot / L"local-transaction-v4.bin") != INVALID_FILE_ATTRIBUTES)
            return ERROR_BUSY;
        ValidateUpdateInbox(folders);
        return managed_update::ProcessInbox(folders.client, folders.privateRoot);
    } catch (const SetupError& error) {
        return error.code;
    } catch (const std::bad_alloc&) {
        return ERROR_OUTOFMEMORY;
    } catch (...) {
        return ERROR_GEN_FAILURE;
    }
}

DWORD RunNativeUpdateSetup(bool approveOnly) {
    bool quiet = false;
    try {
        int count = 0;
        auto args = CommandLineToArgvW(GetCommandLineW(), &count);
        const LocalMemory release(args);
        Require(args != nullptr, L"Cannot read update setup arguments.");
        for (int i = 2; i < count; ++i) if (std::wstring_view(args[i]) == L"--quiet") quiet = true;
        RequireElevatedAdmin();
        std::wstring publisher, approval;
        for (int i = 2; i < count; ++i) {
            const std::wstring_view flag(args[i]);
            if (flag == L"--quiet") continue;
            if (approveOnly && approval.empty()) {
                approval = flag;
            } else if (!approveOnly && flag == L"--publisher-sha256" && publisher.empty() && i + 1 < count) {
                publisher = args[++i];
            } else {
                Check(ERROR_INVALID_PARAMETER, L"Invalid FileSync update setup argument. See the release guide.");
            }
        }
        const auto validHash = [](std::wstring_view hash) {
            return hash.size() == 64 && hash.find_first_not_of(L"0123456789ABCDEFabcdef") == std::wstring_view::npos;
        };
        if ((approveOnly && !validHash(approval)) || (!publisher.empty() && !validHash(publisher)))
            Check(ERROR_INVALID_PARAMETER, L"Supply a 64-digit SHA-256 value.");
        const UpdateFolders folders;
        ValidateControlFolder(folders.client);
        if (!Plain(folders.client / WorkerImageName, false))
            Check(ERROR_FILE_NOT_FOUND, L"Enroll a FileSync source in Windows Service before configuring updates.");
        const UpdateLock lock(30000);
        std::wstring detail;
        if (!approveOnly) {
            const auto prepared = managed_update::PrepareNativeAgentStateDirectory(folders.privateRoot, detail);
            Check(prepared, detail.empty() ? L"Cannot prepare the protected update folder." : detail);
        }
        ValidateUpdateState(folders);
        const auto approvedPath = folders.privateRoot / L"approved-sha256.txt";
        if (approveOnly) {
            const auto image = CurrentImage();
            if (PathEquals(image.wstring(), (folders.client / WorkerImageName).wstring())) {
                if (!exe_copy::OpenRead(image.wstring()))
                    Check(ERROR_ACCESS_DENIED, L"The installed FileClient.exe must be a regular file with one link.");
            } else {
                ValidateControlImage(image);
            }
            AddUpdateTrust(approvedPath, approval);
        } else {
            if (Attributes(folders.privateRoot / L"transaction.json") != INVALID_FILE_ATTRIBUTES ||
                Attributes(folders.privateRoot / L"transaction-v3.bin") != INVALID_FILE_ATTRIBUTES ||
                Attributes(folders.privateRoot / L"transaction-v4.bin") != INVALID_FILE_ATTRIBUTES ||
                Attributes(folders.privateRoot / L"local-transaction-v4.bin") != INVALID_FILE_ATTRIBUTES)
                Check(ERROR_BUSY, L"An earlier update is pending recovery. Allow it to finish before upgrading the controller.");
            InstallUpdateImage(folders.controller);
            InstallUpdateImage(folders.host);
            auto controller = exe_copy::OpenRead(folders.controller.wstring());
            exe_copy::Digest digest{};
            if (!controller || !exe_copy::Hash(controller.h, digest))
                Check(ERROR_READ_FAULT, L"Cannot approve the installed release.");
            AddUpdateTrust(approvedPath, exe_copy::Hex(digest.data(), digest.size()));
            if (!publisher.empty()) AddUpdateTrust(folders.privateRoot / L"publisher-sha256.txt", publisher);
            const auto configured = managed_update::ConfigureNativeAgent(
                folders.controller, folders.host, folders.privateRoot, detail);
            Check(configured, detail.empty() ? L"Cannot configure the native FileSync update task." : detail);
        }
        if (!quiet) MessageBoxW(nullptr, approveOnly ? L"The release hash was approved." :
            L"Native updates are configured. FileServer will see this PC when the scheduled task checks its inbox.",
            Title, MB_OK | MB_ICONINFORMATION);
        return ERROR_SUCCESS;
    } catch (const SetupError& error) {
        if (!quiet) ShowError(error);
        return error.code;
    } catch (const std::bad_alloc&) {
        return ERROR_OUTOFMEMORY;
    } catch (...) {
        if (!quiet) ShowError({L"Cannot configure the native update controller.", ERROR_GEN_FAILURE});
        return ERROR_GEN_FAILURE;
    }
}

DWORD ReadManagerRegistration(const std::wstring& id, bool& enabled) {
    enabled = false;
    const auto key = std::wstring(ServicesKey) + client_service::WorkerPrefix + id + L"\\SourceDisplay";
    DWORD value = 0, bytes = sizeof(value);
    const auto error = RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"ManagerById",
        RRF_RT_REG_DWORD, nullptr, &value, &bytes);
    if (error == ERROR_FILE_NOT_FOUND) return ERROR_SUCCESS; // Older sources have no tracking flag.
    if (error != ERROR_SUCCESS) return error;
    if (value > 1) return ERROR_INVALID_DATA;
    enabled = value == 1;
    return ERROR_SUCCESS;
}

HANDLE ManageSelected(HWND owner, const std::wstring& ids, ManagerAction action) {
    try {
        if (ids.empty() || ids.size() > client_service::MaxSources * 65 ||
            ids.find_first_not_of(L"0123456789ABCDEF,") != std::wstring::npos)
            Check(ERROR_INVALID_PARAMETER, L"Invalid source selection.");
        const auto central = ControlImage();
        if (action == ManagerAction::CheckOnly) ValidateControlImage(central);
        else InstallControl(central, true);
        if (!filesync_manager::SupportsSourceCheck(central.wstring()))
            Check(ERROR_REVISION_MISMATCH, L"Update FileClientControl.exe in Program Files to the release with Check Manager. Keep the existing Client services.");
        const auto arg = (action == ManagerAction::CheckOnly ? filesync_manager::checkArg : filesync_manager::adoptArg) + ids;
        const auto wd = central.parent_path();
        SHELLEXECUTEINFOW launch{};
        launch.cbSize = sizeof(launch);
        launch.fMask = SEE_MASK_NOASYNC | SEE_MASK_NOCLOSEPROCESS;
        launch.hwnd = owner;
        launch.lpVerb = L"runas";
        launch.lpFile = central.c_str();
        launch.lpParameters = arg.c_str();
        launch.lpDirectory = wd.c_str();
        launch.nShow = SW_SHOWNORMAL;
        Require(ShellExecuteExW(&launch), L"Cannot open the Manager dialog as administrator.");
        return launch.hProcess;
    } catch (const SetupError& error) {
        if (error.code != ERROR_CANCELLED) ShowError(error, owner);
    } catch (...) {
        ShowError({L"Cannot open the Manager dialog.", ERROR_GEN_FAILURE}, owner);
    }
    return nullptr;
}

namespace {
struct ManagerResult {
    DWORD error = ERROR_SUCCESS;
    std::wstring detail;
};

ManagerResult ProcessManagerSource(const client_service::SourceStatus& item, ManagerAction action) {
    try {
        const UpdateLock lock(30000);
        // Do not act on a different path if this registration moved while the
        // operator was reading the confirmation or waiting on an earlier row.
        std::vector<client_service::SourceStatus> current;
        Check(client_service::RegisteredPaths(current, true), L"Cannot verify the current service list.");
        if (std::none_of(current.begin(), current.end(), [&](const auto& source) {
                return source.id == item.id && PathEquals(source.watchRoot, item.watchRoot);
            })) return {ERROR_NOT_FOUND, L"Registration changed. Select the folder again."};
        ManagerResult result;
        result.error = action == ManagerAction::CheckOnly ?
            filesync_manager::CheckSource(item.id, result.detail) :
            filesync_manager::EnableForSource(item.id, result.detail);
        return result;
    } catch (const SetupError& error) { return {error.code, error.message}; }
    catch (...) { return {ERROR_GEN_FAILURE, L"Unexpected Manager error. Check this source before retrying."}; }
}

// This dialog runs in the elevated helper. Keep one source in flight at a
// time, release the maintenance lock between sources and never wait on the UI.
class ManagerDialog final : public CDialogEx {
public:
    ManagerDialog(const std::vector<client_service::SourceStatus>& sources, ManagerAction action)
        : CDialogEx(IDD_MANAGER_REPORT), sources_(sources), action_(action) {}
private:
    BOOL OnInitDialog() override {
        CDialogEx::OnInitDialog();
        surface_.Attach(*this, IDOK);
        surface_.Title(IDC_STATIC_TITLE);
        surface_.Cards({fsyn::client_ui::Frame(*this)});
        surface_.Spinner(IDC_ACTIVITY_SPINNER);
        SetWindowTextW(action_ == ManagerAction::CheckOnly ? L"Check Manager" : L"Enable Manager");
        GetDlgItem(IDC_MANAGER_DETAILS)->SendMessage(EM_SETLIMITTEXT, 0, 0);
        if (action_ == ManagerAction::CheckOnly) {
            BeginBatch();
        } else {
            const auto prompt = L"Enable tracking for " + std::to_wstring(sources_.size()) +
                L" source(s)? Running Clients may pause and restart. Stopped Clients stay stopped. "
                L"Manager starts with Windows, tracks moves on the same NTFS volume and can migrate a stopped standalone Manager.";
            SetDlgItemTextW(IDC_STATIC_STATUS, prompt.c_str());
            std::wstring list;
            for (const auto& source : sources_) list += source.watchRoot + L"\r\n";
            SetDlgItemTextW(IDC_MANAGER_DETAILS, list.c_str());
            GetDlgItem(IDCANCEL)->SetFocus();
            return FALSE;
        }
        return TRUE;
    }

    void OnOK() override {
        if (finished_) CDialogEx::OnOK();
        else if (!running_ && action_ == ManagerAction::Enable) BeginBatch();
    }
    void OnCancel() override {
        if (!running_) CDialogEx::OnCancel();
    }
    void BeginBatch() {
        if (!SetTimer(1, 150, nullptr)) {
            MessageBox(L"Cannot start the Manager progress timer. No sources were changed.", Title, MB_ICONERROR);
            EndDialog(IDCANCEL);
            return;
        }
        running_ = true;
        surface_.Busy(true);
        GetDlgItem(IDOK)->ShowWindow(SW_HIDE);
        GetDlgItem(IDCANCEL)->EnableWindow(FALSE);
        SetDlgItemTextW(IDCANCEL, L"Close");
        StartNext();
    }
    void StartNext() {
        if (index_ == sources_.size()) {
            KillTimer(1);
            running_ = false;
            finished_ = true;
            surface_.Busy(false);
            const auto message = std::to_wstring(ok_) + L" of " + std::to_wstring(index_) +
                (action_ == ManagerAction::CheckOnly ? L" passed. No settings or services changed." : L" enabled.") +
                (ok_ == index_ ? L"" : L" Review the failed rows below.");
            SetDlgItemTextW(IDC_STATIC_STATUS, message.c_str());
            SetDlgItemTextW(IDC_MANAGER_DETAILS, report_.c_str());
            GetDlgItem(IDCANCEL)->EnableWindow(TRUE);
            GetDlgItem(IDCANCEL)->SetFocus();
            return;
        }
        const auto& item = sources_[index_];
        const auto progress = std::wstring(action_ == ManagerAction::CheckOnly ?
            L"Checking (read only) " : L"Enabling tracking for source ") +
            std::to_wstring(index_ + 1) + L" of " + std::to_wstring(sources_.size()) + L"...";
        SetDlgItemTextW(IDC_STATIC_STATUS, progress.c_str());
        SetDlgItemTextW(IDC_MANAGER_DETAILS, (item.watchRoot + L"\r\n\r\n" + report_).c_str());
        try {
            pending_ = std::async(std::launch::async, ProcessManagerSource, item, action_);
        } catch (...) { Record({ERROR_NOT_ENOUGH_MEMORY, L"Cannot launch a Manager operation."}); }
    }
    void Record(const ManagerResult& result) {
        if (!result.error) ++ok_;
        report_ += result.error ? L"[FAILED] " : L"[OK] ";
        report_ += sources_[index_++].watchRoot + L"\r\n" + result.detail;
        if (result.error) report_ += L"\r\nWindows error " + std::to_wstring(result.error);
        report_ += L"\r\n\r\n";
    }
    afx_msg void OnTimer(UINT_PTR timer) {
        if (timer != 1 || !running_) return;
        if (pending_.valid()) {
            if (pending_.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;
            ManagerResult result;
            try { result = pending_.get(); }
            catch (...) { result = {ERROR_GEN_FAILURE, L"Cannot retrieve Manager result. Check this source."}; }
            Record(result);
        }
        StartNext();
    }
    DECLARE_MESSAGE_MAP()
    const std::vector<client_service::SourceStatus>& sources_;
    ManagerAction action_;
    fsyn::fluent::Surface surface_;
    std::future<ManagerResult> pending_;
    std::wstring report_;
    size_t index_ = 0, ok_ = 0;
    bool running_ = false, finished_ = false;
};
BEGIN_MESSAGE_MAP(ManagerDialog, CDialogEx)
    ON_WM_TIMER()
END_MESSAGE_MAP()
}

static void AttachExisting(std::wstring_view identifiers, ManagerAction action) {
    RequireElevatedAdmin();
    ValidateControlImage(CurrentImage());
    std::vector<client_service::SourceStatus> all, selected;
    Check(client_service::RegisteredPaths(all, true), L"Cannot read existing services.");
    // Consume one ID and a single optional separator. A pair of IDs has
    // exactly 129 characters, with no trailing comma.
    for (;;) {
        if (identifiers.size() < 64 || selected.size() >= client_service::MaxSources)
            Check(ERROR_INVALID_PARAMETER, L"Invalid source selection.");
        const auto id = identifiers.substr(0, 64);
        const auto it = std::find_if(all.begin(), all.end(), [&](const auto& r) { return r.id == id; });
        if (it == all.end()) Check(ERROR_NOT_FOUND, L"Source is missing or selected twice. Select again.");
        selected.push_back(*it);
        all.erase(it);
        identifiers.remove_prefix(64);
        if (identifiers.empty()) break;
        if (identifiers.front() != L',') Check(ERROR_INVALID_PARAMETER, L"Invalid selection.");
        identifiers.remove_prefix(1);
    }
    ManagerDialog dialog(selected, action);
    if (dialog.DoModal() == -1) Check(ERROR_GEN_FAILURE, L"Cannot create the Manager dialog.");
}

static void OfferExisting(const std::wstring& id) {
    bool enabled = false;
    if (ReadManagerRegistration(id, enabled) != ERROR_SUCCESS || enabled) return;
    if (MessageBoxW(nullptr, L"Review automatic NTFS folder tracking for this registered Client now? "
            L"You can also use Check Manager in Control for a read-only check.",
            Title, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES) {
        const exe_copy::Handle helper(ManageSelected(nullptr, id, ManagerAction::Enable));
    }
}

bool HandleSetupCommandLine(std::wstring_view arguments) {
    const bool checkOnly = arguments.rfind(filesync_manager::checkArg, 0) == 0;
    if (checkOnly || arguments.rfind(filesync_manager::adoptArg, 0) == 0) {
        const auto prefix = checkOnly ? std::size(filesync_manager::checkArg) : std::size(filesync_manager::adoptArg);
        try { AttachExisting(arguments.substr(prefix - 1), checkOnly ? ManagerAction::CheckOnly : ManagerAction::Enable); }
        catch (const SetupError& error) { ShowError(error); }
        catch (...) { ShowError({L"Cannot manage these sources.", ERROR_GEN_FAILURE}); }
        return true;
    }
    if (arguments.rfind(EnrollmentArgument, 0) != 0) return false;
    try { ProcessEnrollment(arguments.substr(std::size(EnrollmentArgument) - 1)); }
    catch (const SetupError& error) { ShowError(error); }
    catch (const std::exception&) { ShowError({L"Cannot process the enrollment request.", ERROR_GEN_FAILURE}); }
    return true;
}

bool IsInstalledControlImage() {
    try { return PathEquals(CurrentImage().wstring(), ControlImage().wstring()); }
    catch (...) { return false; }
}

bool CanOfferDesktop(const std::wstring& watch) {
    exe_copy::Digest directoryId{};
    if (!exe_copy::RootDigest(watch, directoryId)) return false;
    const auto worker = client_service::WorkerPrefix + exe_copy::Hex(directoryId.data(), directoryId.size());
    Service manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    if (!manager) return false;
    Service service(OpenServiceW(manager.get(), worker.c_str(), SERVICE_QUERY_STATUS));
    return !service && GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST;
}

FolderLaunch EnrollCurrentFolder() {
    try {
        const auto control = FolderService ? CurrentImage() : ControlImage();
        SERVICE_STATUS_PROCESS current{};
        const DWORD state = client_service::Query(current);
        if (state != ERROR_SUCCESS && state != ERROR_SERVICE_DOES_NOT_EXIST)
            Check(state, L"Cannot check the FileSyncClient service.");
        if (state == ERROR_SUCCESS && (FolderService || !UsesControlImage(control)))
            Check(ERROR_SERVICE_EXISTS, L"A legacy FileSyncClient service uses another executable. Migrate or remove it before adding sources to the central controller.");

        Settings settings;
        settings.watch = CurrentImage().parent_path().wstring();
        const auto canonical = SourceDirectory(settings.watch);
        const auto registered = RegisteredSourceAt(canonical);
        if (!FolderService && registered.empty() && state == ERROR_SERVICE_DOES_NOT_EXIST && MessageBoxW(nullptr,
            L"Register this folder with FileSync Client and enable FileSync Manager to track moves on this NTFS volume?\r\n\r\nChoose No to run in desktop mode.",
            Title, MB_YESNO | MB_ICONQUESTION) != IDYES) return FolderLaunch::Desktop;
        std::vector<client_service::SourceStatus> existing;
        if (FolderService) {
            if (FolderWorkerInstalled(control, registered.empty() ? SourceId(canonical) : registered)){
                const auto central=ControlImage();
                if(Attributes(central)==INVALID_FILE_ATTRIBUTES){
                    try{InstallControl(central,true);}
                    catch(const SetupError& error){
                        if(error.code!=ERROR_CANCELLED)ShowError(error);
                        return FolderLaunch::Controller;
                    }
                }
                if(!filesync_manager::IsControllerV2(central.wstring())){
                    MessageBoxW(nullptr,L"An older FileClientControl.exe is installed. To enable NTFS tracking, close Control and update its EXE in Program Files. Keep the existing Client services.",Title,MB_OK|MB_ICONINFORMATION);
                    return FolderLaunch::Controller;
                }
                ValidateControlImage(central);
                if(!registered.empty())OfferExisting(registered);
                OpenController(central);
                return FolderLaunch::Handled;
            }
            if (!registered.empty()) Check(ERROR_SERVICE_DOES_NOT_EXIST, L"Check the existing folder registration in FileSync Manager.");
            const auto prompt = L"Register this executable as a Windows service?\r\n\r\n" +
                control.wstring() + L"\r\n\r\nThe service synchronizes this folder as LocalService and starts "
                L"with Windows. FileSync Manager will track this directory by NTFS ID on this volume.\r\n\r\nYes: configure service    No: desktop only";
            const int choice = MessageBoxW(nullptr, prompt.c_str(), Title, MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON3);
            if (choice == IDNO) return FolderLaunch::ReviewDesktop;
            if (choice != IDYES) return FolderLaunch::Handled;
        } else if (!registered.empty()) {
            if (Attributes(control) == INVALID_FILE_ATTRIBUTES)InstallControl(control,true);
            ValidateControlImage(control);
            OfferExisting(registered);
            OpenController(control);
            return FolderLaunch::Handled;
        } else if (client_service::ListSources(existing) == ERROR_SUCCESS) {
            for (const auto& item : existing) {
                if (PathEquals(exe_copy::NormalizeRoot(item.watchRoot), exe_copy::NormalizeRoot(settings.watch)) ||
                    PathEquals(exe_copy::NormalizeRoot(item.watchRoot), canonical)) {
                    if ((state == ERROR_SERVICE_DOES_NOT_EXIST || current.dwCurrentState == SERVICE_STOPPED) &&
                        Attributes(control.parent_path() / WorkerImageName) != INVALID_FILE_ATTRIBUTES) {
                        InstallControl(control, true);
                        OpenController(control);
                        return FolderLaunch::Handled;
                    }
                }
            }
        }
        // Check the installation path before collecting credentials or
        // asking Explorer to create anything. Recheck after the copy as usual.
        try {
            if (FolderService) ValidateEnrollmentImage(control);
            else ValidateControlFolder(control.parent_path(), true);
        } catch (const SetupError& error) {
            if (error.code != ERROR_ACCESS_DENIED || state != ERROR_SERVICE_DOES_NOT_EXIST ||
                !CanOfferDesktop(canonical)) throw;
            const auto message = error.message +
                L"\r\n\r\nOpen this folder in desktop mode instead?\r\n" +
                canonical + L"\r\nReview the settings and click Start. Sync runs while the app is open.";
            if (MessageBoxW(nullptr, message.c_str(), Title, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES)
                return FolderLaunch::ReviewDesktop;
            return FolderLaunch::Handled;
        }
        auto* app = AfxGetApp();
        const auto profile = client_launch::Current();
        auto ip = app->GetProfileString(profile.section, L"ServerIp", profile.ip);
        ip.Trim();
        settings.ip = ip.GetString();
        auto port = app->GetProfileString(profile.section, L"Port", L"9797");
        port.Trim();
        const std::wstring rawPort = port.GetString();
        if (!rawPort.empty()) {
            settings.port = rawPort.find_first_not_of(L"0123456789") == std::wstring::npos
                ? wcstoul(rawPort.c_str(), nullptr, 10) : 0;
        }
        auto savedToken = app->GetProfileString(profile.section, L"Token", profile.token);
        settings.token = savedToken.GetString();
        const int savedLength = savedToken.GetLength();
        SecureZeroMemory(savedToken.GetBuffer(), savedLength * sizeof(wchar_t));
        savedToken.ReleaseBuffer(0);
        const auto legacy = KnownFolder(FOLDERID_LocalAppData) / L"FileSync" / L"event_queues";
        const auto hasQueue = [&](const std::wstring& watch) {
            const auto name = QueueName(watch, settings.ip, settings.port);
            return Attributes(legacy / name) != INVALID_FILE_ATTRIBUTES ||
                Attributes(legacy / (name + L".seg32")) != INVALID_FILE_ATTRIBUTES;
        };
        settings.importQueue = hasQueue(settings.watch);
        const std::wstring savedWatch = app->GetProfileString(profile.section, L"WatchRoot", L"").GetString();
        if (!settings.importQueue && PathEquals(exe_copy::NormalizeRoot(savedWatch), canonical) && hasQueue(savedWatch)) {
            settings.watch = savedWatch; // Preserve the exact watch spelling in the old WAL key.
            settings.importQueue = true;
        }
        const int tokenBytes = WideCharToMultiByte(CP_ACP, 0, settings.token.data(),
            static_cast<int>(settings.token.size()), nullptr, 0, nullptr, nullptr);
        const bool needsSettings = !profile.zline || !ui_path::IsIpv4(settings.ip) || rawPort.empty() || !settings.port ||
            settings.port > 65535 || tokenBytes <= 0 || tokenBytes > 4096;
        if (needsSettings) {
            SetupDialog dialog(settings);
            if (dialog.DoModal() != IDOK) return FolderLaunch::Handled;
        }
        // Reuse only a protected controller of the same trusted release during
        // migration from a stopped shared service.
        if (state == ERROR_SUCCESS && current.dwCurrentState != SERVICE_STOPPED)
            Check(ERROR_BUSY, L"Stop the old shared service safely before migrating sources.");
        const auto central=ControlImage();
        InstallControl(central, true);
        if (!filesync_manager::IsControllerV2(central.wstring()) || !filesync_manager::SupportsSourceCheck(central.wstring()))
            Check(ERROR_REVISION_MISMATCH,L"Update FileClientControl.exe in Program Files to the release with Check Manager before adding a new source. Keep the existing Client services.");
        LaunchEnrollment(control, settings);
        if (needsSettings) {
            app->WriteProfileString(profile.section, L"ServerIp", settings.ip.c_str());
            app->WriteProfileString(profile.section, L"Port", std::to_wstring(settings.port).c_str());
            app->WriteProfileString(profile.section, L"Token", settings.token.c_str());
        }
        OpenController(central);
    } catch (const SetupError& error) {
        if (error.code != ERROR_CANCELLED) ShowError(error);
    } catch (const std::exception&) {
        ShowError({L"Cannot configure the source. Existing source data have been retained.", ERROR_GEN_FAILURE});
    }
    return FolderLaunch::Handled;
}
}
