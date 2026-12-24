#pragma once
// V8.6.25: Server-only A/B options and bounded, one-shot session summary.
// This is diagnostics only: no cache evidence, ACKs or persistence decisions.
#include "ClientConnectionInfo.h"
#include <chrono>
#include <string>

namespace fsyn::verification_benchmark {
struct Options {
    bool fast = true;
    bool stats = false;
    bool experimentalCache = false;
};
inline Options Resolve(bool fromDialog, bool fast, bool stats,
                       bool envDisable, bool envStats, bool envCache) {
    // GUI A/B always compares strict SHA vs the baseline. No implicit cache.
    if(fromDialog) return {fast,stats,false};
    return {!envDisable,envStats,!envDisable&&envCache};
}
inline const char* Mode(bool fast) { return fast ? "FAST" : "BASELINE"; }
struct BatchCounts {
    uint64_t unchanged=0, cacheHits=0, fallback=0, batches=0, wallUs=0;
};
class SessionReport {
public:
    using Clock=std::chrono::steady_clock;
    void Begin(bool enabled, bool fast, bool cache, Clock::time_point now) {
        enabled_=enabled; fast_=fast; cache_=cache; start_=now; emitted_=false;
    }
    std::string Maybe(HostSyncState state, bool closing, bool inventoryComplete,
                      const TransferProgress& p, const BatchCounts& b,
                      Clock::time_point now) {
        if(!enabled_||emitted_||(!closing&&state==HostSyncState::Syncing)) return {};
        // A disconnect before completion is not a successful benchmark.
        const char* result=state==HostSyncState::Done?"DONE":
            (state==HostSyncState::Error?"ERROR":"INCOMPLETE");
        emitted_=true;
        const auto wall=std::chrono::duration_cast<std::chrono::milliseconds>(now-start_).count();
        return std::string("PERF_COMPARE mode=")+Mode(fast_)+
            " result="+result+" cache="+(cache_?"ON":"OFF")+
            " elapsed_ms="+std::to_string(wall)+
            " inventory="+(inventoryComplete?"complete":"partial")+
            " total="+std::to_string(p.Total())+
            " copied="+std::to_string(p.completed)+
            " unchanged="+std::to_string(p.unchanged)+
            " updated="+std::to_string(p.updated)+
            " skipped="+std::to_string(p.skipped)+
            " skipped_client_pre="+std::to_string(p.skippedClientBeforeTransfer)+
            " skipped_client_during="+std::to_string(p.skippedClientDuringTransfer)+
            " skipped_policy="+std::to_string(p.skippedByRetentionPolicy)+
            " failed="+std::to_string(p.failed)+
            " pending="+std::to_string(p.pending)+
            " active="+std::to_string(p.active)+
            " fast_unchanged="+std::to_string(b.unchanged)+
            " fallback="+std::to_string(b.fallback)+
            " batches="+std::to_string(b.batches)+
            " cache_hits="+std::to_string(b.cacheHits)+
            " batch_wall_us="+std::to_string(b.wallUs);
    }
private:
    bool enabled_=false,fast_=true,cache_=false,emitted_=false;
    Clock::time_point start_{};
};
} // namespace fsyn::verification_benchmark
