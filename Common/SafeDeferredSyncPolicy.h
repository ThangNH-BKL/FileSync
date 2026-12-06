#pragma once
// V8.6.9 from V8.6.6: no log rotation, no live-log publisher.
// Fail closed on recent/future timestamps, back off ONE path and continue others.
#include <algorithm>
#include <cstddef>
#include <chrono>
#include <cstdint>
#include <string>
#include <unordered_map>

namespace fsyn { namespace safe_defer {
constexpr int64_t kStableNs = 5LL * 1000 * 1000 * 1000;
constexpr uint64_t kFullLiteralCutoff = 4 * 1024; // <=4 KiB, no delta COPY
constexpr uint32_t kMaxAttempts = 1000000;
// Both timestamps use the same local system clock. Future mtimes fail closed.
inline bool HasStableAge(int64_t modifiedNs, int64_t nowNs) {
    return modifiedNs > 0 && nowNs >= modifiedNs &&
           nowNs - modifiedNs >= kStableNs;
}
inline int64_t SystemNowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}
inline uint32_t RetrySeconds(uint32_t attempt) {
    // 1 -> 15, 2 -> 30, 3 -> 60, 4 -> 120, 5 -> 240, 6+ -> 300
    if (attempt == 0) attempt = 1;
    if (attempt >= 6) return 300;
    return 15u << (attempt - 1);
}
class RetryTracker {
public:
    uint32_t Next(const std::string& path) {
        auto& attempt = attempts_[path];
        if (attempt < kMaxAttempts) ++attempt;
        return RetrySeconds(attempt);
    }
    void Succeeded(const std::string& path) { attempts_.erase(path); }
    size_t Size() const { return attempts_.size(); }
private:
    std::unordered_map<std::string, uint32_t> attempts_;
};
}} // namespace fsyn::safe_defer
