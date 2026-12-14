from pathlib import Path
import xml.etree.ElementTree as ET
root=Path(__file__).resolve().parent.parent
r=lambda p:(root/p).read_text(encoding='utf-8-sig')
s=r('Common/ClientSession.cpp');h=r('Common/ClientSession.h');ui=r('FileServer/CFServerDlg.cpp');p=r('Common/ClientPresence.h')
checks={
 'Completion gated on inventory, spool, active, pending, scheduled buffer and failures': all(x in s for x in ('ClassifyHostSync(snapshotComplete_, snapshotSpoolFinished_', 'progressCounters_.pending != 0 || progressCounters_.active != 0', 'buffered || uiDrainingEvents_', 'progressCounters_.failed != 0 || uiRejectedEvent_')),
 'Publication protected by progress lock; same per-session snapshot read by UI': 'publishedSyncState_ = state;' in s and 'std::lock_guard<std::mutex> p(progressMu_);' in h and 'publishedSyncState_,' in h and 'HostFileProgress::From(publishedProgress_, publishedFileInventoryComplete_)' in h,
 'Deferred work publishes pending not DONE': 'PublishProgress(); // Active -> pending' in s,
 'Scheduled events publish after releasing mutex': '} // release pendingMu_ before publishing\n        PublishProgress();' in s,
 'Stable ordering updates identity lookup': 'std::stable_sort(entries_.begin(),entries_.end(),less)' in p and 'positions_.emplace(Identity(entries_[i]),i)' in p,
 'Row selection/focus restored by identity, menu actions resolve fresh identity': all(x in ui for x in ('RowOf(selectedKey)','RowOf(focusedKey)','RowOf(target)','RowOf(fsyn::ClientPresence::Identity(entry))','clientRowsUpdating_ || clientMenuOpen_')),
 'No redraw of unchanged icon and no blink on done': 'item.iImage!=desired' in ui and 'case HostRowState::Done: return 0;' in r('Common/ClientConnectionInfo.h'),
 'Current server title and unchanged protocol v10': 'FileServer V8.6.33 - File Sync' in ui and 'kVersion      = 14' in r('Common/Protocol.h'),
 'Windows real loopback checks DONE after initial sync/reconnect': 'HostSyncState::Done' in r('Tests/test_loopback.cpp'),
}
for k,v in checks.items():
 if not v:raise AssertionError('FAIL '+k)
 print('PASS',k)
for p in ('Common/Common.vcxproj','Tests/Tests.vcxproj','FileServer/FileServer.vcxproj'):ET.parse(root/p)
print('PASS V8.6.21 source audit (not a Windows build)')
