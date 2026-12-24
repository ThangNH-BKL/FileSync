// Real on-disk CRC WAL and LSM replay, generation-specific client WAL ACKs.
#define FSYNC_LSM_TEST_MEMTABLE_LIMIT 64
#include "../../Common/RetentionHistory.h"
#include "../../Common/DurableEventLog.h"
#include "../../Common/TransferProgress.h"
#include <cassert>
#include <chrono>
#include <iostream>
#include <thread>
using namespace fsyn;
namespace fs=std::filesystem;
int main(){
    const auto root=fs::temp_directory_path()/("fs8620_"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root);
    const auto d=(root/"192.168.0.97"/"D"/"Project"/"A.txt").wstring();
    const auto e=(root/"192.168.0.97"/"E"/"Project"/"A.txt").wstring();
    const auto next=NumberedFilePath(d,1);
    const std::string old(40,'a'), fresh(40,'b');
    bool known=true;
    assert(retention_history::Key(root.wstring(),d,old)!=retention_history::Key(root.wstring(),e,old));
    assert(retention_history::Key(root.wstring(),d,old)!=retention_history::Key(root.wstring(),d,fresh));
    assert(retention_history::Key(root.wstring(),d,std::string(40,'0')).empty());
    assert(retention_history::Key(root.wstring(),(root/".."/"A.txt").wstring(),old).empty());
    std::wstring logical;uint32_t version=0;
    assert(retention_history::NumberedSource(next,logical,version)&&logical==d&&version==1);
    assert(!retention_history::NumberedSource(NumberedFilePath(d,0),logical,version));
    assert(!retention_history::NumberedSource(L"D:\\A (01).txt",logical,version));
    assert(!retention_history::NumberedSource(L"D:\\A (1000001).txt",logical,version));
    // A baseline reservation alone must NOT establish the history predicate.
    const auto client=root/".fsync_state"/"192.168.0.97"/"D"/"Project";
    { ServerLsmBaselineIndex baseline(root);assert(baseline.Reserve(client,L"a.txt",old)); }
    {
        retention_history::History history(root);
        assert(history.Ready());
        assert(history.Known(d,old,known)&&!known);
        assert(history.Remember(d,old));
        assert(history.Remember(d,old)); // idempotent, no extra reservation
        assert(history.Known(d,old,known)&&known);
        assert(history.Known(d,fresh,known)&&!known);
        assert(history.Known(e,old,known)&&!known);
        assert(history.Known(next,old,known)&&!known);
        assert(history.Remember(next,fresh));
        for(unsigned i=0;i<150;++i)assert(history.Remember((root/"192.168.0.97"/"D"/"Project"/std::to_string(i)).wstring(),old));
    }
    {
        retention_history::History history(root);
        assert(history.Ready());
        assert(history.Known(d,old,known)&&known);
        assert(history.Known(next,fresh,known)&&known);
        assert(history.Known(e,old,known)&&!known);
        assert(history.Known(d,fresh,known)&&!known);
        assert(history.Known((root/"192.168.0.97"/"D"/"Project"/"149").wstring(),old,known)&&known);
    }
    {ServerLsmBaselineIndex baseline(root);std::string out;assert(baseline.Find(client,L"a.txt",out)&&out==old);}
    const auto wal=root/"client_queue.wal";
    FileEventMsg ev{};ev.action=FileAction::Created;ev.relPath="Data\\A.txt";ev.instanceId=old;
    {
        DurableEventLog q(wal);assert(q.Open());assert(q.Push(ev));assert(q.Push(ev));assert(q.Push(ev));
        auto items=q.UnsentBatch(10);q.MarkSent(items[0].seq,old);q.MarkSent(items[1].seq,fresh);
        bool removed=false;
        assert(q.AckSkippedGeneration(ev.relPath,old,&removed)&&removed&&q.Size()==2);
        assert(q.AckSkippedGeneration(ev.relPath,old,&removed)&&!removed&&q.Size()==2); // replay no-op, no disk compaction
        assert(q.AckSkippedGeneration(ev.relPath,fresh)&&q.Size()==1); // only matching wire generation
        auto remaining=q.UnsentBatch(10);assert(remaining.size()==1);
        q.MarkSent(remaining[0].seq); // deferred, not on wire
        assert(q.AckSkippedGeneration(ev.relPath,old)&&q.Size()==1);
        q.BindSentGeneration(ev.relPath,fresh);assert(q.AckSkippedGeneration(ev.relPath,old)&&q.Size()==1);
    }
    {DurableEventLog q(wal);assert(q.Open()&&q.Size()==1);auto a=q.UnsentBatch(10);assert(a.size()==1);q.MarkSent(a[0].seq,fresh);assert(q.AckSkippedGeneration(ev.relPath,fresh)&&q.Size()==0);}
    TransferProgress progress;progress.completed=1;progress.updated=1;progress.pending=1;
    progress.RecordSkip(TransferProgress::SkipReason::RetentionPolicy);
    progress.RecordSkip(TransferProgress::SkipReason::RetentionPolicy);
    assert(progress.Processed()==3&&progress.Total()==4&&progress.Percent()==75);
    TransferProgress totals;totals.Accumulate(progress);assert(totals==progress);
    static_assert(kVersion==14&&static_cast<int>(MsgType::FILE_SKIPPED)==26,"new policy ACK requires updated peers");
    // A torn history WAL tail must fail closed, not silently forget history.
    {std::ofstream damaged(root/".fsync_state"/"retention_history_v8620"/"baseline.wal",std::ios::binary|std::ios::app);damaged<<"torn";}
    {retention_history::History history(root);assert(!history.Ready());}
    fs::remove_all(root);
    std::cout<<"PASS V8620: real isolated history WAL/SST replay, drive/generation isolation, reservations not commits, exact skip ACK and progress\n";
}
