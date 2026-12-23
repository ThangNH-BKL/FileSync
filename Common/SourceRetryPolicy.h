#pragma once
// One policy per live Client worker. It controls only the next attempt; it
// never changes the operator's enabled flag, the service or the durable queue.
#include <array>
#include <chrono>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

namespace fsyn::source_retry {
struct Issue {
    std::string code;
    std::string detail;
    uint32_t winError=0;
    bool CanPause() const {
        return code=="ROOT_MISSING" || code=="ACCESS_DENIED" || code=="ROOT_INVALID" ||
               code=="ROOT_REPLACED" || code=="PATH_OVERLAP" || code=="DUPLICATE_SOURCE";
    }
    bool Same(const Issue& other) const {
        return code==other.code && winError==other.winError && detail==other.detail;
    }
};

// Do not parse arbitrary server diagnostics into paths, control actions or
// credentials. All recognized codes describe a rejection, not a remote stop.
inline Issue Handshake(std::string_view error) {
    if(error=="auth failed")return {"AUTH_FAILED","Authentication rejected"};
    if(error=="server rejected handshake: HostKey paused by Server operator")
        return {"SERVER_PAUSED","Paused by Server operator"};
    if(error=="server rejected handshake: HostKey already has an active session; retry")
        return {"HOST_BUSY","Another session is active"};
    if(error=="server rejected handshake: LAYOUT: another HostKey owns overlapping Data/Metadata root")
        return {"PATH_OVERLAP","Another source owns an overlapping data or metadata path"};
    if(error=="server rejected handshake: LAYOUT: source identity collision; fail-closed" ||
       error=="server rejected handshake: LAYOUT: duplicate binding for the same WatchRoot")
        return {"DUPLICATE_SOURCE","Source identity or watch folder is already bound"};
    return {"HANDSHAKE_ERROR","Connection setup failed"};
}

struct Decision {
    uint32_t attempts=0;
    const char* action="RETRYING";
    bool report=false;
    bool pause=false;
};

class Policy {
public:
    using Clock=std::chrono::steady_clock;
    static constexpr auto Window=std::chrono::minutes(5);
    static constexpr uint32_t RecheckMs=60000;
    void Reset(){*this=Policy{};}
    bool Paused() const {return paused_;}
    Decision Fail(const Issue& issue,Clock::time_point now=Clock::now()) {
        if(!last_.Same(issue)){
            Reset();
            last_=issue;
        }
        if(attempts_!=(std::numeric_limits<uint32_t>::max)())++attempts_;
        times_[cursor_]=now;
        cursor_=(cursor_+1)%times_.size();
        if(attempts_>=times_.size() && issue.CanPause() && now-times_[cursor_]<=Window)
            paused_=true;
        const bool rejected=issue.code=="AUTH_FAILED" || issue.code=="PATH_OVERLAP" ||
            issue.code=="DUPLICATE_SOURCE" || issue.code=="ROOT_REPLACED";
        const char* action=rejected?"BLOCKED":issue.code=="SERVER_PAUSED"?"PAUSED":
            paused_?"AUTO PAUSED":"RETRYING";
        // Publish the first failure, the warning, the threshold and bounded
        // reminders. A delayed fifth failure may pause on a later attempt.
        return {attempts_,action,attempts_==1 || attempts_==3 || attempts_%5==0 || paused_,paused_};
    }
private:
    Issue last_;
    std::array<Clock::time_point,5> times_{};
    std::size_t cursor_=0;
    uint32_t attempts_=0;
    bool paused_=false;
};
} // namespace fsyn::source_retry
