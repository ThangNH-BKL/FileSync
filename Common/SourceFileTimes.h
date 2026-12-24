#pragma once
#include <cstdint>
#include <vector>

namespace fsyn {
// Native UTC FILETIME ticks. Do not round-trip through Unix ns or local time.
struct SourceFileTimes {
    uint64_t created=0, written=0;
    bool Valid() const { return created && written && ((created|written)>>63)==0; }
    bool operator==(const SourceFileTimes& r)const{return created==r.created&&written==r.written;}
    void Append(std::vector<uint8_t>& out)const{
        for(auto t:{created,written})for(unsigned i=0;i<8;++i)out.push_back(uint8_t(t>>(8*i)));
    }
    static SourceFileTimes Read(const uint8_t* p){
        SourceFileTimes t;
        for(unsigned i=0;i<8;++i){
            t.created|=uint64_t(p[i])<<(8*i);
            t.written|=uint64_t(p[8+i])<<(8*i);
        }
        return t;
    }
    template<class FT> static uint64_t Value(const FT& ft){
        return (uint64_t(ft.dwHighDateTime)<<32)|ft.dwLowDateTime;
    }
};
}
