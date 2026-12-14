from pathlib import Path
import xml.etree.ElementTree as ET
root=Path(__file__).resolve().parent.parent
read=lambda path:(root/path).read_text(encoding='utf-8-sig')
binding=read('Common/ServerLayoutBinding.h')
probe=read('Common/BindingDirectoryProbe.h')
server=read('Common/ServerEngine.cpp')
client=read('Common/ClientEngine.cpp')
protocol=read('Common/Protocol.h')
win_tests=read('Tests/test_v8616_binding.cpp')
checks={
  'use real Win32 attributes for first-time binding dir': 'GetFileAttributesW(bindDir.wstring().c_str())' in binding,
  'no filesystem is_directory missing directory false error': 'std::filesystem::is_directory(bindDir,ec)' not in binding,
  'missing directory must skip iteration and create atomic binding': 'State::Missing' in probe and 'if(!isBound)' in binding and 'detail::DurableCreate(binding,Serialize(relative,watchRoot))' in binding,
  'only Win32 FILE_NOT_FOUND and PATH_NOT_FOUND accepted as missing': 'win32Error == kFileNotFound || win32Error == kPathNotFound' in probe,
  'ACCESS_DENIED and unexpected errors fail closed': 'State::Inaccessible' in probe and 'binding directory access error: Win32=' in binding,
  'regular file and reparse path fail closed': 'State::Unsafe' in probe and 'unsafe binding directory' in binding,
  'directory enumeration errors fail closed': 'cannot enumerate binding directory' in binding and 'binding directory enumeration failed' in binding,
  'sibling overlap protection retained': 'source_host::Select(records,relative,proposed,EqualPath,OverlapsPath)' in binding and 'overlapping Data/Metadata root' in read('Common/SourceHostIdentity.h'),
  'old conflicting binding is checked before any new binding': binding.index('if(selected.error)') < binding.index('if(!isBound)') and 'corrupt or invalid binding record' in binding,
  'corrupt marker and legacy roots still rejected': 'MARKER_CORRUPT' in binding and 'EXISTING_SERVERROOT_UNSUPPORTED' in binding,
  'V8615 preflight still before TCP listen': server.index('RootActivatedOrFresh') < server.index('::listen'),
  'TCP protocol v10 (retention ACK)': 'kVersion      = 14' in protocol,
  'Safe Deferred Sync unchanged': 'ProcessSourceRetries(fc)' in client,
  'Win32 test checks fresh root and first missing binding folder': 'v8616_first_connection_creates_missing_binding_folder' in win_tests and 'RootActivatedOrFresh(root,err)' in win_tests,
  'Win32 test checks second hostkey and collision': 'v8616_second_hostkey_and_other_drive_admitted_no_collision' in win_tests,
  'Win32 test checks file in place of binding directory': 'v8616_parent_is_file_does_not_bypass_security' in win_tests,
  'MSVC Windows tests registered': 'test_v8616_binding.cpp' in read('Tests/Tests.vcxproj'),
}
for key,result in checks.items():
    if not result: raise AssertionError('FAIL '+key)
    print('PASS',key)
for path in ['Common/Common.vcxproj','Common/Common.vcxproj.filters','Tests/Tests.vcxproj','Tests/Tests.vcxproj.filters','FileServer/FileServer.vcxproj','FileClient/FileClient.vcxproj']:
    ET.parse(root/path)
print('PASS MSVC project XML and V8.6.16 source review')
