#include "pch.h"
#include "ManagedUpdateSetup.h"

#include <aclapi.h>
#include <atlbase.h>
#include <sddl.h>
#include <shellapi.h>
#include <taskschd.h>
#include <array>
#include <string_view>

#pragma comment(lib, "Advapi32.lib")
#pragma comment(lib, "Ole32.lib")
#pragma comment(lib, "OleAut32.lib")
#pragma comment(lib, "Shell32.lib")
#pragma comment(lib, "Taskschd.lib")

namespace fsyn::managed_update {
namespace {
namespace fs = std::filesystem;

constexpr wchar_t TaskName[] = L"FileSync Managed Client Update";
constexpr wchar_t AgentArgument[] = L"--managed-update-agent";
constexpr wchar_t FolderSddl[] = L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)";

struct SetupError {
    DWORD code;
    std::wstring detail;
};

void Check(DWORD code, std::wstring detail) {
    if (code != ERROR_SUCCESS) throw SetupError{code, std::move(detail)};
}

void Require(BOOL ok, std::wstring detail) {
    if (!ok) Check(GetLastError(), std::move(detail));
}

void CheckCom(HRESULT result, std::wstring detail) {
    if (FAILED(result)) {
        const auto code = HRESULT_FACILITY(result) == FACILITY_WIN32
            ? static_cast<DWORD>(HRESULT_CODE(result)) : static_cast<DWORD>(result);
        Check(code, std::move(detail));
    }
}

struct LocalAllocation {
    HLOCAL value = nullptr;
    ~LocalAllocation() { if (value) LocalFree(value); }
};

struct ComScope {
    HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ~ComScope() { if (SUCCEEDED(result)) CoUninitialize(); }
};

struct Descriptor {
    PSECURITY_DESCRIPTOR value = nullptr;
    Descriptor(const std::wstring& sddl) {
        Require(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
            &value, nullptr), L"Cannot create FileSync update permissions.");
    }
    ~Descriptor() { if (value) LocalFree(value); }
    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;
};

bool Same(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
        static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

std::wstring Bstr(const CComBSTR& text) {
    return text ? std::wstring(text, text.Length()) : std::wstring();
}

void RequireAdministrator() {
    std::array<BYTE, SECURITY_MAX_SID_SIZE> sid{};
    DWORD size = static_cast<DWORD>(sid.size());
    Require(CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, sid.data(), &size),
        L"Cannot identify local administrators.");
    BOOL member = FALSE;
    Require(CheckTokenMembership(nullptr, sid.data(), &member), L"Cannot check administrator rights.");
    if (!member) Check(ERROR_ELEVATION_REQUIRED, L"Open the FileSync update setup as administrator.");
}

bool TrustedAdmin(PSID sid) {
    return IsWellKnownSid(sid, WinLocalSystemSid) || IsWellKnownSid(sid, WinBuiltinAdministratorsSid);
}

void VerifyPlainDirectory(const fs::path& path) {
    if (!path.is_absolute() || GetDriveTypeW(path.root_path().c_str()) != DRIVE_FIXED)
        Check(ERROR_BAD_PATHNAME, L"FileSync updates require a fixed local directory.");
    for (auto entry = path; !entry.empty(); entry = entry.parent_path()) {
        const DWORD flags = GetFileAttributesW(entry.c_str());
        if (flags == INVALID_FILE_ATTRIBUTES) Check(GetLastError(), L"Cannot access " + entry.wstring());
        if (!(flags & FILE_ATTRIBUTE_DIRECTORY) || (flags & FILE_ATTRIBUTE_REPARSE_POINT))
            Check(ERROR_BAD_PATHNAME, L"FileSync update directories cannot be junctions or links: " + entry.wstring());
        if (entry == entry.root_path()) break;
    }
}

void CheckAcl(PACL acl, const std::wstring& name) {
    if (!acl) Check(ERROR_ACCESS_DENIED, L"Permissions are missing for " + name);
    for (DWORD i = 0; i < acl->AceCount; ++i) {
        void* value = nullptr;
        Require(GetAce(acl, i, &value), L"Cannot read permissions for " + name);
        const auto* header = static_cast<const ACE_HEADER*>(value);
        if (header->AceType == ACCESS_DENIED_ACE_TYPE) continue;
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE)
            Check(ERROR_ACCESS_DENIED, L"Unsupported access rule for " + name);
        const auto* allowed = static_cast<const ACCESS_ALLOWED_ACE*>(value);
        const auto sid = const_cast<DWORD*>(&allowed->SidStart);
        if (!TrustedAdmin(sid))
            Check(ERROR_ACCESS_DENIED, L"Unexpected account has access to " + name);
    }
}

