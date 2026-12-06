from pathlib import Path
import xml.etree.ElementTree as ET
root=Path(__file__).resolve().parent.parent
r=lambda p:(root/p).read_text(encoding='utf-8-sig')
h=r('Common/ClientSession.h'); s=r('Common/ClientSession.cpp'); u=r('FileServer/CFServerDlg.cpp'); p=r('Common/ClientPresence.h')
assert 'HostFileProgress::From(publishedProgress_, publishedFileInventoryComplete_)' in h
assert 'std::lock_guard<std::mutex> p(progressMu_);' in h
assert 'publishedFileInventoryComplete_ = snapshotComplete_ && !buffered && !uiDrainingEvents_;' in s
assert 'entry.files = entry.online ? HostFileProgress{} : item.files;' in p
assert 'InsertColumn(3, _T("Total / Copied")' in u
assert 'SetColumnOrderArray(static_cast<int>(sizeof(columnOrder)/sizeof(columnOrder[0])),columnOrder)' in u and 'int columnOrder[] = {0,5,2,3,4,' in u
assert u.count('SetItemText(row,3,fileProgress)')==2
assert 'kVersion      = 13' in r('Common/Protocol.h')
for f in root.rglob('*.vcxproj'): ET.parse(f)
print('PASS V8623 source wiring and project XML (not Windows runtime)')
