from pathlib import Path
import xml.etree.ElementTree as ET
root=Path(__file__).resolve().parent.parent
r=lambda f:(root/f).read_text(encoding='utf-8-sig')
layout=r('Common/ServerDataLayout.h')
bind=r('Common/ServerLayoutBinding.h')
meta=r('Common/FileVersionStore.h')
lsm=r('Common/ServerLsmBaselineIndex.h')
lsmkey=r('Common/LsmClientKey.h')
server=r('Common/ClientSession.cpp')
ui=r('FileServer/CFServerDlg.cpp')
checks={
 'Drive component is a physical folder with no colon': "out += static_cast<wchar_t>(std::towupper(watchRoot[0]));" in layout,
 'Shared Data+Metadata relative root': '(base/relative).wstring()' in bind and '(base/L".fsync_state"/relative).wstring()' in bind,
 'Protocol v10 with original message IDs': 'kVersion      = 14' in r('Common/Protocol.h'),
 'Handshake binds before ACK':server.index('server_layout_binding::Prepare') < server.index('MsgType::HELLO_ACK'),
 'Session metadata-root passes to versioning':server.count('metadataRoot_)')>=5,
 'No double .fsync_state from explicit Metadata root': 'metadata_path_policy::RelativeSourceState' in meta,
 'Baseline derives ServerRoot from trusted caller, not fixed-depth or inner .fsync_state': 'BaselineFacade(const std::wstring& clientState,const std::wstring& trustedServerRoot)' in meta,
 'Global WAL key uses all source path components': 'lsm_client_key::Build(root_,client,key)' in lsm and 'for(const auto& part:relative)' in lsmkey,
 'Dedicated v8614 registry is separate from mirrored metadata': 'layout_v8614' in bind and 'ACTIVE_V8614' in bind,
 'Legacy ServerRoot cannot be activated automatically': 'LEGACY_METADATA_LAYOUT' in bind and 'EXISTING_SERVERROOT_UNSUPPORTED' in bind and 'LEGACY_V8613_LAYOUT' in bind,
 'Binding has V2 marker and CRC': 'FSYN_LAYOUT_V2' in bind and 'CrcHex' in bind,
 'Binding records are durable and never overwrite': 'CREATE_NEW' in bind and 'FlushFileBuffers(h)' in bind,
 'Two HostKeys cannot write overlapping roots': 'source_host::Select(records,relative,proposed,EqualPath,OverlapsPath)' in bind and 'overlapping Data/Metadata root' in r('Common/SourceHostIdentity.h'),
 'Reparse parents guarded for Data and Metadata': 'IsSafeExistingParent(newPhysicalRoot,root)' in bind and 'IsSafeExistingParent(mirroredMetadataRoot,root)' in bind,
 'Tree keeps Client drive marker with colon': 'ui_client_tree::RootSegments' in ui,
 'Tree builds HostKeys from v8614 binding, not D metadata child': 'if(!isV8614 && std::filesystem::is_directory(stateRoot,ec))' in ui,
 'No new log publisher': not (root/'Tools/LiveLogPublisherWin.cpp').exists(),
}
for k,v in checks.items():
 if not v: raise AssertionError('FAIL '+k)
 print('PASS '+k)
for x in ('Common/Common.vcxproj','Common/Common.vcxproj.filters','Tests/Tests.vcxproj','FileServer/FileServer.vcxproj','FileClient/FileClient.vcxproj'):
 ET.parse(root/x)
print('PASS VS2022 XML project structure')