void VerifyDirectoryAcl(const fs::path& path) {
    VerifyPlainDirectory(path);
    PACL acl = nullptr;
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const DWORD result = GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT,
        OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner, nullptr, &acl, nullptr, &descriptor);
    const LocalAllocation release{descriptor};
    Check(result, L"Cannot read permissions for " + path.wstring());
    if (!owner || !TrustedAdmin(owner)) Check(ERROR_ACCESS_DENIED, L"Unexpected owner for " + path.wstring());
    SECURITY_DESCRIPTOR_CONTROL control{};
    DWORD revision = 0;
    Require(GetSecurityDescriptorControl(descriptor, &control, &revision), L"Cannot inspect permissions for " + path.wstring());
    if (!(control & SE_DACL_PROTECTED)) Check(ERROR_ACCESS_DENIED, L"Permissions must be explicit for " + path.wstring());
    CheckAcl(acl, path.wstring());
}

void EnsureDirectory(const fs::path& path) {
    VerifyPlainDirectory(path.parent_path());
    Descriptor security(FolderSddl);
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), security.value, FALSE};
    if (!CreateDirectoryW(path.c_str(), &attributes) && GetLastError() != ERROR_ALREADY_EXISTS)
        Check(GetLastError(), L"Cannot create " + path.wstring());
    VerifyDirectoryAcl(path);
}

fs::path WindowsPowerShellPath() {
    std::wstring path(MAX_PATH, L'\0');
    const auto count = GetSystemDirectoryW(path.data(), static_cast<UINT>(path.size()));
    if (!count || count >= path.size()) Check(ERROR_BAD_PATHNAME, L"Cannot locate the Windows system directory.");
    path.resize(count);
    return fs::path(path) / L"WindowsPowerShell\\v1.0\\powershell.exe";
}

bool LegacyArguments(const std::wstring& arguments, const fs::path& script) {
    const auto command = L"powershell.exe " + arguments;
    int count = 0;
    auto argv = CommandLineToArgvW(command.c_str(), &count);
    const LocalAllocation release{argv};
    return argv && count == 6 && Same(argv[1], L"-NoProfile") && Same(argv[2], L"-NonInteractive")
        && Same(argv[3], L"-File") && Same(argv[4], script.wstring()) && Same(argv[5], L"-Run");
}

void VerifyExistingTask(IRegisteredTask* task, const fs::path& controller, const fs::path& host, const fs::path& legacyScript) {
    CComPtr<ITaskDefinition> definition;
    CComPtr<IActionCollection> actions;
    CComPtr<IAction> action;
    CComPtr<IPrincipal> principal;
    CheckCom(task->get_Definition(&definition), L"Cannot inspect the existing FileSync update task.");
    CheckCom(definition->get_Principal(&principal), L"Cannot inspect the existing task identity.");
    CComBSTR user;
    TASK_LOGON_TYPE logon{};
    CheckCom(principal->get_UserId(&user), L"Cannot inspect the existing task user.");
    CheckCom(principal->get_LogonType(&logon), L"Cannot inspect the existing task logon type.");
    if (logon != TASK_LOGON_SERVICE_ACCOUNT ||
        (!Same(Bstr(user), L"SYSTEM") && !Same(Bstr(user), L"NT AUTHORITY\\SYSTEM") && !Same(Bstr(user), L"S-1-5-18")))
        Check(ERROR_INVALID_DATA, L"The existing FileSync update task uses an unexpected identity.");
    CheckCom(definition->get_Actions(&actions), L"Cannot inspect the existing task actions.");
    LONG actionCount = 0;
    CheckCom(actions->get_Count(&actionCount), L"Cannot count actions in the existing FileSync task.");
    if (actionCount != 1) Check(ERROR_INVALID_DATA, L"The existing task does not match FileSync.");
    CheckCom(actions->get_Item(1, &action), L"Cannot read the existing FileSync task action.");
    CComQIPtr<IExecAction> executable(action);
    if (!executable) Check(ERROR_INVALID_DATA, L"The existing task does not run FileSync.");
    CComBSTR path, arguments;
    CheckCom(executable->get_Path(&path), L"Cannot inspect the existing task executable.");
    CheckCom(executable->get_Arguments(&arguments), L"Cannot inspect the existing task arguments.");
    if ((Same(Bstr(path), controller.wstring()) || Same(Bstr(path), host.wstring())) &&
        Bstr(arguments) == AgentArgument) return;
    if (Same(Bstr(path), WindowsPowerShellPath().wstring()) && LegacyArguments(Bstr(arguments), legacyScript)) return;
    Check(ERROR_INVALID_DATA, L"The existing task name is used by a different action.");
}

