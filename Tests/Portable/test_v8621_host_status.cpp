#include "../../Common/ClientPresence.h"
#include "../../Common/SequentialTransferQueue.h"
#include "../../Common/TransferProgress.h"
#include <cassert>
#include <iostream>
#include <unordered_set>
using namespace fsyn;
using State=HostSyncState;
using Row=HostRowState;
static void lifecycle() {
    SequentialTransferQueue queue;
    bool treeEnd=false, spoolEnd=false, buffered=false, draining=false, failed=false;
    auto state=[&]{return ClassifyHostSync(treeEnd,spoolEnd,
        queue.PendingCount()!=0 || queue.Active()!=nullptr || buffered || draining,failed);};
    assert(state()==State::Syncing); // connected, no TREE_END yet
    treeEnd=true;assert(state()==State::Syncing); // spool still loading
    spoolEnd=true;assert(state()==State::Done); // empty verified inventory
    queue.Enqueue("A.xml",100,1);assert(state()==State::Syncing);
    SequentialTransferQueue::File item;
    assert(queue.BeginNext(item));assert(state()==State::Syncing);
    const auto later=SequentialTransferQueue::Clock::now()+std::chrono::seconds(15);
    assert(queue.Defer(item.path,later));assert(state()==State::Syncing);
    assert(!queue.BeginNext(item,later-std::chrono::seconds(1)));
    assert(queue.BeginNext(item,later));assert(state()==State::Syncing);
    assert(queue.Commit(item.path));assert(state()==State::Done);
    buffered=true;assert(state()==State::Syncing);
    buffered=false;draining=true;assert(state()==State::Syncing);
    draining=false;assert(state()==State::Done);
    failed=true;assert(state()==State::Error);
    queue.Enqueue("B.xml",1,2);assert(state()==State::Syncing);
    assert(queue.BeginNext(item));assert(queue.Commit(item.path));
    assert(state()==State::Error); // failed file cannot be hidden by later success
    // Policy-skipped files are processed, never counted as SHA-verified.
    TransferProgress p;
    p.RecordSkip(TransferProgress::SkipReason::RetentionPolicy);
    assert(p.Processed()==1 && p.completed==0 && p.skippedByRetentionPolicy==1);
    assert(ClassifyHostSync(true,true,false,false)==State::Done);
}
static void sorting() {
    ClientPresence p;
    p.RememberOffline("ip\\offline","ip","");
    std::unordered_set<std::string> pause{"ip\\paused"};
    auto sort=[&]{p.SortForDisplay([&](const std::string& k){return pause.count(k)!=0;});};
    std::vector<ClientConnectionInfo> sessions={
      {"ip\\done","ip","D:\\done",State::Done},
      {"ip\\paused","ip","D:\\paused",State::Syncing},
      {"ip\\error","ip","D:\\error",State::Error},
      {"ip\\first","ip","D:\\first",State::Syncing},
      {"ip\\second","ip","E:\\second",State::Syncing}};
    p.ReconcileDetailed(sessions);sort();
    auto key=[&](size_t i){return p.Entries()[i].hostKey;};
    assert(key(0)=="ip\\first" && key(1)=="ip\\second" && key(2)=="ip\\done");
    assert(key(3)=="ip\\error" && key(4)=="ip\\paused" && key(5)=="ip\\offline");
    const auto selected=ClientPresence::Identity(p.Entries()[2]);
    sessions[0].syncState=State::Syncing; // new watcher event
    sessions[3].syncState=State::Done; // first completed
    p.ReconcileDetailed(sessions);sort();
    assert(key(0)=="ip\\second" && key(1)=="ip\\done" && key(2)=="ip\\first");
    assert(p.RowOf(selected)==1);
    // Duplicate live sessions: cannot mask work or a failure with a DONE.
    sessions.push_back({"ip\\first","ip","D:\\first",State::Syncing});
    p.ReconcileDetailed(sessions);sort();
    assert(p.Entries()[2].syncState==State::Syncing);
    sessions.pop_back();sessions.push_back({"ip\\first","ip","D:\\first",State::Error});
    p.ReconcileDetailed(sessions);sort();
    assert(p.Entries()[2].syncState==State::Error);
    p.ReconcileDetailed({});sort();
    for(const auto& e:p.Entries()) assert(!e.online && e.syncState==State::Syncing);
    assert(p.Forget("ip\\done","ip"));assert(p.RowOf(selected)==-1);
    p.ReconcileDetailed(sessions);sort();assert(p.RowOf(selected)>=0);
    p.Clear();assert(p.RowOf(selected)==-1);
}
static void icons() {
    assert(HostRowStatus(false,false,State::Done)==Row::Offline);
    assert(HostRowStatus(true,true,State::Done)==Row::Paused);
    assert(HostRowIcon(Row::Done,true)==0 && HostRowIcon(Row::Done,false)==0);
    assert(HostRowIcon(Row::Syncing,true)==6 && HostRowIcon(Row::Syncing,false)==7);
    for(auto row:{Row::Offline,Row::Paused,Row::Error})
        assert(HostRowIcon(row,true)==HostRowIcon(row,false));
}
static void manyHosts() {
    ClientPresence p;std::vector<ClientConnectionInfo> live;
    for(int i=0;i<512;++i)live.push_back({"host"+std::to_string(i),"ip","",State::Done});
    p.ReconcileDetailed(live);p.SortForDisplay([](const std::string&){return false;});
    const auto selected=ClientPresence::Identity(p.Entries()[400]);
    for(int round=0;round<100;++round) {
        for(int i=0;i<512;++i)live[i].syncState=((i+round)%3)?State::Done:State::Syncing;
        p.ReconcileDetailed(live);p.SortForDisplay([](const std::string&){return false;});
        assert(p.Entries().size()==512 && p.RowOf(selected)>=0);
        bool done=false;
        for(const auto& e:p.Entries()) {
            if(e.syncState==State::Done)done=true;
            else assert(!done);
            assert(ClientPresence::Identity(p.Entries()[p.RowOf(ClientPresence::Identity(e))])==ClientPresence::Identity(e));
        }
    }
}
int main(){lifecycle();sorting();icons();manyHosts();std::cout<<"PASS V8.6.21 host status lifecycle, ordering, identity, 512-host simulated updates\n";}
