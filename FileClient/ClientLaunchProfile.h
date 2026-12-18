#pragma once
#include <windows.h>
#include <cwchar>
#include "DefaultTokenPolicy.h"

namespace fsyn::client_launch {
inline constexpr wchar_t ZlineImage[] = L"FileClient_Zline.exe";
struct Profile {
    bool zline;
    const wchar_t* section;
    const wchar_t* ip;
    const wchar_t* token;
};

inline Profile Current() {
    wchar_t path[32768]{};
    const auto length = GetModuleFileNameW(nullptr, path, _countof(path));
    if (length && length < _countof(path)) {
        const auto slash = std::wcsrchr(path, L'\\');
        if (_wcsicmp(slash ? slash + 1 : path, ZlineImage) == 0)
            return {true, L"Client_Zline", L"128.0.0.3", default_token::kDefaultToken};
    }
    return {false, L"Client", L"", L""};
}
}
