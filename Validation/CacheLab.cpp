#include "Fixtures.h"
#include <memory>
#include <random>
#include <numeric>
// Isolate the page cache from background memory use by the test compiler.
static BOOL ample(LPMEMORYSTATUSEX out){
    out->dwMemoryLoad=40;out->ullAvailPhys=4ull*1024*1024*1024;return TRUE;
}
#define GlobalMemoryStatusEx ample
#include "DistinctProgress.h"
#undef GlobalMemoryStatusEx
int main(){
    auto base=fs::temp_directory_path()/("cache-test-"+std::to_string(GetTickCount64()));
    if(!fs::create_directory(base))return 1;
    auto measure=[&](size_t cap){
        DistinctProgress t(cap);t.Open(base/"test");
        std::string id(40,'a');
        auto name=[](int j){return "Data/Archive/LongFolderName/2026/Region/"+std::to_string(j)+".log";};
        std::vector<int> keys(60000);std::iota(keys.begin(),keys.end(),0);
        for(int k:keys)t.Discover(name(k),id);
        for(int k:keys)t.VerifiedAt(name(k),id,t.Ticket(),true);
        std::mt19937 rng(2026);std::shuffle(keys.begin(),keys.end(),rng);
        for(int i=0;i<3000;i++)t.Dirty(name(keys[i]),id);
        for(int i=0;i<3000;i++)t.VerifiedAt(name(keys[i]),id,t.Ticket(),true);
        if(!t.Healthy()||t.Snapshot(true).copied!=60000||t.Snapshot(true).total!=60000)throw std::runtime_error("counts");
        std::printf("PASS cap=%zu extra pages, writes=%llu reads=%llu, 60000/60000\n",cap,t.PageWrites(),t.PageReads());
        return t.PageWrites();
    };
    auto baseline=measure(0),adaptive=measure(768);
    return baseline>adaptive?0:2;
}
