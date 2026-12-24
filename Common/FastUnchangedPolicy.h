#pragma once
#include "SourceFileTimes.h"
// V8.6.24: bounded snapshot-only verification. Pure C++17 wire/budget rules.
#include <cstdint>
#include <cstddef>
#include <array>
#include <vector>
#include <string>
namespace fsyn { namespace fast_unchanged {
constexpr size_t kMaxFiles=500;
constexpr uint64_t kMaxFileBytes=32ull*1024*1024;
constexpr uint64_t kMaxBatchBytes=32ull*1024*1024;
constexpr size_t kMaxRequestBytes=64*1024;
constexpr size_t kHashRecordBytes=33;
// Per-session feedback: leave ample headroom for the 5 s/8 s hash budgets.
// Queueing for the disk is intentionally excluded from the measurements.
class BatchBudget {
    size_t files_=kMaxFiles;
    uint64_t bytes_=kMaxBatchBytes;
public:
    bool Full(size_t count,uint64_t bytes,uint64_t next,bool changedPending) const {
        // A single legal large file must always make forward progress.
        if(!count)return false;
        return count>=files_ || bytes+next>bytes_ ||
            (changedPending && (count>=64 || bytes+next>4ull*1024*1024));
    }
    void Observe(uint64_t remoteUs,uint64_t diskUs) {
        if(remoteUs>=2000000 || diskUs>=2500000){
            files_=files_>32?files_/2:16;
            bytes_=bytes_>2ull*1024*1024?bytes_/2:1024*1024;
        } else if(remoteUs<600000 && diskUs<750000) {
            files_=files_+32<kMaxFiles?files_+32:kMaxFiles;
            bytes_=bytes_+2*1024*1024<kMaxBatchBytes?bytes_+2*1024*1024:kMaxBatchBytes;
        }
    }
};
struct HashResult { bool available=false; std::array<uint8_t,32> sha{}; SourceFileTimes times{}; };
inline bool Fits(size_t count,uint64_t bytes,size_t wireBytes,uint64_t next,size_t pathBytes){
    return count<kMaxFiles && next<=kMaxFileBytes && bytes<=kMaxBatchBytes-next &&
        pathBytes<=1024 && wireBytes<=kMaxRequestBytes-(pathBytes+60);
}
inline std::vector<uint8_t> Encode(const std::vector<HashResult>& items,bool timed=false){
    if(items.empty()||items.size()>kMaxFiles)return {};
    std::vector<uint8_t> out;out.reserve(items.size()*(kHashRecordBytes+(timed?16:0)));
    for(const auto& e:items){out.push_back(e.available?1:0);
        if(e.available)out.insert(out.end(),e.sha.begin(),e.sha.end());
        else out.insert(out.end(),32,0);
        if(timed){
            if(e.available&&!e.times.Valid())return {};
            (e.available?e.times:SourceFileTimes{}).Append(out);
        }
    }
    return out;
}
inline bool Decode(const std::vector<uint8_t>& wire,size_t count,std::vector<HashResult>& out,bool timed=false){
    const auto stride=kHashRecordBytes+(timed?16:0);
    out.clear();if(!count||count>kMaxFiles||wire.size()!=count*stride)return false;
    for(size_t i=0;i<count;++i){const auto pos=i*stride;
        if(wire[pos]>1){out.clear();return false;}
        HashResult r;r.available=wire[pos]==1;
        for(size_t j=0;j<32;++j){r.sha[j]=wire[pos+1+j];if(!r.available&&r.sha[j]){out.clear();return false;}}
        if(timed){
            r.times=SourceFileTimes::Read(wire.data()+pos+kHashRecordBytes);
            if(r.available?!r.times.Valid():(r.times.created||r.times.written)){out.clear();return false;}
        }
        out.push_back(r);}
    return true;
}
inline bool ValidAck(const std::vector<uint8_t>& wire,size_t count){
    if(!count||count>kMaxFiles||wire.size()!=count)return false;
    for(auto b:wire)if(b>1)return false;
    return true;
}
inline bool SameDigest(const HashResult& a,const HashResult& b){return a.available&&b.available&&a.sha==b.sha;}
}} // namespace
