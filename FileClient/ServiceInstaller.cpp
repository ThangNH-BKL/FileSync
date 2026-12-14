#include "pch.h"
#include "ServiceInstaller.h"
#include "ClientService.h"
#include "ExeCopyWin.h"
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

// Use a service image whose files and parent entries ordinary users cannot
// replace. Restrict the application DLL search directory as well.
void CheckProtectedPath(const fs::path& path, DWORD changeRights, PSID permittedService = nullptr) {
    PACL acl = nullptr;
    PSID ownerSid = nullptr;
    PSECURITY_DESCRIPTOR security = nullptr;
    const DWORD result = GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT,
        OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &ownerSid, nullptr, &acl, nullptr, &security);
    const LocalMemory release(security);
    Check(result, L"Cannot check access rights on the service installation path.");
    if (!ownerSid || !acl) Check(ERROR_ACCESS_DENIED, L"The service installation folder must have a Windows access-control list.");
    PSID installerSid = nullptr;
    Require(ConvertStringSidToSidW(L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464",
        &installerSid), L"Cannot resolve the Windows TrustedInstaller identity.");
    const LocalMemory releaseInstaller(installerSid);
    const auto trusted = [&](PSID sid) { return TrustedSid(sid) || EqualSid(sid, installerSid); };
    if (!trusted(ownerSid)) Check(ERROR_ACCESS_DENIED,
        L"The installation path must be owned by Administrators or SYSTEM. Place FileClient.exe in a protected folder.\r\n\r\nPath: " + path.wstring());

    GENERIC_MAPPING mapping{FILE_GENERIC_READ, FILE_GENERIC_WRITE, FILE_GENERIC_EXECUTE, FILE_ALL_ACCESS};
    for (DWORD i = 0; i < acl->AceCount; ++i) {
        void* item = nullptr;
        Require(GetAce(acl, i, &item), L"Cannot check a file permission entry.");
        const auto& header = *static_cast<const ACE_HEADER*>(item);
        if (header.AceFlags & INHERIT_ONLY_ACE) continue;
        if (header.AceType != ACCESS_ALLOWED_ACE_TYPE) {
            if (header.AceType == ACCESS_ALLOWED_CALLBACK_ACE_TYPE ||
                header.AceType == ACCESS_ALLOWED_CALLBACK_OBJECT_ACE_TYPE ||
                header.AceType == ACCESS_ALLOWED_OBJECT_ACE_TYPE)
                Check(ERROR_ACCESS_DENIED, L"The service installation path has an unsupported access-control entry.");
            continue;
        }
        const auto& entry = *static_cast<ACCESS_ALLOWED_ACE*>(item);
        DWORD access = entry.Mask;
        MapGenericMask(&access, &mapping);
        const auto sid = const_cast<DWORD*>(&entry.SidStart);
        if ((access & changeRights) && !trusted(sid) && !(permittedService && EqualSid(sid, permittedService)))
            Check(ERROR_ACCESS_DENIED,
                L"Ordinary accounts can modify this installation path. Place FileClient.exe in a protected folder.\r\n\r\nPath: " + path.wstring());
    }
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

