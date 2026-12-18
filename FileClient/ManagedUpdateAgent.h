#pragma once
#include <windows.h>
#include <filesystem>
#include <string_view>

namespace fsyn::managed_update {
inline constexpr wchar_t AgentArgument[] = L"--managed-update-agent";
inline constexpr wchar_t SetupArgument[] = L"--setup-managed-update";
inline constexpr wchar_t ApproveArgument[] = L"--approve-managed-update";

// Called by the installed host after validating the paths and identity
// and while holding the enrollment mutex.
DWORD ProcessInbox(const std::filesystem::path& clientFolder, const std::filesystem::path& privateRoot);
DWORD WriteUpdateFile(const std::filesystem::path& path, std::string_view contents, bool administratorOwner = false);
DWORD SetUpdateFileOwner(const std::filesystem::path& path);
}
