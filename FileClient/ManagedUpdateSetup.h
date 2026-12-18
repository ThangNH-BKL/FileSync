#pragma once

#include <windows.h>
#include <filesystem>
#include <string>

namespace fsyn::managed_update {

DWORD PrepareNativeAgentStateDirectory(const std::filesystem::path& privateRoot, std::wstring& detail);

// Setup runs elevated, after the caller validates the installed controller
// and takes the enrollment mutex.
DWORD ConfigureNativeAgent(const std::filesystem::path& controller, const std::filesystem::path& host,
    const std::filesystem::path& privateRoot, std::wstring& detail);

}
