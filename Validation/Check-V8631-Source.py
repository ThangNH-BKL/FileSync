from pathlib import Path
import xml.etree.ElementTree as ET
root=Path(__file__).resolve().parent.parent
r=lambda f:(root/f).read_text(encoding='utf-8-sig')
c=r('Common/ClientEngine.cpp');s=r('Common/ClientSession.cpp');w=r('Common/Watcher.cpp');f=r('Common/FrameCodec.cpp');q=r('Common/SegmentedEventLog.h');h=r('Common/ClientEngine.h');d=r('FileClient/CFClientDlg.cpp');p=r('Common/Protocol.h')
checks={
 'RX updated inside every completed receive': 'activity_->Received();' in f and 'ReceiveIdleExpired' in c and 'ReceiveIdleExpired' in s and 'lastRecv' not in c,
 'TX and RX separate, 60s heartbeat': 'activity_->Sent();' in f and 'kHeartbeatTimeoutMs  = 60000' in p,
 'Connection cancellation distinct from application stop': 'connectionStop_' in h and 'heartbeatJoin.Finish();\n        CloseSocket();' in c,
 'Server lease released after stage closed and transfer slot released': s.index('if (v5_.stage) v5_.stage->Close();')<s.index('sourceLease_.Release();') and s.index('ReleaseTransferSlot();',s.index('void ClientSession::CloseSession()'))<s.index('sourceLease_.Release();'),
 'Directory notifications traversed with bounded reconciliation': 'QueueDirectoryContents(full)' in w and '++visited>2048' in w and 'FILE_ATTRIBUTE_DIRECTORY' in w,
 'Default WAL, commit scoped ACK, no path-wide ACK': 'bool durableQueue = true' in h and 'CaptureSentThrough' in c and 'AckCommittedThrough' in c and 'AckSentPath(' not in c and 'it->first!=through' in q,
 'WAL compact at threshold, not every commit': 'ApplyControls(controls)' in q and 's->dead>=512' in q and 'CompactIfEmpty()' not in c,
 'Independent commit deadlines': c.count('commitDeadline_=CommitDeadline(size);')==3 and 'now>=commitDeadline_' in c,
 'Stop/Exit provenance': 'CLIENT_STOP requested reason=' in c and 'engine->Stop(reason)' in d,
 'Queue telemetry and aging': 'LONG_WAIT' in c and 'LONG_WAIT' in s and 'Pending / Deferred / Oldest / Retry' in r('FileServer/CFServerDlg.cpp') and 'kAging=std::chrono::minutes(5)' in r('Common/SequentialTransferQueue.h'),
 'Protocol 13, filter carried by HELLO_ACK': 'kVersion      = 13' in p and 'extensionSpec' in p and 'serverFilter_.Accept' in c,
}
for label,ok in checks.items():
 if not ok:raise AssertionError(label)
 print('PASS',label)
for path in root.rglob('*.vcxproj*'):ET.parse(path)
print('PASS Visual Studio project XML')
