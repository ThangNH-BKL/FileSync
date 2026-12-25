#pragma once
#include "TransferProgress.h"
#include <cmath>

namespace fsyn::dashboard {
// Estimate outstanding live operations only. The historical Processed count
// includes offline folders, so using it as an ETA would be misleading.
class Estimate {
    uint64_t start_=0, base_=0, last_=0, change_=0;
    double rate_=0;
public:
    unsigned Update(uint64_t now,bool enabled,const TransferProgress& p) {
        const auto done=p.Processed();
        if (!enabled || (!p.active && !p.pending)) { *this={}; return 0; }
        if (!start_ || done<last_ || now<start_ || now-change_>=15000) {
            start_=change_=now;
            base_=last_=done;
            rate_=0;
            return 0;
        }
        if (done!=last_) { last_=done; change_=now; }
        if (now-start_>=3000 && done>base_) {
            const double sample=1000.*double(done-base_)/double(now-start_);
            rate_=rate_>0 ? rate_*.65+sample*.35 : sample;
            base_=done;
            start_=now;
        }
        if (rate_<=0) return 0;
        const double seconds=std::ceil((double(p.pending)+double(p.active))/rate_);
        return seconds<360000 ? static_cast<unsigned>(seconds) : 0;
    }
};
} // namespace fsyn::dashboard
