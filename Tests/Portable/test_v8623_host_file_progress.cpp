#include "../../Common/ClientPresence.h"
#include "../../Common/SequentialTransferQueue.h"
#include <cassert>
#include <iostream>
using namespace fsyn;
int main() {
    TransferProgress p;
    assert(HostFileProgress::From(p,false).Label()=="0+/0");
    p.completed=50;p.updated=30;p.unchanged=20;p.pending=49;p.active=1;
    assert(HostFileProgress::From(p,true).Label()=="100/50");
    assert(HostFileProgress::From(p,false).Label()=="100+/50");
    p.active=0;++p.pending; // defer: no additional completion
    assert(HostFileProgress::From(p,true).Label()=="100/50");
    --p.pending;p.RecordSkip(TransferProgress::SkipReason::RetentionPolicy);
    assert(p.skippedByRetentionPolicy==1); // retention is not a copy
    assert(HostFileProgress::From(p,true).Label()=="100/50");
    --p.pending;++p.failed;
    assert(HostFileProgress::From(p,true).Label()=="100/50");
    --p.pending;++p.completed;++p.unchanged;
    assert(HostFileProgress::From(p,true).Label()=="100/51");
    TransferProgress big;big.completed=10000000000ULL;big.pending=5000000000ULL;
    assert(HostFileProgress::From(big,true).Label()=="15000000000/10000000000");
    ClientPresence presence;
    ClientConnectionInfo a{"A","ip","D:\\a",HostSyncState::Syncing,HostFileProgress::From(p,true)};
    ClientConnectionInfo b{"B","ip","E:\\b",HostSyncState::Done,{10,10,true,false}};
    auto sort=[&]{presence.SortForDisplay([](const std::string&){return false;});};
    presence.ReconcileDetailed({b,a});sort();
    assert(presence.Entries()[0].hostKey=="A" && presence.Entries()[0].files.Label()=="100/51");
    assert(presence.Entries()[1].files.Label()=="10/10");
    presence.ReconcileDetailed({a,a,b});sort();
    assert(presence.Entries()[0].files.Label()=="--/--");
    presence.ReconcileDetailed({b});sort();
    assert(presence.Entries()[1].files.Label()=="--/--");
    a.files={0,0,true,true};presence.ReconcileDetailed({a,b});sort();
    assert(presence.Entries()[0].files.Label()=="0+/0"); // reconnect, not sum
    std::vector<ClientConnectionInfo> hosts;
    for(int i=0;i<512;++i) hosts.push_back({std::to_string(i),"ip","D:\\data",HostSyncState::Syncing,{1000,static_cast<uint64_t>(i),true,false}});
    presence.Clear();presence.ReconcileDetailed(hosts);sort();
    for(const auto& e:presence.Entries()) assert(e.files.copied==std::stoull(e.hostKey));
    std::cout<<"PASS V8623 per-HostKey progress, partial inventory, retries, retention, large counts, duplicate/reconnect/offline, 512 hosts\n";
}
