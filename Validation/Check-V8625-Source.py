from pathlib import Path
import re
import xml.etree.ElementTree as ET
root=Path(__file__).resolve().parent.parent
r=lambda p:(root/p).read_text(encoding='utf-8-sig')
ui=r('FileServer/CFServerDlg.cpp'); rc=r('FileServer/FileServer.rc'); h=r('Common/ServerEngine.h'); e=r('Common/ServerEngine.cpp'); s=r('Common/ClientSession.cpp')
for id,key,default,field in [('IDC_CHECK_FAST_UNCHANGED','FastUnchangedV8625',1,'fastUnchangedEnabled'),('IDC_CHECK_COMPARE_LOG','CompareLogV8625',0,'comparisonLogEnabled')]:
    assert f'ON_BN_CLICKED({id}, &CFServerDlg::OnBnClickedVerificationOptions)' in ui
    assert f'GetDlgItem({id})->EnableWindow(enabled)' in ui
    assert f'GetProfileInt(L"Server",L"{key}",{default})' in ui
    assert f'WriteProfileInt(L"Server",L"{key}",' in ui
    assert f'cfg.{field} = IsDlgButtonChecked({id})==BST_CHECKED;' in ui
    assert re.search(r'CONTROL\s+"[^"]+", '+id+r', "Button", BS_AUTOCHECKBOX \| WS_TABSTOP',rc)
assert 'cfg.verificationOptionsFromDialog = true;' in ui
assert 'verificationOptions_=verification_benchmark::Resolve' in e
assert e.index('verificationOptions_=')<e.index('acceptThread_ =')
assert 'p.fastUnchangedEnabled = verificationOptions_.fast;' in e
assert 'p.comparisonLogEnabled = verificationOptions_.stats;' in e
assert 'if(verificationOptions_.experimentalCache)' in e
assert 'params_.fastUnchangedEnabled&&item.size<=kMaxFileBytes' in s
assert 'comparisonReport_.Begin(params_.comparisonLogEnabled,params_.fastUnchangedEnabled,' in s
assert 'ReportComparison(publishedSyncState_,true,publishedFileInventoryComplete_);' in s
assert 'ReportComparison(state,false,snapshotComplete_ && !buffered && !uiDrainingEvents_);' in s
assert 'if(!params_.comparisonLogEnabled)return;' in s
assert 'kVersion      = 14' in r('Common/Protocol.h')
# Resource geometry: all first-row controls stay within the unchanged dialog,
# and do not intersect one another. Runtime font rendering still needs MFC QA.
first=rc[rc.index('BEGIN'):rc.index('    LTEXT           "Root:"')]
rects=[]
for line in first.splitlines():
    m=re.search(r', (\d+), (\d+), (\d+), (\d+)(?:,|$)',line)
    if m: rects.append(tuple(map(int,m.groups())))
assert len(rects)==10,rects
for i,(x,y,w,height) in enumerate(rects):
    assert x>=0 and y>=0 and x+w<=535 and y+height<=28
    for xx,yy,ww,hh in rects[:i]:
        assert x+w<=xx or xx+ww<=x or y+height<=yy or yy+hh<=y,(x,y,w,height,xx,yy,ww,hh)
for p in root.rglob('*.vcxproj*'):ET.parse(p)
print('PASS checkbox config, immutable Start options, session reports, first-row resource geometry, protocol and project XML')
