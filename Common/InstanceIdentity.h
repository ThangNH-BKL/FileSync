#pragma once
// Portable single-instance identity helpers, no machine/user identifiers.
#include <cstdint>
#include <cwctype>
#include <string>

namespace fsyn { namespace instance_identity {
inline std::wstring NormalizeDirectory(std::wstring path) {
    for (auto& ch : path) {
        if (ch == L'/') ch = L'\\';
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    // A drive root ("d:\\") stays a drive root; trim other trailing slashes.
    while (path.size() > 3 && path.back() == L'\\') path.pop_back();
    return path;
}
inline std::wstring ClientKeyForDirectory(const std::wstring& directory) {
    const auto normalized = NormalizeDirectory(directory);
    // 64-bit FNV-1a over UTF-16 code units, stable across process restarts.
    std::uint64_t hash = UINT64_C(14695981039346656037);
    for (wchar_t c : normalized) {
        const auto value = static_cast<std::uint32_t>(c);
        hash ^= (value & 0xffffu); hash *= UINT64_C(1099511628211);
        if (value > 0xffffu) {hash ^= (value >> 16); hash *= UINT64_C(1099511628211);}
    }
    const wchar_t alphabet[] = L"0123456789abcdef";
    std::wstring suffix(16, L'0');
    for (int pos = 15; pos >= 0; --pos) {
        suffix[static_cast<std::size_t>(pos)] = alphabet[hash & 15u];
        hash >>= 4;
    }
    return L"FileSync_Client_Dir_" + suffix;
}
inline std::wstring ServerKey() { return L"FileSync_Server_Single_Instance_v1"; }
inline bool MigrateLegacyClientPort(const std::wstring& port) {
    return port.empty() || port == L"9000";
}
}} // namespace fsyn::instance_identity
