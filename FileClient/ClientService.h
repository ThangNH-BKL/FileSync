#pragma once
#include <windows.h>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace fsyn { enum class ConnStateUi; }

namespace fsyn::client_service {
inline constexpr wchar_t Name[] = L"FileSyncClient";
inline constexpr wchar_t WorkerPrefix[] = L"FileSyncClient_";
inline constexpr size_t MaxSources = 64;
inline constexpr size_t MaxSourcePath = 4095;

struct SourceStatus {
    std::wstring id;
    std::wstring watchRoot;
    ConnStateUi state{};
    DWORD error = ERROR_SUCCESS;
    bool enabled = false;
    bool running = false;
    std::wstring serverIp;
    uint16_t port = 0;
};

DWORD RunDispatcher(std::wstring_view sourceId = {});
DWORD VerifyWorkerReady(std::wstring_view sourceId);
std::wstring LocalDirectory(std::wstring directory);
bool OwnsDirectory(const std::wstring& directory);
bool CopyBlocksController(const std::wstring& directory);
DWORD Query(SERVICE_STATUS_PROCESS& status);
DWORD Start();
DWORD RequestExit(std::wstring_view password);
DWORD ListSources(std::vector<SourceStatus>& sources);
DWORD RegisteredPaths(std::vector<SourceStatus>& sources, bool tolerateOtherErrors = false);
// Refresh reads only administrator-owned published HKLM source keys.
DWORD RefreshSources();
DWORD RequestStop(std::wstring_view password, const std::vector<std::wstring>& ids);
DWORD RequestStart(std::wstring_view password, const std::vector<std::wstring>& ids);
DWORD CheckWorkersStopped();
DWORD ListStoppedClientFolders(std::vector<SourceStatus>& sources);
DWORD CheckWorkerStopped(const std::wstring& id);
DWORD VerifyUpdateFolder(const std::wstring& id,const std::wstring& folder);
}
