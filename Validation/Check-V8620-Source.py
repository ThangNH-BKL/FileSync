from pathlib import Path
import xml.etree.ElementTree as ET
root=Path(__file__).resolve().parent.parent
r=lambda p:(root/p).read_text(encoding='utf-8-sig')
s=r('Common/ClientSession.cpp'); c=r('Common/ClientEngine.cpp'); d=r('Common/ServerRetention.h'); e=r('Common/ServerEngine.cpp'); ui=r('FileServer/CFServerDlg.cpp'); h=r('Common/RetentionHistory.h')
checks={
 'Explicit v10 skip ACK, not FILE_COMMITTED': 'kVersion      = 14' in r('Common/Protocol.h') and 'FILE_SKIPPED        = 26' in r('Common/Protocol.h') and 'MsgType::FILE_SKIPPED' in s and 'case MsgType::FILE_SKIPPED:' in c,
 'No-resync defaults off and is scoped to selected root': 'noResyncDeleted = false' in r('Common/ServerEngine.h') and 'NoResyncApprovedRootV8620' in ui and 'IDC_CHECK_NO_RESYNC' in r('FileServer/FileServer.rc'),
 'Missing physical generation required, no skip for reservation alone': 'if(params_.noResyncDeleted && !plan.destinationExisted)' in s and 'error==ERROR_FILE_NOT_FOUND||error==ERROR_PATH_NOT_FOUND' in s and 'deletionHistory->Known(plan.destination,id->second,known)' in s,
 'Durable history before physical deletion while holding gate': d.index('if(record && !record())')<d.index('::SetFileInformationByHandle') and 'ExistingPhysicalIdentity' in e and 'deletionHistory_->Remember(physical,id)' in e,
 'Verified commits/unchanged and explicit skip separate': s.count('RememberVerified(')==5 and 'RememberVerified(plan.destination,item.instanceId)' in s and '++progressCounters_.skipped' in s and 'AckSkippedGeneration' in c,
 'History distinct from baseline index': 'Namespace::RetentionHistory' in h and 'retention_history_v8620' in r('Common/ServerLsmBaselineIndex.h'),
 'History startup validation precedes listening': e.index('deletionHistory_->Ready()')<e.index('::listen(listenSock_'),
 'Bounded nonrecursive skip processing': 'skippedBatch<64' in s and 'if(transferQueue_.Active())return' in s,
 'Exact on-wire identity in WAL acknowledgment': 'MarkSent(item.seq,wireIdentity)' in c and 'it->second.identity!=id' in r('Common/SegmentedEventLog.h'),
 'Existing Windows test project contains actual loopback and retention tests': 'test_loopback.cpp' in r('Tests/Tests.vcxproj') and 'test_v8619_retention.cpp' in r('Tests/Tests.vcxproj') and 'v8620_loopback_skip_deleted_then_allow_restore' in r('Tests/test_loopback.cpp'),
}
for name,ok in checks.items():
 if not ok:raise AssertionError('FAIL '+name)
 print('PASS',name)
for p in ('Common/Common.vcxproj','Common/Common.vcxproj.filters','Tests/Tests.vcxproj','FileServer/FileServer.vcxproj','FileClient/FileClient.vcxproj'):ET.parse(root/p)
print('PASS V8.6.20 source checks (not a Windows build)')
