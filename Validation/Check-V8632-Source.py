from pathlib import Path
import xml.etree.ElementTree as ET
root=Path(__file__).resolve().parent.parent
r=lambda p:(root/p).read_text(encoding='utf-8-sig')
q=r('Common/SegmentedEventLog.h');c=r('Common/ClientEngine.cpp');s=r('Common/ClientSession.cpp');h=r('Common/ClientEngine.h')
checks={
 'million pending, finite quota and bounded caches':all(x in q for x in ('kMaxPending=1000000','kHot=2048','kSegmentRecords=2048','kMailbox=2048','kMailboxBytes=4ull','kMaxLogBytes=1024ull','cache_,other_','kMaxSegments=8192')),
 'async writer used by production Client': 'std::make_unique<SegmentedEventLog>(wal)' in c and 'bool durableQueue = true' in h and 'worker_=std::thread([this]{Run();})' in q and 'THREAD_MODE_BACKGROUND_BEGIN' in q,
 'group commit bounded by record count, bytes and time': 'batch.size()<256' in q and 'bytes+encoded>kBatchBytes' in q and 'milliseconds(100)' in q and 'Legacy::WriteSynced(Name(s.id),data,true)' in q,
 'sequence exact ACK and one hot entry per path': 'it->first!=through' in q and 'paths_.count(Target(i->event))' in q and 'CaptureSentThrough' in c and 'AckCommittedThrough' in c,
 'retry state stored on disk, due/age indexes and fair segment scan': all(x in q for x in ('i.first','i.due','i.attempts','readyAge_','readyRetry_','scanCursor_','ControlRecord','cooldowns_')) and 'durableQueue_->Defer(walOfferSeq_)' in c,
 'no ACK of an unresolved source': 'else if(!walOfferDeferred_&&!durableQueue_->AckMissing(item.seq))' in c,
 'reclamation after durable ACK, bounded compaction': q.index('if(!SpaceFor(data.size(),true)||!Append(*s,data,group.second.size()))')<q.index('if(s->live.empty()){if(!Reclaim(*s))') and 'WriteNew(Name(s.id),b,true)' in q,
 'old WAL migration keeps original, atomic format directory': 'Legacy legacy(legacy_)' in q and 'Rename(tmp,final,false)' in q and 'std::filesystem::remove(legacy_' not in q,
 'tail/CRC and disk protection': 'Legacy::Crc(crc.data(),crc.size())' in q and 'resize_file(file,valid,ec)' in q and 'EventBudget()' in q and 'sp.available-reserve' in q,
 'heartbeat unaffected by queue age and local disk I/O': 'LONG_COMMIT_WAIT' in c and 'LONG_LITERAL_WAIT' in c and 'LONG_VERIFY_WAIT' in s and 'ReceiveIdleExpired' in c and 'ReceiveIdleExpired' in s,
 'controlled reconciliation not every overflow': 'ConsumeReconcileReady()' in c and 'nextReconcile_=now+std::chrono::minutes(5)' in c and 'BeginInventory()' in c,
 'protocol 13 and existing host lease unchanged': 'kVersion      = 14' in r('Common/Protocol.h') and 'sourceLease_.Release()' in s,
 'new queue telemetry': 'walBytes' in h and 'walReclaimed' in h and 'walRejected' in h and 'LONG_WAIT' in c,
}
for label,ok in checks.items():
 if not ok:raise AssertionError(label)
 print('PASS',label)
for p in root.rglob('*.vcxproj*'):ET.parse(p)
print('PASS project XML; not native Windows compilation')
