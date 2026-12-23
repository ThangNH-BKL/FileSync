#pragma once
#include <windows.h>
#include <string>
namespace filesync_manager {
inline constexpr wchar_t serviceArg[]=L"--filesync-manager-service";
inline constexpr wchar_t adoptArg[]=L"--filesync-manage ";
DWORD DispatchEmbedded() noexcept;
// Caller is elevated and already holds Global\FileSyncClient_Enrollment.
DWORD EnableForSource(const std::wstring& id,std::wstring& detail) noexcept;
bool IsControllerV2(const std::wstring& path) noexcept;
}
