#pragma once
// V8.6.33: optional fixed-size Client -> Server HEARTBEAT payload on v13.
// Pure observational data; no storage paths, commands or sync decisions.
#include <array>
#include <cstdint>
#include <cstddef>
#include <string>
#include <chrono>
#include <limits>

namespace fsyn { namespace client_health {
constexpr size_t kWireBytes=64;
constexpr uint64_t kReportIntervalMs=60000,kChangeIntervalMs=5000,kStaleMs=180000;
constexpr uint64_t kMaxCapacity=1ull<<50; // safe percentage arithmetic
constexpr uint8_t kWalEnabled=1,kWalHealthy=2,kWalPressure=4,kReconcile=8,kDiskKnown=16,kKnownFlags=31;
enum class ReconnectReason : uint8_t {
    None=0, ConnectTimeout, ConnectError, HandshakeRejected, HostKeyBusy,
    HeartbeatTimeout, HeartbeatSend, PeerClosed, ReceiveError,
    SnapshotError, Reconcile, TransferOrProtocol, WorkerException, AckReceiveError
};
inline const char* ReasonLabel(ReconnectReason r) {
    switch(r){
        case ReconnectReason::None:return "None";
        case ReconnectReason::ConnectTimeout:return "Connect timeout";
        case ReconnectReason::ConnectError:return "TCP connect error";
        case ReconnectReason::HandshakeRejected:return "Handshake rejected/failed";
        case ReconnectReason::HostKeyBusy:return "HostKey busy";
        case ReconnectReason::HeartbeatTimeout:return "Heartbeat timeout";
        case ReconnectReason::HeartbeatSend:return "Heartbeat send error";
        case ReconnectReason::PeerClosed:return "Peer closed";
        case ReconnectReason::ReceiveError:return "TCP receive error";
        case ReconnectReason::SnapshotError:return "Snapshot error";
        case ReconnectReason::Reconcile:return "Controlled reconciliation";
        case ReconnectReason::TransferOrProtocol:return "Transfer/protocol cancelled";
        case ReconnectReason::WorkerException:return "Worker exception";
        case ReconnectReason::AckReceiveError:return "Transfer ACK receive error";
    }
    return "Unknown";
}
struct Report {
    uint8_t flags=0;
    ReconnectReason reason=ReconnectReason::None;
    uint64_t walBytes=0,walLimit=0,pending=0,pendingLimit=0,diskFree=0,diskReserve=0,reconnectAttempts=0;
};
inline bool Valid(const Report& r){
    if((r.flags&~kKnownFlags)!=0 || static_cast<unsigned>(r.reason)>static_cast<unsigned>(ReconnectReason::AckReceiveError))return false;
    if(!r.reconnectAttempts && r.reason!=ReconnectReason::None)return false;
    if(r.reconnectAttempts && r.reason==ReconnectReason::None)return false;
    if(!(r.flags&kWalEnabled))return !r.flags&&!r.walBytes&&!r.walLimit&&!r.pending&&!r.pendingLimit&&!r.diskFree&&!r.diskReserve;
    if(!r.walLimit||r.walLimit>kMaxCapacity||!r.pendingLimit||r.pendingLimit>kMaxCapacity)return false;
    if(!(r.flags&kDiskKnown))return !r.diskFree&&!r.diskReserve;
    return r.diskReserve>0;
}
using Wire=std::array<uint8_t,kWireBytes>;
inline bool Encode(const Report& r,Wire& out){
    if(!Valid(r))return false;
    out={};out[0]='C';out[1]='H';out[2]='3';out[3]='3';out[4]=r.flags;out[5]=static_cast<uint8_t>(r.reason);
    const uint64_t values[]={r.walBytes,r.walLimit,r.pending,r.pendingLimit,r.diskFree,r.diskReserve,r.reconnectAttempts};
    size_t pos=8;for(auto v:values)for(unsigned i=0;i<8;++i)out[pos++]=static_cast<uint8_t>(v>>(i*8));
    return true;
}
inline bool Decode(const uint8_t* p,size_t n,Report& out){
    if(!p||n!=kWireBytes||p[0]!='C'||p[1]!='H'||p[2]!='3'||p[3]!='3'||p[6]||p[7])return false;
    Report r;r.flags=p[4];r.reason=static_cast<ReconnectReason>(p[5]);
    uint64_t* values[]={&r.walBytes,&r.walLimit,&r.pending,&r.pendingLimit,&r.diskFree,&r.diskReserve,&r.reconnectAttempts};
    size_t pos=8;for(auto* v:values)for(unsigned i=0;i<8;++i)*v|=static_cast<uint64_t>(p[pos++])<<(i*8);
    if(!Valid(r))return false;
    out=r;return true;
}
inline unsigned Percent(uint64_t used,uint64_t limit){
    if(!limit||limit>kMaxCapacity)return 0;
    return used>=limit?100u:static_cast<unsigned>(used*100/limit);
}
enum class Level {Unknown,Disabled,Ok,Warning,Critical,Stale,Offline};
inline Level Classify(const Report& r){
    if(!(r.flags&kWalEnabled))return Level::Disabled;
    const unsigned b=Percent(r.walBytes,r.walLimit),n=Percent(r.pending,r.pendingLimit);
    const bool diskKnown=(r.flags&kDiskKnown)!=0;
    if(!(r.flags&kWalHealthy)||(r.flags&kWalPressure)||b>=90||n>=90||
       (diskKnown&&r.diskFree<=r.diskReserve))return Level::Critical;
    if((r.flags&kReconcile)||b>=70||n>=70||
       (diskKnown&&r.diskFree-r.diskReserve<r.diskReserve))return Level::Warning;
    return diskKnown?Level::Ok:Level::Unknown;
}
inline uint64_t Elapsed(uint64_t now,uint64_t then){return now>=then?now-then:0;}
inline uint64_t NowMs(){return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
inline uint64_t WallSeconds(){const auto t=std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();return t>0?static_cast<uint64_t>(t):0;}
class Schedule {
public:
    bool Due(const Report& r,uint64_t now)const{
        if(!sent_)return true;
        const auto age=Elapsed(now,last_);
        return age>=kReportIntervalMs||(age>=kChangeIntervalMs&&(Classify(r)!=level_||r.flags!=flags_));
    }
    void Sent(const Report& r,uint64_t now){sent_=true;last_=now;flags_=r.flags;level_=Classify(r);}
private:
    bool sent_=false;uint64_t last_=0;uint8_t flags_=0;Level level_=Level::Unknown;
};
// Server-owned observation, copied under the existing progress lock.
// Never compare absolute client and server clocks.
struct Snapshot {
    Report report{};bool known=false,connected=false;
    uint64_t receivedMs=0,connectedMs=0,heartbeatWallSeconds=0,rxAgeSeconds=0,uptimeSeconds=0;
    bool Accept(const uint8_t* p,size_t n,uint64_t now){
        Report candidate;if(!Decode(p,n,candidate))return false;
        report=candidate;known=true;receivedMs=now;return true;
    }
    Level Status(bool online,uint64_t now)const{
        if(!online)return Level::Offline;
        if(!known)return Level::Unknown;
        if(Elapsed(now,receivedMs)>=kStaleMs)return Level::Stale;
        return Classify(report);
    }
    std::string StatusLabel(bool online,uint64_t now)const{
        switch(Status(online,now)){
            case Level::Offline:return known?"OFF (last)":"OFF";
            case Level::Stale:return "STALE";
            case Level::Disabled:return "WAL OFF";
            case Level::Critical:return "CRITICAL";
            case Level::Warning:return "WARNING";
            case Level::Ok:return "OK";
            default:return known?"DISK ?":connected&&Elapsed(now,connectedMs)>=kStaleMs?"NO REPORT":"WAIT REPORT";
        }
    }
    std::string Usage()const{
        if(!known||!(report.flags&kWalEnabled))return "--";
        return std::to_string(Percent(report.walBytes,report.walLimit))+"% / "+std::to_string(Percent(report.pending,report.pendingLimit))+"%";
    }
    static std::string Units(uint64_t bytes,uint64_t unit){
        // Calculate one fractional digit without overflowing uint64_t.
        return std::to_string(bytes/unit)+"."+std::to_string((bytes%unit)*10/unit);
    }
    std::string WalSize()const{return known&&(report.flags&kWalEnabled)?Units(report.walBytes,1048576)+" / "+Units(report.walLimit,1048576):"--";}
    std::string WalPending()const{return known&&(report.flags&kWalEnabled)?std::to_string(report.pending)+" / "+std::to_string(report.pendingLimit):"--";}
    std::string DiskFree()const{return known&&(report.flags&kDiskKnown)?Units(report.diskFree,1073741824)+" / "+Units(report.diskReserve,1073741824):"--";}
    std::string Attempts()const{return known?std::to_string(report.reconnectAttempts):"--";}
    std::string Reason()const{return known?ReasonLabel(report.reason):"--";}
    std::string ReportAge(uint64_t now)const{return known?std::to_string(Elapsed(now,receivedMs)/5000*5)+"s":"--";}
    static std::string Duration(uint64_t s){return std::to_string(s/86400)+"d "+std::to_string(s/3600%24)+"h "+std::to_string(s/60%60)+"m "+std::to_string(s%60)+"s";}
};
}} // namespace fsyn::client_health
