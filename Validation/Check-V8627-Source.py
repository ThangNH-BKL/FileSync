from pathlib import Path
import xml.etree.ElementTree as ET
root=Path(__file__).resolve().parent.parent
read=lambda name:(root/name).read_text(encoding='utf-8-sig')
for side in ('Client','Server'):
    ui=read(f'File{side}/CF{side}Dlg.cpp')
    load=ui[ui.index(f'void CF{side}Dlg::LoadSettings()'):ui.index(f'void CF{side}Dlg::SaveSettings()')]
    assert '#include "DefaultTokenPolicy.h"' in ui
    assert f'GetProfileString(L"{side}", L"Token", L"")' in load
    assert 'default_token::Resolve(' in load
    assert 'SetWindowTextW(resolvedToken)' in load
    assert f'WriteProfileString(L"{side}", L"Token", resolvedToken)' in load
    assert 'AppendLog("WARN: cannot save migrated Token; using resolved token for this session.")' in load
    init=ui[ui.index(f'BOOL CF{side}Dlg::OnInitDialog()'):ui.index(f'void CF{side}Dlg::LoadSettings()')]
    assert init.index('LoadSettings();') < init.index('PostMessage(WM_TRAY_STARTUP')
    assert 'GetDlgItem(IDC_EDIT_TOKEN)->GetWindowTextW(sToken);' in ui
    assert f'File{side} V8.6.33 - File Sync' in ui
    assert f'File{side} V8.6.33 - File Sync' in read(f'File{side}/File{side}.rc')
assert 'cfg.token           = std::string(CStringA(sToken).GetString());' in read('FileClient/CFClientDlg.cpp')
assert 'cfg.token = CStringA(sToken);' in read('FileServer/CFServerDlg.cpp')
assert 'kVersion      = 13' in read('Common/Protocol.h')
for p in root.rglob('*.vcxproj*'): ET.parse(p)
print('PASS source audit: both profiles, automatic startup, engine token, protocol, version and project XML')
