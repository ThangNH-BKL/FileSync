#include "../../Common/VerificationBenchmark.h"
#include <cassert>
#include <iostream>
using namespace fsyn;
using namespace fsyn::verification_benchmark;
int main() {
    for(bool fast:{false,true})for(bool stats:{false,true})
        for(bool disable:{false,true})for(bool envStats:{false,true})for(bool cache:{false,true}) {
            auto ui=Resolve(true,fast,stats,disable,envStats,cache);
            assert(ui.fast==fast&&ui.stats==stats&&!ui.experimentalCache);
            auto cli=Resolve(false,fast,stats,disable,envStats,cache);
            assert(cli.fast==!disable&&cli.stats==envStats&&cli.experimentalCache==(!disable&&cache));
        }
    using namespace std::chrono;
    const auto t=SessionReport::Clock::time_point{};
    TransferProgress p; p.completed=100;p.unchanged=95;p.updated=5;
    p.RecordSkip(TransferProgress::SkipReason::ClientDeletedBeforeTransfer);
    p.RecordSkip(TransferProgress::SkipReason::RetentionPolicy);
    BatchCounts b{95,0,5,2,123456};
    SessionReport r;
    assert(r.Maybe(HostSyncState::Done,true,true,p,b,t).empty()); // handshake rejected
    r.Begin(false,true,false,t);
    assert(r.Maybe(HostSyncState::Done,false,true,p,b,t).empty());
    assert(r.Maybe(HostSyncState::Syncing,true,false,p,b,t).empty());
    r.Begin(true,true,false,t);
    assert(r.Maybe(HostSyncState::Syncing,false,true,p,b,t).empty());
    auto line=r.Maybe(HostSyncState::Done,false,true,p,b,t+milliseconds(1234));
    assert(line=="PERF_COMPARE mode=FAST result=DONE cache=OFF elapsed_ms=1234 inventory=complete total=102 copied=100 unchanged=95 updated=5 skipped=2 skipped_client_pre=1 skipped_client_during=0 skipped_policy=1 failed=0 pending=0 active=0 fast_unchanged=95 fallback=5 batches=2 cache_hits=0 batch_wall_us=123456");
    assert(r.Maybe(HostSyncState::Done,true,true,p,b,t+seconds(10)).empty());
    r.Begin(true,false,false,t);p.pending=7;p.active=1;
    line=r.Maybe(HostSyncState::Syncing,true,false,p,{},t+seconds(3));
    assert(line.find("mode=BASELINE result=INCOMPLETE")!=std::string::npos);
    assert(line.find("inventory=partial total=110")!=std::string::npos);
    assert(line.find("pending=7 active=1 fast_unchanged=0 fallback=0 batches=0")!=std::string::npos);
    assert(r.Maybe(HostSyncState::Syncing,true,false,p,{},t+seconds(4)).empty());
    r.Begin(true,false,false,t);p.pending=0;p.active=0;p.failed=1;
    line=r.Maybe(HostSyncState::Error,false,true,p,{},t+seconds(5));
    assert(line.find("mode=BASELINE result=ERROR")!=std::string::npos);
    r.Begin(true,true,false,t);
    assert(r.Maybe(HostSyncState::Done,false,true,{}, {},t).find("total=0 copied=0")!=std::string::npos);
    std::cout<<"PASS all option combinations, one-shot summaries, disabled, failed, incomplete, empty inventory, reconnect\n";
}
