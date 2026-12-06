#include "../../Common/SequentialTransferQueue.h"
#include "../../Common/SessionActivity.h"
#include "../../Common/DurableEventLog.h"
#include "../../Common/ClientPresence.h"
#include "../../Common/ExtensionFilter.h"
#include <cassert>
#include <iostream>
#include <filesystem>
#include <fstream>
#include <stdexcept>
using namespace fsyn;
using namespace std::chrono;
static void fair(){
    SequentialTransferQueue q;using C=SequentialTransferQueue::Clock;
    auto t=C::now();SequentialTransferQueue::File f;
    q.Enqueue("big.raw",25051264,1,{},t);
    for(int i=0;i<1000;++i){auto now=t+milliseconds(200*i);q.Enqueue("small"+std::to_string(i),10,i,{},now);assert(q.BeginNext(f,now)&&f.path!="big.raw");assert(q.Commit(f.path));}
    // Repeated writes to a pending file must not reset its age.
    q.Enqueue("big.raw",25051265,2,{},t+seconds(299));q.Enqueue("tiny",1,1,{},t+seconds(300));
    assert(q.BeginNext(f,t+seconds(300))&&f.path=="big.raw"&&f.firstQueued==t);
    assert(q.Defer(f.path,t+seconds(315)));q.Enqueue("big.raw",25051266,3,{},t+seconds(301));
    auto stats=q.GetStats(t+seconds(302));assert(stats.deferred==1&&stats.pending==2&&stats.oldestSeconds==302);
    assert(q.BeginNext(f,t+seconds(302))&&f.path=="tiny");assert(q.Commit(f.path));
    assert(!q.HasEligible(t+seconds(314)));assert(q.HasEligible(t+seconds(315)));
    assert(q.BeginNext(f,t+seconds(315))&&f.path=="big.raw"&&f.size==25051266);assert(q.Commit(f.path));
    for(int i=0;i<10000;++i)q.Enqueue("file"+std::to_string(i),uint64_t(i),i,{},t);
    for(int i=0;i<10000;++i){assert(q.BeginNext(f,t));assert(f.size==uint64_t(i));assert(!q.BeginNext(f,t));assert(q.Commit(f.path));}
    assert(q.PendingCount()==0);
}
static void heartbeat(){
    SessionActivity a(1000),b(1000);a.Received(2000);a.Sent(2000);
    // 5-minute transfer with inner V5_NEED responses. Outer clock no longer stale.
    for(uint64_t t=3000;t<=310000;t+=1000){a.Received(t);a.Sent(t);assert(!a.ReceiveIdleExpired(t,60000));}
    assert(b.ReceiveIdleExpired(310000,60000));a.ReadyToRead(311000);
    assert(!a.ReceiveIdleExpired(311001,60000));assert(!a.ReceiveIdleExpired(370999,60000));assert(a.ReceiveIdleExpired(371000,60000));
    a.Sent(371000);assert(a.ReceiveIdleExpired(371000,60000)); // TX alone does not prove RX
    a.ReadyToRead(500000);assert(!a.ReceiveIdleExpired(500001,60000)); // completed local processing
    std::atomic<bool> done{false},cancelled{false};std::thread th([&]{while(!done.load())std::this_thread::yield();});
    try {HeartbeatJoin join(th,done,[&]{cancelled=true;});throw std::runtime_error("test");}catch(const std::runtime_error&){}
    assert(done&&cancelled&&!th.joinable());
}
static void wal(){
    namespace fs=std::filesystem;
    auto dir=fs::temp_directory_path()/("fsync8631_"+std::to_string(steady_clock::now().time_since_epoch().count()));assert(fs::create_directory(dir));auto path=dir/"events.wal";
    FileEventMsg e{};e.action=FileAction::Modified;e.relPath="Images\\A.raw";e.mtimeNs=100;const std::string id(40,'a');
    {
        DurableEventLog q(path);assert(q.Open());assert(q.Push(e));auto a=q.UnsentBatch(5);assert(a.size()==1);q.MarkSent(a[0].seq,id);
        const auto cutoff=q.CaptureSentThrough(e.relPath);assert(cutoff==a[0].seq);
        // later change has same file identity, but new seq. Old SHA commit must not ACK it.
        e.mtimeNs=200;assert(q.Push(e));a=q.UnsentBatch(5);q.MarkSent(a[0].seq,id);assert(q.AckCommittedThrough(e.relPath,cutoff)&&q.Size()==1);
        e.mtimeNs=300;assert(q.Push(e));a=q.UnsentBatch(5);q.MarkSent(a[0].seq);assert(q.Size()==2);q.BindDeferredGeneration(e.relPath,id);
        assert(q.CompactIfNeeded(0)&&q.Size()==2); // nonempty checkpoint
        e.relPath="locked.xml";assert(q.EnsurePending(e)&&q.EnsurePending(e)&&q.Size()==3);
    }
    // Simulate power loss writing a final append. Preserve all complete records.
    {std::ofstream out(path,std::ios::binary|std::ios::app);out.write("E\x01\x00",3);}
    {
        DurableEventLog q(path);assert(q.Open()&&q.RecoveredTail()&&q.Size()==3);auto a=q.UnsentBatch(10);assert(a.size()==3&&a[0].event.mtimeNs==200&&a[1].event.mtimeNs==300);
        q.MarkSent(a[0].seq,id);q.MarkSent(a[1].seq,id);q.MarkSent(a[2].seq);const auto cutoff=q.CaptureSentThrough(a[0].event.relPath);assert(q.AckCommittedThrough(a[0].event.relPath,cutoff));assert(q.Size()==1);
        assert(q.AckDeferredPath("locked.xml")&&q.Size()==0);assert(q.CompactIfEmpty());assert(q.Push(e));
    }
    // Complete-record CRC corruption must not be guessed or overwritten.
    {std::fstream f(path,std::ios::binary|std::ios::in|std::ios::out);f.seekp(21);f.put('\x7f');}
    {DurableEventLog q(path);assert(!q.Open());}
    fs::remove_all(dir);
}
static void codec(){
    ExtensionFilter filter;filter.Parse("*.XML, .raw,*.INI");filter.SetSkipLog(true);
    HelloAckMsg a{};a.ok=1;a.serverTimeMs=42;a.skipLogFiles=1;a.extensionSpec=filter.Spec();
    assert(a.extensionSpec==".ini,.raw,.xml");std::vector<uint8_t> b;assert(Marshal(a,b));HelloAckMsg c{};assert(Unmarshal(b.data(),static_cast<uint32_t>(b.size()),c));
    ExtensionFilter peer;peer.Parse(c.extensionSpec);peer.SetSkipLog(c.skipLogFiles!=0);assert(peer.Accept("Images/a.RAW")&&!peer.Accept("Images/atm.log")&&!peer.Accept("a.json")&&!peer.Accept("Log/a.xml"));
    assert(!Unmarshal(b.data(),static_cast<uint32_t>(b.size()-1),c));b[9]=2;assert(!Unmarshal(b.data(),static_cast<uint32_t>(b.size()),c));
    a.extensionSpec=std::string(4097,'x');assert(!Marshal(a,b));static_assert(kVersion==13);
    ClientPresence presence;ClientConnectionInfo item;item.hostKey="ip\\src_a";item.ip="ip";item.queue={10,2,1801,12,true};presence.ReconcileDetailed({item});assert(presence.Entries()[0].queue.Label()=="10 / 2 / 1801s / 12");presence.ReconcileDetailed({});assert(presence.Entries()[0].queue.Label()=="--");
}
int main(){fair();heartbeat();wal();codec();std::cout<<"PASS V8631 fairness 10k + 1k arrivals, shared RX/TX, exception join, WAL generation/replay/compaction/torn tail/CRC, filter codec, queue UI model\n";}
