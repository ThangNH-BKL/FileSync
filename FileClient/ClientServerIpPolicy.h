#pragma once
#include <string>

namespace fsyn { namespace client_server_ip {
inline constexpr wchar_t kDefaultIp[] = L"107.107.179.162";

// Profile defaults are ignored when a registry value already exists.
// Treat only the old loopback default and empty/whitespace values as legacy;
// keep every other explicitly configured server address.
inline std::wstring Resolve(std::wstring saved) {
    const auto first = saved.find_first_not_of(L" \t\r\n\v\f");
    if (first == std::wstring::npos) return kDefaultIp;
    const auto last = saved.find_last_not_of(L" \t\r\n\v\f");
    saved = saved.substr(first, last - first + 1);
    if (saved == L"127.0.0.1") return kDefaultIp;
    return saved;
}
}} // namespace fsyn::client_server_ip
