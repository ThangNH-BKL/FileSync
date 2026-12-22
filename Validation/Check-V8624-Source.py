from pathlib import Path
import xml.etree.ElementTree as ET
root=Path(__file__).resolve().parent.parent
r=lambda p:(root/p).read_text(encoding='utf-8-sig')
s=r('Common/ClientSession.cpp'); c=r('Common/ClientEngine.cpp'); f=r('Common/FastUnchangedFile.h'); l=r('Common/ServerLsmBaselineIndex.h'); i=r('Common/VerifiedUnchangedIndex.h')
assert 'kVersion      = 14' in r('Common/Protocol.h')
assert 'snapshotSpoolRemaining_ + snapshotCandidates_.size() + verifyBatch_.size()' in s
assert 'transferQueue_.HasPending(item.relPath)' in s
assert 'TryEnterVerification(this)' in s and 'CancelVerification(this)' in s
assert 'plan.destinationExisted&&!plan.legacyAdoption' in ''.join(s.split())
assert 'TryEnterProbe(this)' in s and 'WaitForVerification(this' in s
assert 'verifyPaths_.size()!=verifyBatch_.size()' in s
assert 'SameDigest(hashes[i],actual)' in s and 'RememberVerified(plan.destination,item.instanceId)' in s
assert s.index('MsgType::VERIFY_BATCH_ACK,ack.data()')<s.index('progressCounters_.completed+=matched')
assert 'FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE' in f
probe=r('Common/SourceBatchVerification.h')
assert 'SourceBatch(cfg_.watchRootUtf16' in c and 'file.Open(path,true)' in probe and 'SameDigest(first,second)' in probe
assert 'current.Open(path,true) && Matches(current, e)' in probe and 'file.Identity() == e.instanceId' in probe
assert 'file.Size() == e.size && file.MtimeNs() == e.mtimeNs' in probe and 'now == change' in probe
assert 'file.Token(after)&&after==token&&file.StillAtPath()' in s
assert 'GetVolumePathNameW' in f and 'FSCTL_READ_FILE_USN_DATA' in f and 'before.journalId!=after.journalId' in f
assert 'FILESYNC_EXPERIMENTAL_VERIFIED_CACHE' in r('Common/ServerEngine.cpp') and 'FILESYNC_DISABLE_FAST_UNCHANGED' in r('Common/ServerEngine.cpp')
assert 'Namespace::VerifiedIndex' in i and 'verified_index_v8624' in l and 'ReserveVerifiedBatch' in l
assert 'bytes.size()+encoded.size()>16384' in l and '2ull*1024*1024*1024' in l
# Snapshot batch result cannot acknowledge unrelated durable events.
ack=c[c.index('case MsgType::VERIFY_BATCH_ACK:'):c.index('case MsgType::V5_SIGNATURE_PAGE:')]
assert 'AckSentPath' not in ack and 'AckSkippedGeneration' not in ack
for p in root.rglob('*.vcxproj'):ET.parse(p)
for p in root.rglob('*.vcxproj.filters'):ET.parse(p)
print('PASS V8624 integration source audit and project XML (not Windows runtime)')
