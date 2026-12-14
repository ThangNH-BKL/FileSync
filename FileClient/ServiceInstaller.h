#pragma once
#include <string_view>

namespace fsyn::service_installer {
bool HandleSetupCommandLine(std::wstring_view commandLine);
bool IsInstalledControlImage();
bool EnrollCurrentFolder();
}
