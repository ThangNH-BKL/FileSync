#pragma once

#include "ExeCopyPolicy.h"
#include <windows.h>
#include <string>
#include <string_view>

namespace fsyn::managed_update {

bool HexDigestFromText(std::string_view text, exe_copy::Digest& digest) noexcept;

// The caller must verify and hold its protected installation paths. The two
// approval files belong to the local administrator; neither is part of a job.
DWORD CheckPackageTrust(const std::wstring& stagedPath, const exe_copy::Digest& expected,
                        const std::wstring& approvedHashesPath,
                        const std::wstring& signerPinsPath) noexcept;

} // namespace fsyn::managed_update
