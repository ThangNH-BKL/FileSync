#pragma once
// Pure C++17 version naming, independently testable on Windows or Linux.
#include <string>
#include <cstdint>
namespace fsyn {
inline std::wstring ClientDeletedFilePath(const std::wstring& fullPath, uint32_t n) {
    const auto slash = fullPath.find_last_of(L"\\/");
    auto dot = fullPath.find_last_of(L'.');
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot <= slash + 1) || dot == 0)
        dot = fullPath.size();
    return fullPath.substr(0, dot) + L" (Client_DL(" + std::to_wstring(n) + L"))" + fullPath.substr(dot);
}

inline bool IsClientDeletedFileName(const std::wstring& name) {
    const std::wstring prefix = L" (Client_DL(";
    const auto begin = name.rfind(prefix);
    if (begin == std::wstring::npos) return false;
    const auto digits = begin + prefix.size();
    const auto end = name.find(L"))", digits);
    if (end == std::wstring::npos || end == digits ||
        (end + 2 != name.size() && name[end + 2] != L'.')) return false;
    for (auto i = digits; i < end; ++i)
        if (name[i] < L'0' || name[i] > L'9') return false;
    return true;
}

inline std::wstring NumberedFilePath(const std::wstring& fullPath, uint32_t index) {
    if (!index) return fullPath;
    const auto slash = fullPath.find_last_of(L"\\/");
    const auto dot = fullPath.find_last_of(L'.');
    const bool extension = dot != std::wstring::npos &&
        (slash == std::wstring::npos || dot > slash + 1);
    const auto pos = extension ? dot : fullPath.size();
    return fullPath.substr(0, pos) + L" (" + std::to_wstring(index) + L")" + fullPath.substr(pos);
}
}
