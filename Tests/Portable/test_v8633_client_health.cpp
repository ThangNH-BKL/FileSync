#include "../../Common/ClientHealth.h"
#include "../../Common/ClientPresence.h"
#include "../../Common/SegmentedEventLog.h"
#include "../../Common/SessionActivity.h"
#include <cassert>
#include <iostream>
#include <thread>
#include <filesystem>
#include <vector>
#include <atomic>
using namespace fsyn;
using namespace fsyn::client_health;
using namespace std::chrono;
namespace fs=std::filesystem;
static Report Normal(){Report r;r.flags=kWalEnabled|kWalHealthy|kDiskKnown;r.walLimit=1024ull*1024*1024;r.pendingLimit=1000000;r.diskFree=20ull*1024*1024*1024;r.diskReserve=2ull*1024*1024*1024;return r;}
static void Codec(){
    auto r=Normal();r.walBytes=0x01020304;r.pending=123456;r.reconnectAttempts=UINT64_MAX;r.reason=ReconnectReason::HostKeyBusy;
    Wire wire{};assert(Encode(r,wire));assert(wire.size()==64&&wire[0]=='C'&&wire[3]=='3'&&wire[8]==4&&wire[9]==3&&wire[10]==2&&wire[11]==1);
    Report t;assert(Decode(wire.data(),wire.size(),t));assert(t.flags==r.flags&&t.reason==r.reason&&t.reconnectAttempts==r.reconnectAttempts&&t.walBytes==r.walBytes&&t.walLimit==r.walLimit&&t.pending==r.pending&&t.pendingLimit==r.pendingLimit&&t.diskFree==r.diskFree&&t.diskReserve==r.diskReserve);
    for(size_t n=0;n<wire.size();++n)assert(!Decode(wire.data(),n,t));
    assert(!Decode(nullptr,64,t));assert(!Decode(wire.data(),65,t));
    auto bad=wire;bad[0]='X';assert(!Decode(bad.data(),bad.size(),t));bad=wire;bad[4]|=128;assert(!Decode(bad.data(),bad.size(),t));bad=wire;bad[5]=255;assert(!Decode(bad.data(),bad.size(),t));bad=wire;bad[6]=1;assert(!Decode(bad.data(),bad.size(),t));
    bad=wire;for(size_t i=16;i<24;++i)bad[i]=0;assert(!Decode(bad.data(),bad.size(),t));
    Report disabled;assert(Encode(disabled,wire)&&Decode(wire.data(),wire.size(),t));assert(Classify(t)==Level::Disabled);
    disabled.diskFree=1;assert(!Encode(disabled,wire));r=Normal();r.reconnectAttempts=1;assert(!Encode(r,wire));r.reconnectAttempts=0;r.reason=ReconnectReason::HeartbeatTimeout;assert(!Encode(r,wire));
    r=Normal();r.flags&=static_cast<uint8_t>(~kDiskKnown);assert(!Encode(r,wire));r.diskFree=0;r.diskReserve=0;assert(Encode(r,wire)&&Classify(r)==Level::Unknown);
    std::cout<<"PASS CH33 fixed-size endian codec, truncation/oversize, invalid flags/reason/reserved/limits, disabled and unknown\n";
}
static void Severity(){
    auto r=Normal();assert(Classify(r)==Level::Ok);r.walLimit=1000;
    r.walBytes=699;assert(Classify(r)==Level::Ok);r.walBytes=700;assert(Classify(r)==Level::Warning);r.walBytes=899;assert(Classify(r)==Level::Warning);r.walBytes=900;assert(Classify(r)==Level::Critical);r.walBytes=UINT64_MAX;assert(Percent(r.walBytes,r.walLimit)==100&&Classify(r)==Level::Critical);
    r=Normal();r.pending=699999;assert(Classify(r)==Level::Ok);r.pending=700000;assert(Classify(r)==Level::Warning);r.pending=899999;assert(Classify(r)==Level::Warning);r.pending=900000;assert(Classify(r)==Level::Critical);
    r=Normal();r.diskFree=r.diskReserve*2;assert(Classify(r)==Level::Ok);--r.diskFree;assert(Classify(r)==Level::Warning);r.diskFree=r.diskReserve;assert(Classify(r)==Level::Critical);r.diskFree=0;assert(Classify(r)==Level::Critical);
    r=Normal();r.flags|=kReconcile;assert(Classify(r)==Level::Warning);r.flags|=kWalPressure;assert(Classify(r)==Level::Critical);r=Normal();r.flags&=static_cast<uint8_t>(~kWalHealthy);assert(Classify(r)==Level::Critical);
    r=Normal();r.flags&=static_cast<uint8_t>(~kDiskKnown);r.diskFree=r.diskReserve=0;assert(Classify(r)==Level::Unknown);r.pending=900000;assert(Classify(r)==Level::Critical);
    assert(Percent(0,0)==0&&Percent(UINT64_MAX,UINT64_MAX)==0&&Percent(kMaxCapacity-1,kMaxCapacity)==99);
    assert(Snapshot::Units(UINT64_MAX,1048576)=="17592186044415.9");
    std::cout<<"PASS 69/70/89/90 percent byte/count boundaries, disk reserve, actual pressure, recovery, overflow safety\n";
}
static void Cadence(){
    auto r=Normal();Schedule s;assert(s.Due(r,100));s.Sent(r,100);assert(!s.Due(r,1000));assert(!s.Due(r,60099));assert(s.Due(r,60100));
    r.pending=700000;assert(!s.Due(r,5099));assert(s.Due(r,5100));s.Sent(r,5100);r.pending=900000;assert(!s.Due(r,10099));assert(s.Due(r,10100));s.Sent(r,10100);r=Normal();assert(s.Due(r,15100));s.Sent(r,15100);
    assert(!s.Due(r,15000));
    unsigned reports=0;Schedule steady;SessionActivity activity(1);for(uint64_t ms=1;ms<=3600001;ms+=5000){activity.Received(ms);activity.Sent(ms);if(steady.Due(r,ms)){++reports;steady.Sent(r,ms);}assert(!activity.ReceiveIdleExpired(ms,60000));}
    assert(reports==61);assert(activity.ReceiveIdleExpired(3660001,60000));
    std::cout<<"PASS immediate, periodic 60s, rate-limited 5s changes, one hour active data, true RX timeout\n";
}
static void Presence(){
    ClientPresence p;std::vector<ClientConnectionInfo> live;
    for(unsigned i=0;i<300;++i){ClientConnectionInfo h;h.ip="192.168.0.1";h.hostKey=h.ip+"\\src_"+std::to_string(i);h.watchRoot="D:\\Model"+std::to_string(i);auto r=Normal();r.pending=i*1000;r.reconnectAttempts=i;if(i)r.reason=ReconnectReason::PeerClosed;Wire w;assert(Encode(r,w));assert(h.health.Accept(w.data(),w.size(),1000));h.health.connected=true;h.health.connectedMs=500;h.health.heartbeatWallSeconds=123456;live.push_back(h);}
    p.ReconcileDetailed(live);assert(p.Entries().size()==300);for(unsigned i=0;i<300;++i)assert(p.Entries()[i].health.report.pending==i*1000&&p.Entries()[i].health.report.reconnectAttempts==i);
    auto& h=p.Entries()[0].health;assert(h.Status(true,180999)==Level::Ok&&h.Status(true,181000)==Level::Stale);
    assert(h.WalSize()=="0.0 / 1024.0"&&h.DiskFree()=="20.0 / 2.0");
    p.ReconcileDetailed({});assert(p.Entries()[0].health.StatusLabel(false,200000)=="OFF (last)"&&p.Entries()[299].health.report.pending==299000);
    auto newSession=live[299];newSession.health={};newSession.health.connected=true;newSession.health.connectedMs=200000;p.ReconcileDetailed({newSession});const auto& current=p.Entries()[299];assert(current.online&&!current.health.known&&current.health.Usage()=="--"&&current.health.StatusLabel(true,200000)=="WAIT REPORT"&&current.health.StatusLabel(true,380000)=="NO REPORT");
    p.ReconcileDetailed({live[0],live[0]});assert(p.Entries()[0].online&&!p.Entries()[0].health.known);p.ReconcileDetailed({live[0]});assert(p.Entries()[0].health.known);
    Snapshot sn=live[0].health;Wire bad{};assert(!sn.Accept(bad.data(),bad.size(),2000));assert(sn.known&&sn.receivedMs==1000&&sn.report.pending==0);
    p.SortForDisplay([](const auto&){return false;});assert(p.Forget(live[299].hostKey,live[299].ip));assert(p.Entries().size()==299);
    std::cout<<"PASS 300 HostKeys, no mixed sessions, stale/offline/last-known, legacy client and invalid report isolation\n";
}
static void DiskCache(){
    const auto dir=fs::temp_directory_path()/("fsync_health_"+std::to_string(steady_clock::now().time_since_epoch().count()));assert(fs::create_directory(dir));
    {SegmentedEventLog q(dir/"events.wal");assert(q.Open());const auto deadline=steady_clock::now()+seconds(5);auto s=q.GetStats();while(!s.diskKnown&&steady_clock::now()<deadline){std::this_thread::sleep_for(milliseconds(10));s=q.GetStats();}assert(s.diskKnown);auto space=fs::space(dir);const auto reserve=(std::max)(512ull*1024*1024,(std::min)(2ull*1024*1024*1024,static_cast<unsigned long long>(space.capacity/20)));assert(s.diskReserve==reserve&&s.diskFree<=space.capacity);const auto cached=s.diskFree;for(int i=0;i<10000;++i){s=q.GetStats();assert(s.diskKnown&&s.diskFree==cached);}q.Stop();}
    fs::remove_all(dir);std::cout<<"PASS background WAL volume sample and 10000 cached status reads\n";
}
int main(){Codec();Severity();Cadence();Presence();DiskCache();}
