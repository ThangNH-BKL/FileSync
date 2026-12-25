#include "GlobalTransferControl.h"
#include "DiskSensor.h"
#include <cstdio>
#include <stdexcept>
#include <vector>
#include <filesystem>
using namespace fsyn;
static void check(bool x,const char* s){if(!x)throw std::runtime_error(s);}
int main(){
    std::setvbuf(stdout,nullptr,_IONBF,0);
    try{
        using namespace disk;
        Sample s{20,30,40,1,1,0.1,35,50,0};
        GlobalTransferControl c(12,4*MiB,64*MiB,true,40*MiB,L"",true);
        int owners[100]{};
        for(unsigned i=0;i<100;i++)check(c.TryEnter(&owners[i])==(i<2),"wrong initial limit");
        for(int i=0;i<4;i++)c.SampleDisk(s,9);
        check(c.Limit()==2,"premature raise");
        for(int i=0;i<55;i++){c.SampleDisk(s,9);c.UpdateAdaptive(.01,80*MiB);}
        check(c.Limit()==12&&c.BytesPerSecond()==40*MiB,"bounded boost");
        for(int i=2;i<12;i++)check(c.TryEnter(&owners[i]),"fill slots");
        std::puts("PASS 100 queued sessions, increase after 5 cool samples, configured network and active ceilings");
        Sample high=s;high.busy=88;
        c.SampleDisk(high,10);check(c.Limit()==12,"one spike should not cut file slots");
        c.SampleDisk(high,10);check(c.Limit()==8,"two high samples");
        high.busy=99;c.SampleDisk(high,10);c.UpdateAdaptive(0);c.TickVerification();
        check(c.Active()==12&&c.Limit()==1&&c.VerificationLimit()==1&&c.BytesPerSecond()<40*MiB&&
            c.SweepPause()==200,"saturation response");
        for(int i=0;i<12;i++){
            check(!c.TryEnter(&owners[12]),"early admission");c.Leave(&owners[i]);
        }
        c.Cancel(&owners[15]);
        for(int i=12;i<100;i++){
            if(i==15)continue;
            if(i<99)check(!c.TryEnter(&owners[99]),"queue jumping");
            check(c.TryEnter(&owners[i]),"FIFO");c.Leave(&owners[i]);
        }
        check(!c.Active(),"leaked transfers");
        std::puts("PASS emergency backoff, in-flight work preserved, FIFO with cancellation, verification and retention yield");
        for(int i=0;i<9;i++)c.SampleDisk(s,1);
        check(c.Limit()==1,"premature recovery");
        for(int i=0;i<15;i++)c.SampleDisk(s,1);
        check(c.Limit()>1,"did not recover");
        c.SampleDisk({},1);c.UpdateAdaptive(.01);
        check(c.Status().mode==Mode::Learning&&c.Limit()<=2&&c.BytesPerSecond()<=10*MiB,"missing samples");
        c.ObserveStageFlush(120000);c.SampleDisk(s,1);
        check(c.Limit()==1&&c.Status().mode==Mode::Protect,"peak flush ignored");
        for(int i=0;i<4;i++){
            auto bad=s;if(i==0)bad.freePct=3;if(i==1)bad.cpu=98;if(i==2)bad.queue=9;if(i==3)bad.writeMs=70;
            c.SampleDisk(bad,1);check(c.Status().mode==Mode::Protect,"risk signal missed");
        }
        GlobalTransferControl legacy(12);
        legacy.SampleDisk(high,1);
        check(legacy.Limit()==12&&!legacy.DiskGate()&&legacy.Status().mode==Mode::Off,"disabled");
        std::puts("PASS cooldown, missing telemetry fallback, single slow flush, low RAM, CPU, queue, latency and OFF mode");
        Gate g;g.Set(3,Mode::Normal);std::atomic<int> live{0},completed{0},errors{0};
        std::vector<std::thread> readers;
        for(int i=0;i<100;i++)readers.emplace_back([&]{
            Scope worker(&g);
            for(int j=0;j<8;j++){
                Permit p(65536);
                if(++live>3)++errors;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));--live;++completed;
            }
        });
        for(auto& t:readers)t.join();
        check(!errors&&completed==800&&live==0,"I/O bound");
        std::puts("PASS 100 concurrent workers, 800 I/O admissions, peak at most three, no starvation");
        GlobalTransferControl one(1);
        check(one.TryEnter(&owners[0])&&!one.TryEnter(&owners[1]),"slot");
        std::thread leave([&]{Sleep(15);one.Leave(&owners[0]);});
        one.WaitForSlot(&owners[1]);leave.join();
        check(one.TryEnter(&owners[1]),"next ticket");one.Leave(&owners[1]);
        std::puts("PASS next file notified at release without waiting for network timeout");
        Sensor meter;meter.Init(std::filesystem::current_path().wstring());Sleep(1050);auto v=meter.Read();
        std::printf("Sample disk=%d busy=%.1f read=%.2f write=%.2f cpu=%.1f free=%.1f\n",
            v.physical,v.busy,v.read,v.write,v.cpu,v.freePct);
        check(v.Available(),"disk counters unavailable on test host");
        std::puts("PASS real local disk, CPU and available memory sample");
    }catch(const std::exception& e){std::fprintf(stderr,"FAIL %s\n",e.what());return 1;}
}
