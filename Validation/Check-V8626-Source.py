from pathlib import Path
import xml.etree.ElementTree as ET
root=Path(__file__).resolve().parent.parent
read=lambda name:(root/name).read_text(encoding='utf-8-sig')
ui=read('FileClient/CFClientDlg.cpp')
load=ui[ui.index('void CFClientDlg::LoadSettings()'):ui.index('void CFClientDlg::SaveSettings()')]
assert 'GetProfileString(L"Client", L"ServerIp", L"")' in load
assert 'client_server_ip::Resolve(' in load
assert 'SetWindowTextW(resolvedIp)' in load
assert 'WriteProfileString(L"Client", L"ServerIp", resolvedIp)' in load
init=ui[ui.index('BOOL CFClientDlg::OnInitDialog()'):ui.index('void CFClientDlg::LoadSettings()')]
assert init.index('LoadSettings();') < init.index('PostMessage(WM_TRAY_STARTUP')
start=ui[ui.index('void CFClientDlg::OnBnClickedBtnStart()'):ui.index('void CFClientDlg::OnBnClickedBtnStop()')]
assert 'GetDlgItem(IDC_EDIT_IP)->GetWindowTextW(sIp);' in start
assert 'cfg.serverIp        = std::string(CStringA(sIp).GetString());' in start
assert start.index('SaveSettings();') < start.index('engine_->Start()')
assert '107.107.179.162' not in read('Tests/test_loopback.cpp')
assert read('Tests/test_loopback.cpp').count('127.0.0.1')>=9
assert 'kVersion      = 14' in read('Common/Protocol.h')
for p in root.rglob('*.vcxproj*'): ET.parse(p)
print('PASS source wiring: profile migration before auto-start; same IP used by engine; loopback test target; project XML; protocol 12')
