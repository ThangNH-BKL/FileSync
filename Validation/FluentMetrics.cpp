// Standalone test. Build from the repository root using the VS x64 prompt.
// cl /nologo /std:c++17 /EHsc /ICommon /IFileServer Validation\FluentMetrics.cpp
#include "DashboardRate.h"
#include <iostream>
#include <stdexcept>

int main() {
    using fsyn::TransferProgress;
    fsyn::dashboard::Estimate display;
    TransferProgress p{};
    auto check=[&](uint64_t ms, bool show, unsigned want, const char* name) {
        const auto before=p;
        const auto got=display.Update(ms,show,p);
        if (got!=want || p!=before) {
            std::cerr<<"FAIL "<<name<<": got "<<got<<", expected "<<want<<"\n";
            throw std::runtime_error("incorrect ETA or source counters modified");
        }
        std::cout<<"PASS "<<name<<"\n";
    };
    check(1000,true,0,"idle");
    p.active=2; p.pending=98;
    check(2000,true,0,"no sample yet");
    p.completed=3; p.pending=95;
    check(4000,true,0,"short sample hidden");
    p.completed=6; p.pending=92;
    check(5000,true,47,"live 2 files per second, incl. active");
    p.skipped=6; p.pending=86;
    check(8000,true,44,"skip consumes queue without inflating completed");
    p.completed=0; p.skipped=0;
    check(8100,true,0,"session reset");
    p.completed=3;
    check(11100,true,88,"fresh sample");
    check(26100,true,0,"stale sample expires");
    p.completed=30;
    check(29200,false,0,"stop or recount");
    check(30000,true,0,"restart");
    p.pending=0; p.completed+=30;
    check(33000,true,1,"small remaining fraction rounds up");
    p.active=0;
    check(34000,true,0,"drained queue");
    p.active=1; p.pending=10000000;
    check(35000,true,0,"large queue warmup");
    ++p.completed;
    check(38000,true,0,"avoid overflowing two digit hours");
    check(1,true,0,"clock reset");
}
