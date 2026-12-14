#define FSYNC_LSM_TEST_MEMTABLE_LIMIT 128
#include "../../Common/FastUnchangedPolicy.h"
#include "../../Common/VerifiedUnchangedIndex.h"
#include "../../Common/RetentionHistory.h"
#include "../../Common/GlobalTransferControl.h"
#include "../../Common/Protocol.h"
#include "../../Common/TransferProgress.h"
#include <cassert>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <thread>
using namespace fsyn;
using namespace fsyn::fast_unchanged;
namespace fs=std::filesystem;
int main(){
    static_assert(kVersion==14&&static_cast<int>(MsgType::FILE_SKIPPED)==26&&static_cast<int>(MsgType::VERIFY_BATCH_REQUEST)==27&&static_cast<int>(MsgType::VERIFY_BATCH_ACK)==29);
    assert(Fits(0,0,4,0,10));assert(!Fits(500,0,4,0,10));
    assert(!Fits(0,0,4,kMaxFileBytes+1,10));assert(!Fits(2,kMaxBatchBytes,4,1,10));
    assert(!Fits(0,0,kMaxRequestBytes,0,10));assert(!Fits(0,0,4,0,1025));
    std::vector<HashResult> items(500);items[0].available=true;items[0].sha[0]=42;items[499].available=true;
    auto wire=Encode(items);assert(wire.size()==16500);
    std::vector<HashResult> out;assert(Decode(wire,500,out)&&out.size()==500&&SameDigest(items[0],out[0]));
    assert(!SameDigest(items[1],out[1]));assert(!SameDigest(items[0],out[499]));
    assert(!Decode(wire,499,out));assert(!Decode(wire,501,out));assert(!Decode({},0,out));
    auto bad=wire;bad[0]=2;assert(!Decode(bad,500,out));bad=wire;bad[34]=1;assert(!Decode(bad,500,out));
    wire.pop_back();assert(!Decode(wire,500,out));assert(Encode({}).empty());
    assert(ValidAck(std::vector<uint8_t>(500,1),500));assert(!ValidAck({1,2},2));assert(!ValidAck({1},2));
    // Independent fair verification slots; 2 probes do not consume a file slot.
    GlobalTransferControl ctl(1);int a=0,b=0,c=0,d=0,e=0;
    assert(ctl.TryEnterVerification(&a));assert(ctl.TryEnterVerification(&b));assert(!ctl.TryEnterVerification(&c));
    assert(!ctl.TryEnterVerification(&d));assert(ctl.TryEnter(&e));assert(ctl.Active()==1);
    ctl.CancelVerification(&a);assert(!ctl.TryEnterVerification(&d));assert(ctl.TryEnterVerification(&c));
    ctl.CancelVerification(&d);ctl.CancelVerification(&b);assert(ctl.TryEnterVerification(&a));
    ctl.CancelVerification(&a);ctl.CancelVerification(&c);ctl.Leave(&e);assert(ctl.Active()==0);
    TransferProgress p;p.pending=500;p.completed+=490;p.unchanged+=490;p.pending=10;
    assert(p.Total()==500&&p.Processed()==490);
    const auto root=fs::temp_directory_path()/ ("fs8624_"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root/".fsync_state");
    std::vector<std::pair<std::wstring,std::string>> evidence;
    const std::string id(40,'a'),other(40,'b');
    for(unsigned i=0;i<500;++i)evidence.emplace_back(L"digest_"+std::to_wstring(i),id);
    uint64_t flushes=0;
    {
        VerifiedIndex index(root);assert(index.Ready());assert(!index.Known(L"digest_0",id));
        auto before=DurableWalGroupCommit::Global().Stats();assert(index.RememberBatch(evidence));
        auto after=DurableWalGroupCommit::Global().Stats();flushes=after.flushes-before.flushes;
        assert(flushes>0&&flushes<50); // hundreds of entries per handful of WAL appends, not 500 flushes
        for(const auto& v:evidence)assert(index.Known(v.first,v.second));
        assert(!index.Known(L"digest_0",other));assert(!index.Known(L"different-token",id));
        auto repeat=DurableWalGroupCommit::Global().Stats();assert(index.RememberBatch(evidence));
        assert(DurableWalGroupCommit::Global().Stats().flushes==repeat.flushes);
        retention_history::History history(root);assert(history.Ready());bool known=true;
        const auto physical=(root/"192.168.0.97"/"D"/"Project"/"A.txt").wstring();
        assert(history.Known(physical,id,known)&&!known); // verification evidence is not retention history
    }
    {VerifiedIndex index(root);assert(index.Ready());for(const auto& v:evidence)assert(index.Known(v.first,v.second));}
    // An incompatible reservation cannot poison baseline or retention namespaces.
    {ServerLsmBaselineIndex baseline(root);assert(!baseline.ReserveVerifiedBatch(root/".fsync_state"/"IP"/"D",evidence));}
    const auto wal=root/".fsync_state"/"verified_index_v8624"/"baseline.wal";
    {std::ofstream f(wal,std::ios::binary|std::ios::app);f<<"torn";}
    {VerifiedIndex index(root);assert(!index.Ready());assert(!index.Known(L"digest_0",id));}
    fs::remove_all(root);
    std::cout<<"PASS V8624 bounded wire, malformed records, progress, independent FIFO lanes, isolated persistent index, torn WAL, batch flushes="<<flushes<<" for 500 entries\n";
}
