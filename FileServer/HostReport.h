#pragma once
#include "ClientCsvExport.h"
#include "ClientConnectionInfo.h"
#include <array>
#include <vector>
#include <limits>
#include <stdexcept>
#include <algorithm>
#include <string_view>

namespace fsyn::host_report {
inline constexpr std::array<const char*,16> Headers{
    "IP","CLIENT FOLDER","NOTE","STATUS","TOTAL / COPIED","PENDING / DEFERRED / OLDEST / RETRY",
    "HEALTH","WAL % (BYTES / COUNT)","WAL MIB (USED / CAP)","WAL PENDING / CAP",
    "DISK FREE / RESERVE (GIB)","RECONNECT ATTEMPTS","LAST RECONNECT REASON",
    "LAST HB (SERVER LOCAL)","CONNECTION UPTIME","RX AGE / REPORT AGE"};
struct Row {
    std::array<std::string,Headers.size()> cells;
    HostRowState state=HostRowState::Offline;
    bool alternate=false;
    unsigned groupStart=0;
};
inline std::string Number(uint64_t n) {
    auto v=std::to_string(n);
    for(size_t i=v.size();i>3;i-=3) v.insert(i-3,",");
    return v;
}
inline std::string Files(const HostFileProgress& f){
    return f.known ? Number(f.total)+(f.partial?"+ / ":" / ")+Number(f.copied) : "-- / --";
}
struct Counts {
    uint64_t copied=0,total=0;
    bool incomplete=false,overflow=false;
    size_t unknownOffline=0;
    void Add(const HostFileProgress& f,bool online=true){
        // An offline source contributes only verified work, never its unsent backlog.
        if(!online){
            if(!f.known){++unknownOffline;return;}
            if(!f.copied)return;
            if(f.copied>f.total||f.copied>(std::numeric_limits<uint64_t>::max)()-total){overflow=true;return;}
            copied+=f.copied;total+=f.copied;return;
        }
        if(!f.known){incomplete=true;return;}
        incomplete|=f.partial;
        if(f.copied>f.total || f.total>(std::numeric_limits<uint64_t>::max)()-total){overflow=true;return;}
        copied+=f.copied; total+=f.total;
    }
    unsigned Scale(unsigned n)const{
        return !overflow&&total?static_cast<unsigned>(static_cast<long double>(copied)*n/total):0;
    }
};
inline const char* Icon(HostRowState state){
    switch(state){
    case HostRowState::Syncing:return u8"🟡 ";
    case HostRowState::Done:return u8"🟢 ";
    case HostRowState::Error:return u8"🔴 ";
    case HostRowState::Paused:return u8"🟠 ";
    default:return u8"⚫ ";
    }
}
inline std::string Csv(const std::vector<Row>& rows){
    std::string out="\xef\xbb\xbf";
    const auto append=[&](const auto& cells){
        for(size_t j=0;j<Headers.size();++j){
            if(j)out+=',';
            std::string_view v=cells[j];
            // Literal server placeholders are safe and should match the screen.
            if(v=="--"||v=="-- / --"||(j==15&&v.substr(0,5)=="-- / ")){
                out+='"';out+=v;out+='"';
            }else client_csv::AppendText(out,v);
        }
        out+="\r\n";
    };
    append(Headers);
    for(const auto& row:rows){
        auto cells=row.cells;
        cells[3]=Icon(row.state)+cells[3];
        append(cells);
    }
    return out;
}
} // namespace fsyn::host_report