std::wstring NextMinuteUtc() {
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER ticks{};
    ticks.LowPart = now.dwLowDateTime;
    ticks.HighPart = now.dwHighDateTime;
    ticks.QuadPart += 60ULL * 10000000;
    FILETIME next{ticks.LowPart, ticks.HighPart};
    SYSTEMTIME time{};
    Require(FileTimeToSystemTime(&next, &time), L"Cannot schedule the first FileSync update poll.");
    wchar_t boundary[32]{};
    swprintf_s(boundary, L"%04u-%02u-%02uT%02u:%02u:%02uZ", time.wYear, time.wMonth, time.wDay,
        time.wHour, time.wMinute, time.wSecond);
    return boundary;
}

void DefineTask(ITaskDefinition* definition, const fs::path& controller) {
    CComPtr<IPrincipal> principal;
    CheckCom(definition->get_Principal(&principal), L"Cannot configure the FileSync task principal.");
    CheckCom(principal->put_UserId(CComBSTR(L"SYSTEM")), L"Cannot set the FileSync task user.");
    CheckCom(principal->put_LogonType(TASK_LOGON_SERVICE_ACCOUNT), L"Cannot set the FileSync task logon type.");
    CheckCom(principal->put_RunLevel(TASK_RUNLEVEL_HIGHEST), L"Cannot set the FileSync task run level.");

    CComPtr<ITaskSettings> settings;
    CheckCom(definition->get_Settings(&settings), L"Cannot configure the FileSync task settings.");
    CheckCom(settings->put_Enabled(VARIANT_TRUE), L"Cannot enable the native FileSync update task.");
    CheckCom(settings->put_MultipleInstances(TASK_INSTANCES_IGNORE_NEW), L"Cannot prevent concurrent update tasks.");
    CheckCom(settings->put_ExecutionTimeLimit(CComBSTR(L"PT45M")), L"Cannot set the update task time limit.");
    CheckCom(settings->put_DisallowStartIfOnBatteries(VARIANT_FALSE), L"Cannot configure updates on battery power.");
    CheckCom(settings->put_StopIfGoingOnBatteries(VARIANT_FALSE), L"Cannot configure updates on battery power.");
    CheckCom(settings->put_Hidden(VARIANT_FALSE), L"Cannot configure FileSync update task visibility.");

    CComPtr<ITriggerCollection> triggers;
    CComPtr<ITrigger> boot, timer;
    CheckCom(definition->get_Triggers(&triggers), L"Cannot configure FileSync task triggers.");
    CheckCom(triggers->Create(TASK_TRIGGER_BOOT, &boot), L"Cannot schedule FileSync at system startup.");
    CheckCom(triggers->Create(TASK_TRIGGER_TIME, &timer), L"Cannot schedule FileSync update polls.");
    CheckCom(timer->put_StartBoundary(CComBSTR(NextMinuteUtc().c_str())), L"Cannot set the first FileSync update poll.");
    CComPtr<IRepetitionPattern> repetition;
    CheckCom(timer->get_Repetition(&repetition), L"Cannot configure the FileSync poll interval.");
    CheckCom(repetition->put_Interval(CComBSTR(L"PT1M")), L"Cannot set the FileSync update poll interval.");

    CComPtr<IActionCollection> actions;
    CComPtr<IAction> action;
    CheckCom(definition->get_Actions(&actions), L"Cannot configure the FileSync update action.");
    CheckCom(actions->Create(TASK_ACTION_EXEC, &action), L"Cannot select the native FileSync update agent.");
    CComQIPtr<IExecAction> executable(action);
    if (!executable) Check(ERROR_INVALID_DATA, L"Cannot configure the native FileSync update agent.");
    CheckCom(executable->put_Path(CComBSTR(controller.c_str())), L"Cannot set the native FileSync executable.");
    CheckCom(executable->put_Arguments(CComBSTR(AgentArgument)), L"Cannot set the native FileSync update command.");
    CheckCom(executable->put_WorkingDirectory(CComBSTR(controller.parent_path().c_str())),
        L"Cannot set the FileSync task working directory.");
}

