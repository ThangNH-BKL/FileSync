#pragma once
// V8.6.19: pure retention rules. FILETIME uses UTC 100-nanosecond ticks.
#include <array>
#include <cstdint>
#include <functional>
#include <shared_mutex>
#include <string>
#include <string_view>

namespace fsyn { namespace retention {
constexpr std::uint64_t kSevenDays = 7ULL * 24 * 60 * 60 * 10000000;
inline bool Expired(std::uint64_t created, std::uint64_t written, std::uint64_t now) noexcept {
    // Old files have no separate commit timestamp. Use the newer local time,
    // never the Client's clock. Reject unknown or future timestamps.
    if (!created || !written) return false;
    const auto newest = created > written ? created : written;
    return now >= newest && now - newest >= kSevenDays;
}
inline bool PrivateName(std::wstring_view name) {
    std::wstring lower(name);
    for (auto& c : lower) if(c>=L'A' && c<=L'Z') c += L'a'-L'A';
    // Reserved metadata and legacy/staging suffixes. Conservative: protect
    // even a user file with a reserved-looking name rather than delete it.
    return lower==L".fsync_state" || lower==L".fsync" ||
        lower.find(L".fsync.")!=std::wstring::npos ||
        lower.rfind(L".fsync_",0)==0;
}
// One lock stripe per authenticated peer IP. Cleanup takes EXCLUSIVE ownership
// for one delete; transfers hold SHARED ownership until ACK/defer/disconnect.
// Collisions only delay cleanup, never permit a concurrent base-file deletion.
class TransferGates {
public:
    static std::shared_mutex& ForIp(const std::string& ip) {
        static std::array<std::shared_mutex,1021> gates;
        return gates[std::hash<std::string>{}(ip)%gates.size()];
    }
};
}} // namespace fsyn::retention
