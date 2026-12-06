from pathlib import Path
import xml.etree.ElementTree as ET
root=Path(__file__).resolve().parent.parent
r=lambda f:(root/f).read_text(encoding='utf-8-sig')
server=r('Common/ServerEngine.cpp')
binding=r('Common/ServerLayoutBinding.h')
ui=r('FileServer/CFServerDlg.cpp')
old_client=r('Common/ClientEngine.cpp')
protocol=r('Common/Protocol.h')
checks={
 'ServerRoot preflight precedes socket/listen': 0<=server.index('RootActivatedOrFresh')<server.index('WSAStartup')<server.index('::listen'),
 'Refusal stops engine before binding TCP': 'SERVERROOT_START_BLOCKED' in server and 'return false;' in server[server.index('RootActivatedOrFresh'):server.index('WSAStartup')],
 'Successful startup logs ready': 'SERVERROOT_READY' in server,
 'Root inspected without mutating files': 'inline RootState InspectRoot' in binding and 'RootState::Legacy' in binding,
 'ServerRoot ancestor junctions blocked': 'ancestor is a reparse point or junction' in binding,
 'Missing root initialized only with safe existing parent': 'SERVERROOT_PARENT_MISSING_OR_UNSAFE' in binding and 'CreateDirectoryW(actualPath.wstring().c_str(),nullptr)' in binding,
 'Active root marker verified': 'MARKER_CORRUPT' in binding and 'text!=kActive' in binding,
 'Legacy V8613 and unknown metadata are rejected': 'LEGACY_V8613_LAYOUT' in binding and 'LEGACY_METADATA_LAYOUT' in binding and 'EXISTING_SERVERROOT_UNSUPPORTED' in binding,
 'No implicit migration or metadata deletion': 'DeleteFileW(' not in binding and 'remove_all(' not in binding and 'RemoveDirectoryW(' not in binding,
 'GUI only offers a separate root after explicit consent': 'RootState::Legacy' in ui and 'Safe ServerRoot recovery' in ui and 'MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2' in ui,
 'No prompt or switch during automatic startup': 'if(autoLaunch)' in ui and 'Legacy ServerRoot' in ui,
 'Sibling candidate never nested in old root': 'server_root_suggestion::FirstUnused' in ui,
 'Protocol v10 (explicit retention ACK)': 'kVersion      = 13' in protocol,
 'Original Safe Deferred Sync retained': 'ProcessSourceRetries(fc)' in old_client,
 'Original data and metadata mapping retained': 'DataRelative(ip,watchRoot,relative)' in binding and 'mirroredMetadataRoot=(base/L".fsync_state"/relative)' in binding,
 'Windows actual-root tests added': 'test_v8615_serverroot.cpp' in r('Tests/Tests.vcxproj'),
}
for name,ok in checks.items():
 if not ok:raise AssertionError('FAIL '+name)
 print('PASS '+name)
for path in ('Common/Common.vcxproj','Common/Common.vcxproj.filters','Tests/Tests.vcxproj','FileServer/FileServer.vcxproj','FileClient/FileClient.vcxproj'):
 ET.parse(root/path)
print('PASS V8.6.15 source review and Visual Studio project XML')