void ValidateControlFolder(const fs::path& folder) {
    if (!exe_copy::SafeRoot(folder.wstring()))
        Check(ERROR_BAD_PATHNAME, L"Invalid FileSync installation path.\r\n\r\nPath: " + folder.wstring());
    auto current = folder.root_path();
    if (GetDriveTypeW(current.c_str()) != DRIVE_FIXED)
        Check(ERROR_BAD_PATHNAME, L"FileSync requires a fixed local drive.\r\n\r\nDrive: " + current.wstring());
    for (const auto& component : folder.relative_path()) {
        current /= component;
        const DWORD flags = GetFileAttributesW(current.c_str());
        if (flags == INVALID_FILE_ATTRIBUTES)
            Check(GetLastError(), L"Cannot access the FileSync installation directory.\r\n\r\nPath: " + current.wstring());
        if (!(flags & FILE_ATTRIBUTE_DIRECTORY))
            Check(ERROR_DIRECTORY, L"The installation path contains a file in place of a directory.\r\n\r\nPath: " + current.wstring());
        if (flags & FILE_ATTRIBUTE_REPARSE_POINT)
            Check(ERROR_REPARSE_POINT_ENCOUNTERED, L"The installation path contains a junction or other reparse point.\r\n\r\nPath: " + current.wstring());
    }
    const DWORD replace = DELETE | WRITE_DAC | WRITE_OWNER;
    CheckProtectedPath(folder, replace | FILE_DELETE_CHILD | FILE_ADD_FILE | FILE_WRITE_ATTRIBUTES);
    for (auto parent = folder.parent_path(); !parent.empty(); parent = parent.parent_path()) {
        CheckProtectedPath(parent, replace | FILE_DELETE_CHILD);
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

void Enroll(const Settings& settings, const fs::path& legacy) {
    const fs::path image = CurrentImage();
    ValidateControlImage(image);
    const auto watch = SourceDirectory(settings.watch);
    const auto dataRoot = KnownFolder(FOLDERID_ProgramData) / client_service::Name;
    const auto folder = image.parent_path();
    if (AtOrUnder(dataRoot, watch) || AtOrUnder(watch, dataRoot) ||
        AtOrUnder(folder, watch) || AtOrUnder(watch, folder))
        Check(ERROR_INVALID_PARAMETER, L"Choose a Watch folder separate from the FileSync program and state folders.");
    exe_copy::Digest directoryId{};
    if (!exe_copy::RootDigest(watch, directoryId))
        Check(ERROR_GEN_FAILURE, L"Cannot identify the source folder.");
    const auto id = exe_copy::Hex(directoryId.data(), directoryId.size());
    const auto sourceState = dataRoot / L"Workers" / id;
    const auto queue = sourceState / L"event_queues";
    const auto logs = sourceState / L"Logs";

    exe_copy::Handle setupLock(CreateMutexW(nullptr, FALSE, L"Global\\FileSyncClient_Enrollment"));
    Require(static_cast<bool>(setupLock), L"Cannot acquire the setup mutex.");
    const DWORD wait = WaitForSingleObject(setupLock.h, 30000);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED)
        Check(ERROR_BUSY, L"Another FileSync source enrollment is in progress.");
    struct Unlock { HANDLE mutex; ~Unlock() { ReleaseMutex(mutex); } } unlock{setupLock.h};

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

    const auto workerImage = folder / WorkerImageName;
    if (Attributes(workerImage) == INVALID_FILE_ATTRIBUTES)
        Require(CopyFileW(image.c_str(), workerImage.c_str(), TRUE), L"Cannot install the worker executable.");
    if (!Plain(workerImage, false)) Check(ERROR_BAD_PATHNAME, L"The service worker executable is invalid.");
    CheckProtectedPath(workerImage, DELETE | WRITE_DAC | WRITE_OWNER | FILE_WRITE_DATA |
        FILE_APPEND_DATA | FILE_WRITE_ATTRIBUTES | FILE_WRITE_EA);

    const auto serviceName = client_service::WorkerPrefix + id;
    const auto serviceKey = ServicesKey + serviceName;
    Service service(OpenServiceW(manager.get(), serviceName.c_str(), serviceAccess));
    const bool fresh = !service;
    if (fresh) {
        Check(GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST ? ERROR_SUCCESS : GetLastError(),
            L"Cannot open the existing FileSyncClient service.");
        // The manual startup type leaves an incomplete installation dormant.
        const std::wstring arguments = L"\"" + workerImage.wstring() + L"\" --source-service " + id;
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
                if (Plain(previousDisabled, false) && Attributes(disabled) == INVALID_FILE_ATTRIBUTES)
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
        if (status.dwCurrentState == SERVICE_STOPPED) StartAndWait(service.get());
        else if (status.dwCurrentState == SERVICE_RUNNING) {
            // Its configuration is already published and remains unchanged.
        }
        else Check(ERROR_BUSY, L"Source saved. Wait for the service to finish starting or stopping.");
        EnableAutomatic(service.get());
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
    if (!PathEquals(source.filename().wstring(), L"FileClient.exe") ||
        !exe_copy::PlainRoot(source.parent_path().wstring()))
        Check(ERROR_BAD_PATHNAME, L"Run the FileClient.exe release directly from a regular local folder.");
    auto pinned = exe_copy::OpenRead(source.wstring());
    exe_copy::Digest before{}, copied{};
    if (!pinned || !exe_copy::Hash(pinned.h, before))
        Check(ERROR_ACCESS_DENIED, L"Cannot verify the FileClient.exe release.");
    const auto prompt = L"Install this FileSync release in Program Files? Approve Windows access only if this is the release you trust.\r\n\r\nFile: " +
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
    Check(Exchange(pipe.h, false, &result, sizeof(result), 120000), L"No enrollment result was returned. Check the controller for details.");
    if (result != ERROR_SUCCESS) Check(ERROR_CANCELLED, L"The source was not added.");
}

void ProcessEnrollment(std::wstring_view key) {
    if (key.size() != sizeof(exe_copy::Id) * 2 || key.find_first_not_of(L"0123456789ABCDEF") != std::wstring_view::npos)
        Check(ERROR_INVALID_PARAMETER, L"Invalid enrollment request.");
    ValidateControlImage(CurrentImage());
    const auto endpoint = EnrollmentPipePrefix + std::wstring(key);
    exe_copy::Handle pipe(CreateFileW(endpoint.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
        OPEN_EXISTING, FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
    Require(static_cast<bool>(pipe), L"Cannot connect to the opening FileClient.");
    DWORD outcome = ERROR_GEN_FAILURE;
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
        Enroll(settings, legacy);
        outcome = ERROR_SUCCESS;
    } catch (const SetupError& error) {
        outcome = error.code;
        ShowError(error);
    } catch (const std::exception&) {
        ShowError({L"Cannot complete enrollment. Existing source data have been retained.", ERROR_GEN_FAILURE});
    }
    // Keep the pipe around until the caller consumes the one-word reply.
    if (Exchange(pipe.h, true, &outcome, sizeof(outcome)) == ERROR_SUCCESS) FlushFileBuffers(pipe.h);
}

void OpenController(const fs::path& image) {
    const auto folder = image.parent_path();
    const auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", image.c_str(), nullptr,
        folder.c_str(), SW_SHOWNORMAL));
    if (result <= 32) Check(static_cast<DWORD>(result), L"Cannot open the FileSync controller.");
}
}

