#pragma once
// The Exit password is checked locally. Copy requests carry a MAC bound to
// the specific Client boot, copy job, and configured connection token.
#include "ExeCopyPolicy.h"
#include <windows.h>
#include <bcrypt.h>
#include <string_view>
#include <limits>
#pragma comment(lib, "bcrypt.lib")

namespace fsyn::exit_authorization {
inline constexpr std::array<uint8_t,16> Salt = {0x43, 0xa4, 0xeb, 0x6c, 0x56, 0x82, 0x5c, 0xa2, 0xa5, 0x34, 0xbb, 0x71, 0xf9, 0x82, 0x3a, 0x57};
inline constexpr exe_copy::Digest Verifier = {0xb0, 0x6b, 0x9e, 0xa7, 0x5e, 0xd1, 0xfe, 0x22, 0x21, 0xaf, 0x4a, 0xea, 0x23, 0xa7, 0xe4, 0x4f, 0x90, 0x14, 0x72, 0x46, 0x98, 0x4a, 0x8a, 0x89, 0x85, 0x4f, 0x5b, 0x0e, 0x54, 0x4a, 0x5d, 0xbc};
inline constexpr size_t RecordBytes = std::tuple_size<exe_copy::Wire>::value;
using AuthorizedRequest = std::array<uint8_t, RecordBytes + Verifier.size()>;

class HmacProvider {
public:
    HmacProvider() {
        if (BCryptOpenAlgorithmProvider(&handle, BCRYPT_SHA256_ALGORITHM, nullptr,
                BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0) handle = nullptr;
    }
    ~HmacProvider() { if (handle) BCryptCloseAlgorithmProvider(handle, 0); }
    HmacProvider(const HmacProvider&) = delete;
    HmacProvider& operator=(const HmacProvider&) = delete;
    BCRYPT_ALG_HANDLE handle = nullptr;
};

inline bool Equal(const exe_copy::Digest& a, const uint8_t* b) {
    unsigned difference = 0;
    for (size_t i = 0; i < a.size(); ++i) difference |= a[i] ^ b[i];
    return difference == 0;
}

inline bool CheckPassword(std::wstring_view password) {
    if (password.empty() || password.size() > 128) return false;
    HmacProvider provider;
    exe_copy::Digest derived{};
    const bool matches = provider.handle && BCryptDeriveKeyPBKDF2(provider.handle,
        reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(password.data())),
        static_cast<ULONG>(password.size()*sizeof(wchar_t)),
        const_cast<PUCHAR>(Salt.data()), static_cast<ULONG>(Salt.size()), 200000,
        derived.data(), static_cast<ULONG>(derived.size()), 0) == 0 &&
        Equal(derived, Verifier.data());
    SecureZeroMemory(derived.data(), derived.size());
    return matches;
}

inline bool RequestMac(const exe_copy::Wire& wire, const std::string& token, exe_copy::Digest& mac) {
    if (token.empty() || token.size() > 4096) return false;
    HmacProvider provider;
    if (!provider.handle) return false;

    // Windows 7 supports CNG's streaming hash API and provider-managed storage.
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptCreateHash(provider.handle, &hash, nullptr, 0, const_cast<PUCHAR>(Verifier.data()),
        static_cast<ULONG>(Verifier.size()), 0) != 0) return false;
    const bool ok = BCryptHashData(hash, const_cast<PUCHAR>(wire.data()), static_cast<ULONG>(wire.size()), 0) == 0 &&
        BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(token.data())),
            static_cast<ULONG>(token.size()), 0) == 0 &&
        BCryptFinishHash(hash, mac.data(), static_cast<ULONG>(mac.size()), 0) == 0;
    BCryptDestroyHash(hash);
    return ok;
}

inline bool Encode(const exe_copy::Record& request, const std::string& token, AuthorizedRequest& output) {
    if (!exe_copy::ValidRecord(request) || request.kind != exe_copy::Kind::Request) return false;
    const auto wire = exe_copy::Encode(request);
    exe_copy::Digest mac{};
    if (!RequestMac(wire, token, mac)) return false;
    std::copy(wire.begin(), wire.end(), output.begin());
    std::copy(mac.begin(), mac.end(), output.begin()+RecordBytes);
    return true;
}

inline bool Decode(const uint8_t* bytes, size_t size, const std::string& token, exe_copy::Record& request) {
    if (!bytes || size != AuthorizedRequest{}.size()) return false;
    exe_copy::Wire wire{};
    std::copy_n(bytes, wire.size(), wire.begin());
    exe_copy::Record decoded;
    exe_copy::Digest mac{};
    if (!exe_copy::Decode(wire, decoded) || decoded.kind != exe_copy::Kind::Request ||
        !RequestMac(wire, token, mac) || !Equal(mac, bytes+wire.size())) return false;
    request = decoded;
    return true;
}
} // namespace fsyn::exit_authorization
