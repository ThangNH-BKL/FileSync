from pathlib import Path
import xml.etree.ElementTree as ET
root=Path(__file__).resolve().parent.parent
r=lambda p:(root/p).read_text(encoding='utf-8-sig')
s=r('Common/ClientSession.cpp'); c=r('Common/ClientEngine.cpp'); ui=r('FileServer/CFServerDlg.cpp'); l=r('Common/Logger.cpp')
assert 'CountSync' in ui and 'sync.NotDone()' in ui
assert 'IDC_STATIC_HOST_SYNC_COUNTS' in ui and 'IDC_STATIC_HOST_SYNC_COUNTS' in r('FileServer/FileServer.rc')
assert 'compact_log::Context(peerIp_,clientWatchRoot_)' in s
assert '::getsockname(sock_' in c and 'compact_log::Context(localIp,' in c
assert 'compact_log::Start(m.path,m.size)' in s and 'compact_log::Done(v5_.path' in s
assert 'compact_log::Start(path,size)' in c and 'compact_log::Done(committed.relPath,committed.finalSize)' in c
assert 'if (!unchanged)' in c and 'if(!perf::QuietSuccess())' in s
assert 'line += context_;' in l and 'context_.swap(context)' in l
assert 'kVersion      = 14' in r('Common/Protocol.h')
for p in ('Common/Common.vcxproj','Common/Common.vcxproj.filters','FileServer/FileServer.vcxproj','FileClient/FileClient.vcxproj'):ET.parse(root/p)
print('PASS V8622 source wiring (not Windows runtime)')
