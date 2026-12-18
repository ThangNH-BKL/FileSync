#include "pch.h"
#include "ManagedUpdateAgent.h"
#include "ManagedUpdateTransaction.h"
#include "ManagedUpdateTrust.h"
#include "ExeCopyWin.h"
#include <aclapi.h>

namespace fsyn::managed_update {
namespace {
namespace fs = std::filesystem;
using exe_copy::Digest;
using exe_copy::Handle;

DWORD IoError() {
    const DWORD error = GetLastError();
    return error ? error : ERROR_INVALID_DATA;
}

bool ValidJob(std::wstring_view value) {
    return value.size() == 32 && value.find_first_not_of(L"0123456789ABCDEFabcdef") == std::wstring_view::npos;
}

bool Exists(const fs::path& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

DWORD DeleteIfPresent(const fs::path& path) {
    if (DeleteFileW(path.c_str())) return ERROR_SUCCESS;
    const auto error = IoError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? ERROR_SUCCESS : error;
}

void RemoveCompletedRequest(const fs::path& inbox, const std::wstring& job) {
    DeleteIfPresent(inbox / (job + L".ready"));
    DeleteIfPresent(inbox / (job + L".exe"));
    DeleteIfPresent(inbox / (job + L".tmp"));
}

bool CleanCompletedUploads(const fs::path& inbox, const fs::path& status) {
    WIN32_FIND_DATAW entry{};
    const auto search = FindFirstFileW((inbox / L"*").c_str(), &entry);
    if (search == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        const std::wstring_view name(entry.cFileName);
        if (entry.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        if (name.size() < 36 || !ValidJob(name.substr(0, 32))) continue;
        const auto suffix = name.substr(32);
        if (suffix != L".ready" && suffix != L".exe" && suffix != L".tmp") continue;
        const auto job = std::wstring(name.substr(0, 32));
        if (Exists(status / (job + L".result"))) {
            found = true;
            DeleteIfPresent(inbox / entry.cFileName);
        }
    } while (FindNextFileW(search, &entry));
    FindClose(search);
    return found;
}

TransactionPaths LocalPaths(const fs::path& clientFolder, const fs::path& privateRoot) {
    return {(clientFolder / L"FileClient.exe").wstring(),
            (clientFolder / L"FileClient.update.pending").wstring(),
            (privateRoot / L"FileClient.previous-v4.exe").wstring(),
            (privateRoot / L"transaction-v4.bin").wstring(),
            (clientFolder / L"FileClientControl.exe").wstring(),
            (clientFolder / L"FileClientControl.update.pending").wstring(),
            (privateRoot / L"FileClientControl.previous-v4.exe").wstring()};
}

std::string_view Status(State state) {
    switch (state) {
        case State::Updated: return "UPDATED";
        case State::RolledBack: return "ROLLED_BACK";
        case State::RecoveryRequired: return "RECOVERY_REQUIRED";
        default: return "UPDATE_FAILED";
    }
}

DWORD Complete(const fs::path& inbox, const fs::path& status, const TransactionPaths& paths, const Outcome& outcome) {
    if (!ValidJob(outcome.job)) return ERROR_INVALID_DATA;
    auto message = std::string(Status(outcome.state)) + "\n";
    if (outcome.error) {
        message += "Windows error " + std::to_string(outcome.error);
    } else {
        message += "FileClient.exe and all enrolled FileSync services have been verified.";
    }
    message += '\n';
    const auto error = WriteUpdateFile(status / (outcome.job + L".result"), message);
    if (error) return error;
    if (outcome.state == State::RecoveryRequired) return outcome.error ? outcome.error : ERROR_RETRY;
    RemoveCompletedRequest(inbox, outcome.job);
    if (Exists(paths.journal)) return AcknowledgeTransaction(paths);
    if (const auto cleanup = DeleteIfPresent(paths.staged)) return cleanup;
    return DeleteIfPresent(paths.controllerStaged);
}

DWORD StagePackage(const fs::path& inbox, const std::wstring& job, const TransactionPaths& paths,
    const fs::path& privateRoot, Digest& expected, std::wstring& sourceId) {
    auto manifest = exe_copy::OpenRead((inbox / (job + L".ready")).wstring());
    if (!manifest) return IoError();
    char record[129]{};
    LARGE_INTEGER size{};
    DWORD read = 0;
    if (!GetFileSizeEx(manifest.h, &size) || size.QuadPart != sizeof(record) ||
        !ReadFile(manifest.h, record, sizeof(record), &read, nullptr) || read != sizeof(record))
        return ERROR_INVALID_DATA;
    Digest folder{};
    if (record[64] != '\n' || !HexDigestFromText({record, 64}, expected) ||
        !HexDigestFromText({record + 65, 64}, folder)) return ERROR_INVALID_DATA;
    sourceId = exe_copy::Hex(folder.data(), folder.size());
    auto payload = exe_copy::OpenRead((inbox / (job + L".exe")).wstring());
    if (!payload) return IoError();
    WORD magic = 0;
    if (!ReadFile(payload.h, &magic, sizeof(magic), &read, nullptr) || read != sizeof(magic) ||
        magic != IMAGE_DOS_SIGNATURE) return ERROR_BAD_EXE_FORMAT;
    if (const auto error = DeleteIfPresent(paths.staged)) return error;
    auto output = exe_copy::CreateNew(paths.staged);
    if (!output || !exe_copy::CopyHandle(payload.h, output.h)) return IoError();
    output.reset();
    return CheckPackageTrust(paths.staged, expected, (privateRoot / L"approved-sha256.txt").wstring(),
        (privateRoot / L"publisher-sha256.txt").wstring());
}

DWORD HandleReady(const fs::path& inbox, const fs::path& status, const fs::path& privateRoot,
    const TransactionPaths& paths, const std::wstring& job) {
    if (Exists(status / (job + L".result"))) {
        RemoveCompletedRequest(inbox, job);
        return ERROR_SUCCESS;
    }
    Digest expected{};
    std::wstring sourceId;
    const auto error = StagePackage(inbox, job, paths, privateRoot, expected, sourceId);
    const auto outcome = error ? Outcome{State::Rejected, job, error} :
        ApplyTransaction(paths, job, sourceId, expected, false);
    return Complete(inbox, status, paths, outcome);
}
}

DWORD SetUpdateFileOwner(const fs::path& path) {
    BYTE owner[SECURITY_MAX_SID_SIZE]{};
    DWORD length = sizeof(owner);
    if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, owner, &length)) return IoError();
    auto name = path.wstring();
    return SetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION,
        owner, nullptr, nullptr, nullptr);
}

