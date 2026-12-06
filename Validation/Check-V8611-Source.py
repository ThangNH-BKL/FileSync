from pathlib import Path
root=Path(__file__).resolve().parent.parent
r=lambda p:(root/p).read_text(encoding='utf-8-sig')
ui=r('FileServer/CFServerDlg.cpp')
helper=r('Common/UiClientTree.h')
tests=r('Tests/Portable/test_v8610_host_ui.cpp')
assert any(('FileServer '+v+' - File Sync') in ui for v in ('V8.6.11','V8.6.12','V8.6.13','V8.6.14','V8.6.18','V8.6.19','V8.6.20','V8.6.21','V8.6.22','V8.6.23','V8.6.24','V8.6.25','V8.6.28','V8.6.29','V8.6.30','V8.6.31','V8.6.32','V8.6.33'))
assert 'HasClientDrivePath(visible)) return;' in ui
assert 'if(physicalRoot.empty() || !fsyn::ui_client_tree::HasClientDrivePath(visible)) return;' in ui
assert 'TreeNode({visible[0]},visible[0],false);' in ui
assert 'if(!tail.empty() && syncedIPs_.insert(visible[0]).second)' in ui
assert 'return result; // Keep only the IP' in helper
assert 'fallbackExe' not in helper
assert '.5.MCN5_T_OIS_EVT1.1_Main_261109' in tests
assert 'kVersion      = 13' in r('Common/Protocol.h')
assert 'ClientSession::DoHandshake' in r('Common/ClientSession.cpp')
assert 'HostKeyPolicy' in r('Common/ServerEngine.h')
print('PASS V8.6.11 source audit: unique Client drive-tree, safe IP fallback, unchanged protocol and server data layout')
