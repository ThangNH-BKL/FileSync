#include "../../Common/GlobalTransferControl.h"
#include "../../Common/SequentialTransferQueue.h"
#include "../../Common/FastUnchangedPolicy.h"
#include <cassert>
#include <future>
#include <iostream>
using namespace fsyn;
using namespace std::chrono_literals;
int main(){
    int ids[105]{};
    VerificationLane lane(2);
    for(int i=0;i<100;++i)assert(lane.TryEnter(ids+i)==(i<2));
    // A late waiter cannot overtake the FIFO head. Cancelling the head
    // wakes its successor, even when the cancellation precedes the wait.
    auto ready=std::async(std::launch::async,[&]{
        return lane.WaitIfQueued(ids+3,4s) && lane.TryEnter(ids+3);
    });
    lane.Cancel(ids);
    assert(!lane.TryEnter(ids+99));
    lane.Cancel(ids+2);
    assert(ready.wait_for(1s)==std::future_status::ready && ready.get());
    lane.SetLimit(1);
    lane.Cancel(ids+1);
    assert(!lane.TryEnter(ids+4));
    lane.Cancel(ids+3);
    for(int i=4;i<100;++i){
        assert(lane.TryEnter(ids+i));assert(lane.TryEnter(ids+i));
        lane.Cancel(ids+i);
    }
    GlobalTransferControl ctl(1);
    for(int i=0;i<13;++i)assert(ctl.TryEnterProbe(ids+i)==(i<12));
    assert(ctl.TryEnterVerification(ids) && ctl.TryEnterVerification(ids+1));
    assert(!ctl.TryEnterVerification(ids+2));
    assert(ctl.TryEnter(ids+100));
    ctl.CancelVerification(ids);
    assert(ctl.TryEnterVerification(ids+2) && !ctl.TryEnterProbe(ids+12));
    ctl.CancelProbe(ids+1);
    assert(ctl.TryEnterProbe(ids+12));
    fast_unchanged::BatchBudget b;
    assert(!b.Full(499,0,1,false) && b.Full(64,0,1,true));
    for(int i=0;i<10;++i)b.Observe(4000000,100);
    assert(b.Full(16,0,1,false) && !b.Full(0,0,fast_unchanged::kMaxFileBytes,false));
    for(int i=0;i<20;++i)b.Observe(10,20);
    assert(!b.Full(499,0,1,false));
    SequentialTransferQueue q;
    auto t=SequentialTransferQueue::Clock::now();
    q.Enqueue("old",1,1,{},t);
    q.Enqueue("changed",1024,1,{},t,true);
    assert(q.HasReadyChange(t));
    SequentialTransferQueue::File f;
    assert(q.BeginNext(f,t) && f.path=="changed" && q.Defer(f.path,t+5s));
    assert(!q.HasReadyChange(t) && q.HasReadyChange(t+5s));
    assert(q.BeginNext(f,t) && f.path=="old" && q.Commit(f.path));
    assert(q.BeginNext(f,t+5s) && f.path=="changed" && q.Commit(f.path));
    assert(!q.HasReadyChange(t+5s) && q.PendingCount()==0);
    std::cout<<"PASS FIFO 100 tickets, cancellation, separate limits, adaptive batches, watcher and retry ordering\n";
}