DWORD WriteUpdateFile(const fs::path& path, std::string_view contents, bool administratorOwner) {
    exe_copy::Id id{};
    if (!exe_copy::Random(id)) return ERROR_GEN_FAILURE;
    const auto temp = path.wstring() + L"." + exe_copy::Hex(id.data(), id.size()) + L".tmp";
    auto file = exe_copy::CreateNew(temp);
    if (!file) return IoError();
    const DWORD length = static_cast<DWORD>(contents.size());
    DWORD written = 0;
    const bool saved = WriteFile(file.h, contents.data(), length, &written, nullptr) &&
        written == length && FlushFileBuffers(file.h);
    const DWORD result = saved ? ERROR_SUCCESS : IoError();
    file.reset();
    if (saved && administratorOwner) {
        if (const auto error = SetUpdateFileOwner(temp)) {
            DeleteFileW(temp.c_str());
            return error;
        }
    }
    if (saved && MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return ERROR_SUCCESS;
    const auto error = saved ? IoError() : result;
    DeleteFileW(temp.c_str());
    return error;
}

DWORD ProcessInbox(const fs::path& clientFolder, const fs::path& privateRoot) {
    const auto paths = LocalPaths(clientFolder, privateRoot);
    const auto inbox = clientFolder / L"FileSyncUpdates";
    const auto status = privateRoot / L"Status";
    if (Exists(privateRoot / L"transaction.json") || Exists(privateRoot / L"transaction-v3.bin") ||
        Exists(privateRoot / L"local-transaction-v4.bin")) return ERROR_BUSY;
    const auto recovered = RecoverTransaction(paths);
    if (recovered.state != State::NoTransaction) {
        if (const auto error = Complete(inbox, status, paths, recovered)) return error;
        RemoveDirectoryW(inbox.c_str()); // Does not remove an active upload or unrelated files.
    }
    if (const auto error = WriteUpdateFile(status / L"Agent-v4", "FileSync dual-image update host\n")) return error;
    WIN32_FIND_DATAW entry{};
    const auto search = FindFirstFileW((inbox / L"*.ready").c_str(), &entry);
    if (search == INVALID_HANDLE_VALUE) {
        const auto error = IoError();
        if (error == ERROR_FILE_NOT_FOUND) {
            if (CleanCompletedUploads(inbox, status)) RemoveDirectoryW(inbox.c_str());
            return ERROR_SUCCESS;
        }
        return error == ERROR_PATH_NOT_FOUND ? ERROR_SUCCESS : error;
    }
    struct CloseSearch {
        HANDLE h;
        void Close() { if (h != INVALID_HANDLE_VALUE) FindClose(std::exchange(h, INVALID_HANDLE_VALUE)); }
        ~CloseSearch() { Close(); }
    } release{search};
    unsigned requests = 0;
    do {
        constexpr std::wstring_view suffix = L".ready";
        const std::wstring_view name(entry.cFileName);
        if ((entry.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
            name.size() != 32 + suffix.size() || name.substr(32) != suffix || !ValidJob(name.substr(0, 32)))
            continue;
        if (const auto error = HandleReady(inbox, status, privateRoot, paths, std::wstring(name.substr(0, 32))))
            return error;
        if (++requests == 32) break;
    } while (FindNextFileW(search, &entry));
    const auto error = requests == 32 ? ERROR_NO_MORE_FILES : IoError();
    release.Close();
    if (requests) RemoveDirectoryW(inbox.c_str());
    return error == ERROR_NO_MORE_FILES ? ERROR_SUCCESS : error;
}
}