bool HandleSetupCommandLine(std::wstring_view arguments) {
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

bool EnrollCurrentFolder() {
    try {
        const auto control = ControlImage();
        SERVICE_STATUS_PROCESS current{};
        const DWORD state = client_service::Query(current);
        if (state != ERROR_SUCCESS && state != ERROR_SERVICE_DOES_NOT_EXIST)
            Check(state, L"Cannot check the FileSyncClient service.");
        if (state == ERROR_SUCCESS && !UsesControlImage(control))
            Check(ERROR_SERVICE_EXISTS, L"A legacy FileSyncClient service uses another executable. Migrate or remove it before adding sources to the central controller.");
        if (state == ERROR_SERVICE_DOES_NOT_EXIST && MessageBoxW(nullptr,
            L"Manage this data folder with the Windows FileSync service?\r\n\r\nChoose No to run in desktop mode.",
            Title, MB_YESNO | MB_ICONQUESTION) != IDYES) return false;

        Settings settings;
        settings.watch = CurrentImage().parent_path().wstring();
        const auto canonical = SourceDirectory(settings.watch);
        std::vector<client_service::SourceStatus> existing;
        if (client_service::ListSources(existing) == ERROR_SUCCESS) {
            for (const auto& item : existing) {
                if (PathEquals(exe_copy::NormalizeRoot(item.watchRoot), exe_copy::NormalizeRoot(settings.watch)) ||
                    PathEquals(exe_copy::NormalizeRoot(item.watchRoot), canonical)) {
                    if ((state == ERROR_SERVICE_DOES_NOT_EXIST || current.dwCurrentState == SERVICE_STOPPED) &&
                        Attributes(control.parent_path() / WorkerImageName) != INVALID_FILE_ATTRIBUTES) {
                        InstallControl(control, true);
                        OpenController(control);
                        return true;
                    }
                }
            }
        }
        auto* app = AfxGetApp();
        auto ip = app->GetProfileString(L"Client", L"ServerIp", L"");
        ip.Trim();
        settings.ip = ip.GetString();
        auto port = app->GetProfileString(L"Client", L"Port", L"");
        port.Trim();
        const std::wstring rawPort = port.GetString();
        if (!rawPort.empty()) {
            settings.port = rawPort.find_first_not_of(L"0123456789") == std::wstring::npos
                ? wcstoul(rawPort.c_str(), nullptr, 10) : 0;
        }
        auto savedToken = app->GetProfileString(L"Client", L"Token", L"");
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
        const std::wstring savedWatch = app->GetProfileString(L"Client", L"WatchRoot", L"").GetString();
        if (!settings.importQueue && PathEquals(exe_copy::NormalizeRoot(savedWatch), canonical) && hasQueue(savedWatch)) {
            settings.watch = savedWatch; // Preserve the exact watch spelling in the old WAL key.
            settings.importQueue = true;
        }
        const int tokenBytes = WideCharToMultiByte(CP_ACP, 0, settings.token.data(),
            static_cast<int>(settings.token.size()), nullptr, 0, nullptr, nullptr);
        const bool needsSettings = !ui_path::IsIpv4(settings.ip) || rawPort.empty() || !settings.port ||
            settings.port > 65535 || tokenBytes <= 0 || tokenBytes > 4096;
        if (needsSettings) {
            SetupDialog dialog(settings);
            if (dialog.DoModal() != IDOK) return true;
        }
        // Reuse only a protected controller of the same trusted release during
        // migration from a stopped shared service.
        if (state == ERROR_SUCCESS && current.dwCurrentState != SERVICE_STOPPED)
            Check(ERROR_BUSY, L"Stop the old shared service safely before migrating sources.");
        InstallControl(control, !existing.empty());
        LaunchEnrollment(control, settings);
        if (needsSettings) {
            app->WriteProfileString(L"Client", L"ServerIp", settings.ip.c_str());
            app->WriteProfileString(L"Client", L"Port", std::to_wstring(settings.port).c_str());
            app->WriteProfileString(L"Client", L"Token", settings.token.c_str());
        }
        OpenController(control);
    } catch (const SetupError& error) {
        if (error.code != ERROR_CANCELLED) ShowError(error);
    } catch (const std::exception&) {
        ShowError({L"Cannot configure the source. Existing source data have been retained.", ERROR_GEN_FAILURE});
    }
    return true;
}
}
