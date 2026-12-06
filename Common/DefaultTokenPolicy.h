#pragma once
#include <string>

namespace fsyn { namespace default_token {
inline constexpr wchar_t kDefaultToken[] = L"ThangNH";

// The old shipped default was "secret". Only that exact value and blank
// profiles migrate. Preserve case and whitespace of every custom token,
// because the wire authentication compares exact token bytes.
inline std::wstring Resolve(const std::wstring& saved) {
    if (saved == L"secret" ||
        saved.find_first_not_of(L" \t\r\n\v\f") == std::wstring::npos) {
        return kDefaultToken;
    }
    return saved;
}
}} // namespace fsyn::default_token