void InstallTask(ITaskFolder* folder, ITaskService* scheduler, IRegisteredTask* existing,
    const fs::path& controller) {
    CComPtr<ITaskDefinition> definition;
    CheckCom(scheduler->NewTask(0, &definition), L"Cannot create a native FileSync update task definition.");
    DefineTask(definition, controller);
    VARIANT_BOOL wasEnabled = VARIANT_FALSE;
    if (existing) {
        CheckCom(existing->get_Enabled(&wasEnabled), L"Cannot check whether the existing FileSync task is enabled.");
        CheckCom(existing->put_Enabled(VARIANT_FALSE), L"Cannot pause scheduling while migrating the FileSync task.");
    }
    try {
        if (existing) {
            CComPtr<IRunningTaskCollection> running;
            CheckCom(existing->GetInstances(0, &running), L"Cannot check for active FileSync update tasks.");
            LONG count = 0;
            CheckCom(running->get_Count(&count), L"Cannot check for active FileSync updates.");
            if (count) Check(ERROR_BUSY, L"Wait for the current FileSync update task to finish, then retry setup.");
        }
        CComVariant owner(L"SYSTEM"), empty, acl(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)");
        CComPtr<IRegisteredTask> installed;
        CheckCom(folder->RegisterTaskDefinition(CComBSTR(TaskName), definition,
            (existing ? TASK_UPDATE : TASK_CREATE) | TASK_IGNORE_REGISTRATION_TRIGGERS,
            owner, empty, TASK_LOGON_SERVICE_ACCOUNT, acl, &installed), L"Cannot register the native FileSync update task.");
    } catch (...) {
        if (existing && wasEnabled == VARIANT_TRUE) existing->put_Enabled(VARIANT_TRUE);
        throw;
    }
}
}

DWORD PrepareNativeAgentStateDirectory(const fs::path& privateRoot, std::wstring& detail) {
    try {
        RequireAdministrator();
        EnsureDirectory(privateRoot);
        EnsureDirectory(privateRoot / L"Status");
        detail.clear();
        return ERROR_SUCCESS;
    } catch (const SetupError& error) {
        detail = error.detail;
        return error.code;
    } catch (const std::bad_alloc&) {
        return ERROR_OUTOFMEMORY;
    }
}

DWORD ConfigureNativeAgent(const fs::path& controller, const fs::path& host, const fs::path& privateRoot,
    std::wstring& detail) {
    try {
        RequireAdministrator();
        VerifyDirectoryAcl(privateRoot);
        VerifyDirectoryAcl(privateRoot / L"Status");
        ComScope com;
        if (com.result != RPC_E_CHANGED_MODE)
            CheckCom(com.result, L"Cannot initialize Windows Task Scheduler.");
        CComPtr<ITaskService> scheduler;
        CheckCom(scheduler.CoCreateInstance(CLSID_TaskScheduler), L"Cannot open Windows Task Scheduler.");
        CComVariant empty;
        CheckCom(scheduler->Connect(empty, empty, empty, empty), L"Cannot connect to the local Windows Task Scheduler.");
        CComPtr<ITaskFolder> folder;
        CheckCom(scheduler->GetFolder(CComBSTR(L"\\"), &folder), L"Cannot access the root task folder.");
        CComPtr<IRegisteredTask> existing;
        const HRESULT result = folder->GetTask(CComBSTR(TaskName), &existing);
        if (result != HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) {
            CheckCom(result, L"Cannot check the existing FileSync update task.");
            VerifyExistingTask(existing, controller, host, privateRoot / L"FileSyncManagedUpdate.ps1");
        }
        InstallTask(folder, scheduler, existing, host);
        detail.clear();
        return ERROR_SUCCESS;
    } catch (const SetupError& error) {
        detail = error.detail;
        return error.code;
    } catch (const std::bad_alloc&) {
        return ERROR_OUTOFMEMORY;
    }
}
}
