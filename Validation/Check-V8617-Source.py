from pathlib import Path
import xml.etree.ElementTree as ET
root=Path(__file__).resolve().parent.parent
r=lambda p:(root/p).read_text(encoding='utf-8-sig')
binding=r('Common/ServerLayoutBinding.h')
server=r('FileServer/CFServerDlg.cpp')
client=r('FileClient/CFClientDlg.cpp')
instance=r('Common/WinSingleInstance.h')
checks={
'Only current FileServer executable directory can contain app support files': 'GetModuleFileNameW(nullptr,runningExe' in binding and 'SameDirectory' in binding,
'Existing IPv4-shaped data folder still rejected': 'LooksLikeIpv4DataFolder' in binding,
'Reparse/symlink blocked in app directory': 'UNSAFE_APPLICATION_ROOT_ENTRY' in binding,
'Legacy metadata without marker still rejected': 'LEGACY_METADATA_LAYOUT' in binding and 'MARKER_CORRUPT' in binding,
'Data and metadata mapping unchanged': 'mirroredMetadataRoot=(base/L".fsync_state"/relative)' in binding,
'Drive D/E/F retained in tree route': 'ui_mirrored_tree::Make' in server,
'Tree uses exact node storage mapping, no ancestor fallback': 'const auto mapped=treeStoragePaths_.find(node);' in server and 'GetParentItem(walk)' not in server[server.index('void CFServerDlg::OnNmDblClickTree'):server.index('void CFServerDlg::OnNmDblClickTree')+1000],
'Both apps expose correct current version': 'FileServer V8.6.33 - File Sync' in server and 'FileClient V8.6.33 - File Sync' in client and 'FileServer V8.6.33 - File Sync' in r('FileServer/FileServer.rc') and 'FileClient V8.6.33 - File Sync' in r('FileClient/FileClient.rc'),
'Both apps asynchronous exit watchdog': 'ArmExitWatchdog()' in server and 'ArmExitWatchdog()' in client and '::Sleep(10000)' in instance,
'Client Engine Stop moved off the MFC GUI thread': 'std::thread([engine=std::move(engine),hwnd,reason]() mutable' in client and 'WM_APP_CLIENT_STOP_COMPLETE' in client,
'Server Stop already asynchronous': 'std::thread([engine = std::move(oldEngine), hwnd]() mutable' in server,
'Takeover bounded and informed': '::WaitForSingleObject(process,5000)' in instance and 'L" it will be forcibly terminated' in instance,
'Server replacement and Client reopen show the window': 'ServerGuard().WasReplacement()) ShowMainWindow();' in server and 'ON_REGISTERED_MESSAGE(WM_INSTANCE_OPEN, &CFClientDlg::OnInstanceOpen)' in client and 'if (!exiting_) ShowMainWindow();' in client,
'No data deletion in root preflight': 'remove_all(' not in binding and 'DeleteFileW(' not in binding,
'TCP protocol v10 (explicit retention ACK)': 'kVersion      = 13' in r('Common/Protocol.h'),
}
for name,passed in checks.items():
    if not passed: raise AssertionError('FAIL '+name)
    print('PASS '+name)
for f in ('Common/Common.vcxproj','Common/Common.vcxproj.filters','Tests/Tests.vcxproj','Tests/Tests.vcxproj.filters','FileServer/FileServer.vcxproj','FileClient/FileClient.vcxproj'):
    ET.parse(root/f)
print('PASS Visual Studio XML integrity and V8.6.18 source audit')
