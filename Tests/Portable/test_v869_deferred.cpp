#include "../../Common/SafeDeferredSyncPolicy.h"
#include "../../Common/SequentialTransferQueue.h"
#include "../../Common/Protocol.h"
#include <cassert>
#include <chrono>
#include <iostream>
#include <string>
#include <vector>
using namespace fsyn;
int main() {
    static_assert(kVersion == 13, "branch must reject incompatible clients");
    static_assert(static_cast<int>(MsgType::FILE_RETRY_FULL) == 25, "retry type");
    using namespace fsyn::safe_defer;
    constexpr int64_t s = 1000000000LL;
    assert(!HasStableAge(0, 50*s));
    assert(!HasStableAge(-1, 50*s));
    assert(!HasStableAge(51*s, 50*s));
    assert(!HasStableAge(48*s, 50*s));
    assert(HasStableAge(45*s, 50*s));
    assert(HasStableAge(44*s, 50*s));
    assert(!HasStableAge(45*s, 45*s));
    assert(RetrySeconds(0)==15);
    const std::vector<uint32_t> expectation={15,30,60,120,240,300,300,300};
    RetryTracker policy;
    for(unsigned i=0;i<expectation.size();++i)
        assert(policy.Next("locked.rtf")==expectation[i]);
    assert(policy.Size()==1);
    assert(policy.Next("other.txt")==15);
    assert(policy.Size()==2);
    policy.Succeeded("locked.rtf");
    assert(policy.Next("locked.rtf")==15);
    assert(policy.Size()==2);
    assert(kFullLiteralCutoff==4096);
    // A locked small file must NOT block all subsequent files, and never
    // count as committed while deferred. Future retry is only eligible later.
    SequentialTransferQueue q;
    using Clock=SequentialTransferQueue::Clock;
    auto now=Clock::now();
    q.Enqueue("locked.rtf",60,1);
    q.Enqueue("another.txt",100,2);
    q.Enqueue("done.log",300,3);
    SequentialTransferQueue::File f;
    assert(q.BeginNext(f,now) && f.path=="locked.rtf");
    assert(q.Defer(f.path,now+std::chrono::seconds(15)));
    assert(q.PendingCount()==3);
    assert(q.BeginNext(f,now) && f.path=="another.txt");
    assert(q.Commit("another.txt"));
    assert(q.BeginNext(f,now) && f.path=="done.log");
    assert(q.Commit("done.log"));
    assert(!q.BeginNext(f,now+std::chrono::seconds(14)));
    assert(q.BeginNext(f,now+std::chrono::seconds(15)) && f.path=="locked.rtf");
    q.Enqueue("locked.rtf",61,4); // producer append while active
    assert(q.Defer("locked.rtf",now+std::chrono::seconds(45)));
    assert(!q.HasEligible(now+std::chrono::seconds(30)));
    assert(q.BeginNext(f,now+std::chrono::seconds(45)) && f.size==61);
    assert(q.Commit("locked.rtf"));
    assert(q.PendingCount()==0);
    // Repeated file events while deferred must not reset the cooldown.
    q.Enqueue("rapid.txt",42,10,now+std::chrono::seconds(60));
    q.Enqueue("rapid.txt",43,11,now+std::chrono::seconds(60));
    assert(!q.HasEligible(now+std::chrono::seconds(20)));
    assert(q.BeginNext(f,now+std::chrono::seconds(60)));
    assert(f.size==43);
    std::cout << "PASS V8.6.9: stable age, future timestamps, six-step backoff,\n"
                 "       deduplication, no starvation, and protocol isolation\n";
}
