from pathlib import Path
import xml.etree.ElementTree as ET
root=Path(__file__).resolve().parent.parent
r=lambda p:(root/p).read_text(encoding='utf-8-sig')
b=r('Common/ServerLayoutBinding.h');s=r('Common/ClientSession.cpp');h=r('Common/SourceHostIdentity.h');u=r('FileServer/CFServerDlg.cpp');t=r('Common/ServerRetention.h')
checks={
 'actual TCP peer, complete WatchRoot, legacy EXE field advisory': 'const std::string ipFolder = peerIp_;' in s and 'watchRoot,physicalRoot,metadataRoot,bindingError,&bindingName,&boundWatchRoot' in s and 'SanitizeHostKey(hello.exeFolder)' not in s,
 'new binding SHA256, existing binding resolved by path': 'Sha256::HashBuffer(bytes.data(),bytes.size(),digest)' in b and 'source_host::Select(records,relative,proposed,EqualPath,OverlapsPath)' in b and 'name=isBound?selected.match->name:proposed' in b,
 'legacy record CRC, UTF8, recomputed physical path and corruption refusal': 'detail::CrcHex(body)' in b and 'WideToUtf8(watchRoot)==bytes.substr' in b and 'DataRelative(ip,record.watchRoot,expected)' in b and 'corrupt or invalid binding record' in b,
 'legacy aliases and original physical paths preserved': 'if(isBound)relative=selected.match->relative;' in b and '(base/L".fsync_state"/relative).wstring()' in b and '(base/relative).wstring()' in b,
 'overlap, duplicate record, new name collision and bounded registry': all(x in h for x in ('overlapping Data/Metadata root','duplicate binding for the same WatchRoot','source identity collision','kMaxBindingsPerIp = 4096')),
 'Windows ordinal comparison and short alias protection for existing and new roots': 'CompareStringOrdinal' in b and 'GetLongPathNameW' in b and 'HasOrdinaryPathSpelling(oldData,root)' in b and 'HasOrdinaryPathSpelling(newPhysicalRoot,root)' in b,
 'no overwrite or adoption of unbound destinations': 'CREATE_NEW' in b and 'FlushFileBuffers(h)' in b and 'unbound Data/Metadata destination exists' in b and 'DeleteFileW(' not in b and 'remove_all(' not in b,
 'resolved key before policy, lease and ACK': s.index('const std::string key = ipFolder +')<s.index('IsPaused(key)')<s.index('sourceLease_.TryAcquire(key)')<s.index('MsgType::HELLO_ACK'),
 'lease held until stage and report closed': s.index('ResetClientReport();')<s.index('syncState_.clear();')<s.index('sourceLease_.Release();')<s.index('dead_.store(true);'),
 'stable spool namespace and displayed source': 'Utf8ToWide(ipFolder)/Utf8ToWide(bindingName)' in s and 'clientWatchRoot_ = WideToUtf8(boundWatchRoot)' in s,
 'admin keys use case canonicalization, history intact': 'CanonicalKey' in r('Common/HostKeyPolicy.h') and 'PausedHostKeysV1' in u and 'HiddenHostHistoryV1' in u,
 'tree and retention still consume single registry, no invented route on corruption': 'layout_v8614' in u and 'layout_v8614' in t and 'if(physicalRoot.empty() || !fsyn::ui_client_tree::HasClientDrivePath(visible)) return;' in u and 'OverlapsPath(previous,expected)' in t,
 'protocol 13 and .log/report wiring': 'kVersion      = 14' in r('Common/Protocol.h') and 'ack.skipLogFiles = params_.filter.SkipLog() ? 1 : 0;' in s and 'JoinPath(metadataRoot_,L"client_conn.completed.log")' in s,
 'actual Windows tests included in preexisting Tests project': 'v8630_four_sources_preserve_legacy_binding_and_data' in r('Tests/test_v8616_binding.cpp') and 'v8630_loopback_four_sources_same_pc_pause_and_reconnect' in r('Tests/test_loopback.cpp') and 'test_v8616_binding.cpp' in r('Tests/Tests.vcxproj') and 'test_loopback.cpp' in r('Tests/Tests.vcxproj'),
}
for k,v in checks.items():
 if not v: raise AssertionError(k)
 print('PASS',k)
for p in root.rglob('*.vcxproj*'):ET.parse(p)
print('PASS project XML (not MSVC build)')
