#pragma once
#include <cstddef>
#include <cstdint>
namespace fsyn { namespace client_report {
constexpr uint64_t kMaxBytes = 6ull*1024*1024;
constexpr uint32_t kChunkBytes = 64u*1024;
constexpr unsigned kRetrySeconds = 30;
constexpr unsigned kIdleTimeoutSeconds = 120;
inline bool CanAppend(uint64_t received, size_t n) noexcept {
    return n>0 && n<=kChunkBytes && received<=kMaxBytes && n<=kMaxBytes-received;
}
inline bool Ready(bool done, bool scheduled, bool outstanding, bool alreadySaved) noexcept {
    return done && scheduled && !outstanding && !alreadySaved;
}
inline bool ClientReady(size_t pending, size_t retries, size_t durable, bool active, bool overflow) noexcept {
    return pending==0 && retries==0 && durable==0 && !active && !overflow;
}
}} // namespace fsyn::client_report
