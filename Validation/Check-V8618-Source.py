from pathlib import Path
import xml.etree.ElementTree as ET
root=Path(__file__).resolve().parent.parent
r=lambda p:(root/p).read_text(encoding='utf-8-sig')
client=r('Common/ClientEngine.cpp');watch=r('Common/Watcher.cpp');server=r('Common/ClientSession.cpp');f=r('Common/ExtensionFilter.cpp');ui=r('FileServer/CFServerDlg.cpp')
assert f.index('log_folder::ExcludedFile(relPathUtf8, skipLog_)')<f.index('if (acceptAll_) return true;')
assert 'log_folder::DirectoryName(fd.cFileName)' in client
assert 'log_folder::DirectoryName(fd.cFileName)' in watch
assert watch.index('if (!log_folder::NormalizeEvent(msg)) return;')<watch.index('StatFile(full, sz, mt)')
assert 'log_folder::NormalizeEvent(current, skipLogFiles_.load())' in client and 'durableQueue_->AckMissing(item.seq)' in client
assert 'log_folder::NormalizeEvent(ev, skipLogFiles_.load())' in client and 'log_folder::NormalizeEvent(event, skipLogFiles_.load())' in client
assert client.count('log_folder::ExcludedFile(')>=3
assert 'log_folder::ExcludedDirectory(hello.watchRoot)' in server
assert 'if(!params_.filter.Accept(e.relPath)) continue;' in server
assert '!params_.filter.Accept(item.relPath)' in server
assert 'if (!log_folder::NormalizeEvent(ev, params_.filter.SkipLog())) return;' in server
assert 'if(!params_.filter.Accept(relPathUtf8)) return;' in server
assert 'log_folder::DirectoryName(name)' in ui and 'log_folder::DirectoryName(tail[i])' in ui
assert 'kVersion      = 13' in r('Common/Protocol.h')
for p in ('Common/Common.vcxproj','Common/Common.vcxproj.filters','Tests/Tests.vcxproj'):
    ET.parse(root/p)
print('PASS V8.6.18 exclusion source audit: inventory, watcher, old WAL, retry, server ingress, Tree, protocol')
