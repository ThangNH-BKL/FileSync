from pathlib import Path
import xml.etree.ElementTree as ET
root=Path(__file__).resolve().parent.parent
r=lambda p:(root/p).read_text(encoding='utf-8-sig')
c=r('Common/ClientEngine.cpp');s=r('Common/ClientSession.cpp');h=r('Common/ClientHealth.h');q=r('Common/SegmentedEventLog.h');u=r('FileServer/CFServerDlg.cpp');p=r('Common/ClientPresence.h');sh=r('Common/ClientSession.h');w=r('Common/Protocol.h')
health=c[c.index('client_health::Report ClientEngine::HealthReport'):c.index('void ClientEngine::CancelConnection')]
observe=s[s.index('void ClientSession::ObserveHeartbeat'):s.index('void ClientSession::HandleFrame')]
checks={
 'v13 optional heartbeat only; strict fixed 64-byte CH33 payload, no new command': 'kVersion      = 13' in w and 'kWireBytes=64' in h and 'n!=kWireBytes' in h and 'publish?wire.data():nullptr' in c and 'MsgType::HEARTBEAT,publish?' in c,
 'report after authenticated handshake, independent of active transfers':c.index('if (!DoHandshake(fc, err))')<c.index('client_health::Schedule reportSchedule') and 'if (!publish && control.RecentlyActive(15000)) continue;' in c,
 '60s steady, 5s state changes; no per-file reporting':'kReportIntervalMs=60000,kChangeIntervalMs=5000,kStaleMs=180000' in h and 'reportSchedule.Due(report,tick)' in c,
 'cached WAL counters no disk operations on heartbeat':'durableQueue_->GetStats()' in health and 'std::filesystem' not in health and 'GetDiskFreeSpace' not in health,
 'sample actor once per minute, filesystem space before acquiring mutex':q.index('const auto sp=std::filesystem::space(dir_,ec);',q.index('void SampleDisk()'))<q.index('std::lock_guard<std::mutex> lock(mu_);',q.index('void SampleDisk()')) and 'SampleDisk();' in q and 'cv_.wait_until(lock,nextDiskSample_' in q,
 'free-space guard unchanged and measured actual WAL drive':'DiskReserve(static_cast<uint64_t>(sp.capacity))' in q and 'bytes_+n<=opt_.maxBytes-kSegmentBytes' in q and 'sp.available-reserve' in q,
 'optional telemetry accepts empty heartbeat, invalid payload ignored, ACK unchanged':'payload.empty()||(allowReport&&publishedHealth_.Accept' in observe and 'ObserveHeartbeat(payload,true)' in s and 'MsgType::HEARTBEAT_ACK, nullptr, 0' in s and 'CancelSession' not in observe and 'SendError' not in observe,
 'server receives and publishes only per authenticated session':'if (!DoHandshake())' in s and 'publishedHealth_.connected=true' in s and 'std::lock_guard<std::mutex> lock(progressMu_)' in observe and 'publishedHealth_' in sh,
 'actual server clock and server RX activity, not client clock':'heartbeatWallSeconds=client_health::WallSeconds()' in observe and 'sessionActivity_.RxAge(now)' in sh and 'health.uptimeSeconds=client_health::Elapsed' in sh,
 'reconnect attempts reset each Start and capture first cause':'uint64_t reconnectAttempts=0;bool attempted=false' in c and 'connectionFailure_.compare_exchange_strong' in c and 'NoteConnectionFailure(ReconnectReason::HeartbeatTimeout)' in c and 'ReconnectReason::HostKeyBusy' in c and 'ReconnectReason::Reconcile' in c,
 'no change to transfer/commit/lease or heartbeat timeout':'sourceLease_.Release()' in s and 'AckCommittedThrough' in c and 'kHeartbeatTimeoutMs  = 60000' in w,
 'per-host isolation, offline last-known, fresh session replaces old values':'entry.health = entry.online ? client_health::Snapshot{} : item.health;' in p and 'OFF (last)' in h and 'Level::Stale' in h,
 'all seven requested metrics plus count/disk reserve/age, summary and visible warning':'OnClientHealthDraw' in u and all(x in u for x in ('WAL % (bytes / count)','WAL MiB (used / cap)','Disk free / reserve (GiB)','Reconnect attempts','Last reconnect reason','Last HB (Server local)','Connection uptime','RX age / Report age','Health: W %llu / C %llu / Stale %llu','RGB(255,220,220)','RGB(255,236,160)')),
 'no popup, data write or forced disconnect in telemetry observer':'MessageBox' not in observe and 'FileIo' not in observe and 'CreateFile' not in observe and 'CancelSession' not in observe,
 'native tests registered in existing test source':'v8633_loopback_health_reconnect_two_sources' in r('Tests/test_loopback.cpp') and 'v8633_loopback_legacy_empty_heartbeat_and_invalid_optional_payload' in r('Tests/test_loopback.cpp') and 'test_loopback.cpp' in r('Tests/Tests.vcxproj'),
}
for name,ok in checks.items():
 if not ok:raise AssertionError(name)
 print('PASS',name)
for f in root.rglob('*.vcxproj*'):ET.parse(f)
print('PASS Visual Studio project XML (not native build)')
