from pathlib import Path
import xml.etree.ElementTree as ET
root=Path(__file__).resolve().parent.parent
r=lambda p:(root/p).read_text(encoding='utf-8-sig')
s=r('Common/ServerRetention.h'); e=r('Common/ServerEngine.cpp'); c=r('Common/ClientSession.cpp'); ui=r('FileServer/CFServerDlg.cpp')
checks={
 'Retention default OFF': 'autoDeleteAfter7Days = false' in r('Common/ServerEngine.h'),
 'One conditional worker and joined on Stop': 'if(cfg_.autoDeleteAfter7Days)' in e and 'retentionThread_.join()' in e,
 'Only validated binding roots, no arbitrary root scan': 'DataRelative(ip,source,expected)' in s and 'roots.push_back(std::move(expected))' in s and 'OverlapsPath(previous,expected)' in s,
 'Reparse and private names rejected; ancestor handles pinned': 'FILE_FLAG_OPEN_REPARSE_POINT' in s and 'PinDirectory' in s and 'PrivateName(name)' in s and 'rootPins' in s,
 'Age and single-link check repeated on exact exclusive file handle': 'Expired(Ticks(info.ftCreationTime),Ticks(info.ftLastWriteTime),now)' in s and 'info.nNumberOfLinks!=1' in s and '0,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT' in s,
 'Only per-file handle disposition, never recursive delete': 'SetFileInformationByHandle' in s and 'remove_all(' not in s and 'DeleteFileW(' not in s,
 'Gate acquired before resolving signatures': c.index('retentionLease_=std::shared_lock')<c.index('if (!SendV5Signatures(candidate.path))'),
 'Gate released on existing transfer exit paths': 'if(retentionLease_.owns_lock()) retentionLease_.unlock()' in c and c.count('ReleaseTransferSlot();')>=5,
 'Stage timestamp before publishing verified new file': c.count('retention::StampStage(')==3 and 'if(params_.retentionEnabled && !retention::StampStage(v5_.stagePath))' in c,
 'Root-specific confirmed opt-in, default No': 'RetentionApprovedRootV8619' in ui and 'MB_YESNO|MB_ICONWARNING|MB_DEFBUTTON2' in ui and 'CheckRetentionRoot();\n    cfg.autoDeleteAfter7Days' in ui,
 'Checkbox and tree invalidation': 'IDC_CHECK_RETENTION_7D' in r('FileServer/FileServer.rc') and 'retentionTreeDirty_.exchange(false)' in ui,
 'V8.6.18 Log exclusions and protocol v10': 'kVersion      = 13' in r('Common/Protocol.h') and 'params_.filter.Accept(relPathUtf8)' in c,
 'Windows tests added to actual Tests project': 'test_v8619_retention.cpp' in r('Tests/Tests.vcxproj'),
}
for name,ok in checks.items():
 if not ok:raise AssertionError('FAIL '+name)
 print('PASS',name)
for p in ('Common/Common.vcxproj','Common/Common.vcxproj.filters','Tests/Tests.vcxproj','Tests/Tests.vcxproj.filters','FileServer/FileServer.vcxproj'): ET.parse(root/p)
print('PASS V8.6.19 static audit and Visual Studio XML')
