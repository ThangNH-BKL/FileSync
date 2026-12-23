#pragma once
#include <windows.h>
#include <string>
#include <string_view>

namespace fsyn::service_installer {
#ifdef FILESYNC_FOLDER_SERVICE
inline constexpr bool FolderService = true;
#else
inline constexpr bool FolderService = false;
#endif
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
void ManageSelected(HWND owner, const std::wstring& ids);
enum class FolderLaunch { Handled, Desktop, ReviewDesktop, Controller };
FolderLaunch EnrollCurrentFolder();
}
