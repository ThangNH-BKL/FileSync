#pragma once
#include <windows.h>
#include <string>
#include <string_view>

namespace fsyn::service_installer {
inline constexpr std::wstring_view ManagedControlArgument = L"--managed-update-control";
inline constexpr std::wstring_view CopyInstalledArgument = L"--copy-installed-client";
void ChooseInstalledClientCopy(HWND owner, const std::wstring& path);
void CopyStoppedClientFolders(HWND owner, const std::wstring& path);
DWORD RunInstalledClientCopy();
DWORD RunManagedUpdateControl(std::wstring_view arguments);
bool IsStagedUpdateImage();
DWORD RunStagedUpdate();
DWORD RunNativeUpdateAgent();
DWORD RunNativeUpdateSetup(bool approveOnly);
bool HandleSetupCommandLine(std::wstring_view commandLine);
bool IsInstalledControlImage();
bool EnrollCurrentFolder();
}
