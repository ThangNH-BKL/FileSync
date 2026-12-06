#pragma once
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
struct HashResult { bool available=false; std::array<uint8_t,32> sha{}; };
inline bool Fits(size_t count,uint64_t bytes,size_t wireBytes,uint64_t next,size_t pathBytes){
    return count<kMaxFiles && next<=kMaxFileBytes && bytes<=kMaxBatchBytes-next &&
        pathBytes<=1024 && wireBytes<=kMaxRequestBytes-(pathBytes+60);
}
inline std::vector<uint8_t> Encode(const std::vector<HashResult>& items){
    if(items.empty()||items.size()>kMaxFiles)return {};
    std::vector<uint8_t> out;out.reserve(items.size()*kHashRecordBytes);
    for(const auto& e:items){out.push_back(e.available?1:0);
        if(e.available)out.insert(out.end(),e.sha.begin(),e.sha.end());
        else out.insert(out.end(),32,0);}
    return out;
}
inline bool Decode(const std::vector<uint8_t>& wire,size_t count,std::vector<HashResult>& out){
    out.clear();if(!count||count>kMaxFiles||wire.size()!=count*kHashRecordBytes)return false;
    for(size_t i=0;i<count;++i){const auto pos=i*kHashRecordBytes;
        if(wire[pos]>1){out.clear();return false;}
        HashResult r;r.available=wire[pos]==1;
        for(size_t j=0;j<32;++j){r.sha[j]=wire[pos+1+j];if(!r.available&&r.sha[j]){out.clear();return false;}}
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
