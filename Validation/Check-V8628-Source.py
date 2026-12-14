from pathlib import Path
import xml.etree.ElementTree as ET
r=Path(__file__).resolve().parent.parent
read=lambda p:(r/p).read_text(encoding='utf-8-sig')
c=read('Common/ClientEngine.cpp');s=read('Common/ClientSession.cpp');l=read('Common/Logger.cpp');w=read('Common/Watcher.cpp')
assert 'if(!serverFilter_.Accept(e.relPath)){++skipped;continue;}' in c
assert 'if(log_folder::ExcludedFile(ev.relPath)) continue;' in w
assert 'log_->Snapshot(bytes)' in c and 'Sha256::HashBuffer(bytes.data(),bytes.size(),hash)' in c
assert 'client_report::ClientReady(queue_->Size(),sourceRetries_.size(),' in c
assert 'if(!snapshotEnabled_ || !fp_' in l and 'std::lock_guard<std::mutex> g(mu_);\n    out.clear();' in l
assert 'client_report::Ready(publishedSyncState_==HostSyncState::Done' in s
assert 'if(!reportRequested_)return;' in s and 'client_report::CanAppend(reportBytes_,payload.size())' in s
assert 'JoinPath(metadataRoot_,L"client_conn.completed.log")' in s
assert 'FlushFileBuffers(reportHandle_)' in s and 'std::memcmp(digest,payload.data(),32)==0' in s
assert 'MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH' in s
assert s.index('ResetClientReport();')<s.index('syncState_.clear();')<s.index('ReleaseTransferSlot();',s.index('syncState_.clear();'))
assert 'params_.transferControl->PaceReceived(payload.size(),stop_)' in s and 'type==MsgType::CLIENT_REPORT_DATA' in s
assert 'MsgType::CLIENT_REPORT_DATA' in read('Common/FrameCodec.cpp')
assert 'v8628_loopback_completed_client_report' in read('Tests/test_loopback.cpp')
assert 'kVersion      = 14' in read('Common/Protocol.h')
for p in r.rglob('*.vcxproj*'): ET.parse(p)
print('PASS V8628 integration source checks and project XML; Windows runtime not executed')
