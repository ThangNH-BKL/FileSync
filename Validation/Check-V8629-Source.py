from pathlib import Path
import re
import xml.etree.ElementTree as ET
root=Path(__file__).resolve().parent.parent
r=lambda p:(root/p).read_text(encoding='utf-8-sig')
ui=r('FileServer/CFServerDlg.cpp'); server=r('Common/ServerEngine.cpp'); session=r('Common/ClientSession.cpp'); client=r('Common/ClientEngine.cpp')
assert 'ON_BN_CLICKED(IDC_CHECK_SKIP_LOG, &CFServerDlg::OnBnClickedSkipLog)' in ui
assert 'GetProfileInt(L"Server",L"SkipLogFilesV8629",0)' in ui
assert 'WriteProfileInt(L"Server",L"SkipLogFilesV8629",' in ui
assert 'GetDlgItem(IDC_CHECK_SKIP_LOG)->EnableWindow(enabled)' in ui
assert 'cfg.skipLogFiles = IsDlgButtonChecked(IDC_CHECK_SKIP_LOG)==BST_CHECKED;' in ui
assert 'filter_.SetSkipLog(cfg_.skipLogFiles)' in server and 'p.filter = filter_' in server
assert 'ack.skipLogFiles = params_.filter.SkipLog() ? 1 : 0;' in session
assert 'const bool skipLog = ack.skipLogFiles != 0' in client
assert 'skipLogFiles_.exchange(skipLog)' in client
assert client.index('if (!DoHandshake(fc, err))')<client.index('const bool snapshotOk=SendSnapshot(fc)')
for arg in ('ev','event','current'):
    assert f'log_folder::NormalizeEvent({arg}, skipLogFiles_.load())' in client
assert 'serverFilter_.Accept(e.relPath)' in client and 'serverFilter_.SetSkipLog(ack.skipLogFiles!=0)' in client
assert 'if(!params_.filter.Accept(relPathUtf8)) return;' in session
assert 'if(!params_.filter.Accept(e.relPath)) continue;' in session
assert 'log_->Snapshot(bytes)' in client and 'JoinPath(metadataRoot_,L"client_conn.completed.log")' in session
assert 'kVersion      = 13' in r('Common/Protocol.h')
assert "v8629_loopback_skip_log_toggle" in r("Tests/test_loopback.cpp")
# Dialog units, not pixels. Check all top configuration rectangles, including labels.
def rects(rc):
    res=[]
    for line in rc.splitlines():
        m=re.search(r', (\d+), (\d+), (\d+), (\d+)(?:,|$)',line)
        if m:res.append((line,tuple(map(int,m.groups()))))
    return res
def no_overlap(rects,w,h):
    for i,(line,(x,y,a,b)) in enumerate(rects):
        assert x>=0 and y>=0 and x+a<=w and y+b<=h,line
        for line2,(u,v,c,d) in rects[:i]:
            assert x+a<=u or u+c<=x or y+b<=v or v+d<=y,(line,line2)
sr=r('FileServer/FileServer.rc'); cr=r('FileClient/FileClient.rc')
no_overlap(rects(sr[:sr.index('    LTEXT           "ON 0')]),535,89)
no_overlap(rects(cr[:cr.index('    LTEXT           "Status:')]),700,72)
get=lambda id:next(t for line,t in rects(cr) if id in line)
port=get('IDC_EDIT_PORT'); start=get('IDC_BTN_START'); stop=get('IDC_BTN_STOP'); watch=get('IDC_EDIT_WATCH'); token=get('IDC_EDIT_TOKEN'); browse=get('IDC_BTN_BROWSE')
assert start[0]-port[0]-port[2]==6 and stop[0]-start[0]-start[2]==6
assert start[1]==stop[1]==port[1]
assert watch[2]-token[2]==12 and browse[0]-watch[0]-watch[2]==6 and browse[1]==watch[1]
for p in root.rglob('*.vcxproj*'):ET.parse(p)
print('PASS V8629 config, handshake, client/server ingress, report isolation, dialog resource geometry, project XML')
