#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
namespace fsyn::disk {
constexpr uint64_t MiB=1048576;
enum class Mode { Off, Learning, Normal, Boost, Limited, Protect };
inline const char* Label(Mode m){
    switch(m){
    case Mode::Off:return "OFF";case Mode::Learning:return "SAFE";
    case Mode::Boost:return "BOOST";case Mode::Limited:return "LIMITED";
    case Mode::Protect:return "PROTECT";default:return "NORMAL";
    }
}
struct Sample {
    double busy=-1,read=-1,write=-1,readMs=-1,writeMs=-1,queue=-1,cpu=-1,freePct=-1;
    int physical=-1;
    double Latency()const{return (std::max)(readMs,writeMs);}
    bool Available()const{return busy>=0&&busy<=100&&queue>=0&&Latency()>=0&&cpu>=0&&freePct>=0;}
};
struct Status {
    Sample sample;
    Mode mode=Mode::Off;
    unsigned active=0,slots=0,maxSlots=0,io=0;
    uint64_t rate=0,maxRate=0,flushUs=0;
    double received=0;
};
class Policy {
    const unsigned cap_,initial_;
    const double latency_,queue_;
    unsigned cool_=0,hot_=0,idle_=0,recovery_=0;
public:
    unsigned slots;
    Mode mode=Mode::Learning;
    Policy(unsigned cap,unsigned initial,double latency,double queue):
        cap_((std::max)(1u,cap)),initial_((std::min)(cap_,initial)),
        latency_(latency),queue_(queue),slots(initial_){}
    void Tick(const Sample& s,uint64_t peakUs,bool demand){
        if(recovery_)--recovery_;
        const bool danger=s.busy>=95||s.Latency()>=latency_*2||s.queue>=queue_*2||
            peakUs>=100000||s.cpu>=95||(s.freePct>=0&&s.freePct<5);
        const bool high=s.busy>=85||s.Latency()>=latency_||s.queue>=queue_||
            peakUs>=40000||s.cpu>=85||(s.freePct>=0&&s.freePct<10);
        if(!demand){if(++idle_>=5)slots=(std::min)(slots,initial_);}
        else idle_=0;
        if(high||danger){
            cool_=0;mode=danger?Mode::Protect:Mode::Limited;
            if(danger||++hot_>=2){
                slots=danger?1u:(std::max)(1u,slots*2/3);
                hot_=0;recovery_=10;
            }
            return;
        }
        hot_=0;
        if(!s.Available()){
            cool_=0;slots=(std::min)(slots,initial_);mode=Mode::Learning;return;
        }
        if(s.busy>=75||s.Latency()>=latency_*0.75||s.queue>=queue_*0.75){
            cool_=0;mode=Mode::Limited;return;
        }
        if(recovery_||!demand||s.busy>=60||s.Latency()>=latency_/2||s.queue>=queue_/2||
           s.cpu>=70||s.freePct<15||peakUs>=20000){
            cool_=0;mode=Mode::Normal;return;
        }
        mode=Mode::Boost;
        if(++cool_>=5){cool_=0;if(slots<cap_)++slots;}
    }
};
// FIFO for short local operations only. Do not hold a permit across network,
// retry sleeps or verification decisions. Moving the limit never revokes a permit.
class Gate {
    struct Waiter {
        std::condition_variable cv;
        Waiter* next=nullptr;
    };
    std::mutex mu_;
    Waiter* head_=nullptr;
    Waiter* tail_=nullptr;
    unsigned running_=0,limit_=1;
    uint64_t pressureBytes_=0;
    void WakeHead(){
        if(head_&&running_<limit_)head_->cv.notify_one();
    }
public:
    std::atomic<Mode> mode{Mode::Learning};
    void Set(unsigned n,Mode m){
        std::lock_guard<std::mutex> l(mu_);
        limit_=(std::max)(1u,n);mode.store(m);
        if(m!=Mode::Protect)pressureBytes_=0;
        WakeHead();
    }
    void Enter(uint32_t bytes){
        std::unique_lock<std::mutex> l(mu_);
        if(head_||running_>=limit_){
            // Stack node stays valid until unlinked under mu_. Only the next
            // request wakes up, including when hundreds of snapshots arrive.
            Waiter w;
            if(tail_)tail_->next=&w;else head_=&w;
            tail_=&w;
            w.cv.wait(l,[&]{return head_==&w&&running_<limit_;});
            head_=w.next;if(!head_)tail_=nullptr;
        }
        ++running_;WakeHead();
        if(mode.load()==Mode::Protect){
            // Single shared brake for local copies and reads, even if many
            // transfers started before the pressure spike. No network lock.
            pressureBytes_+=bytes;
            if(pressureBytes_>=MiB){
                pressureBytes_%=MiB;l.unlock();
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        }
    }
    void Leave(){
        std::lock_guard<std::mutex> l(mu_);
        --running_;WakeHead();
    }
};
struct Context {
    Gate* gate=nullptr;
    void* relay=nullptr;
    void (*yield)(void*,uint32_t)=nullptr;
};
inline thread_local Context current;
class Scope {
    Context saved_=current;
public:
    explicit Scope(Gate* gate){current={gate};}
    Scope(void* obj,void(*fn)(void*,uint32_t)){current={nullptr,obj,fn};}
    ~Scope(){current=saved_;}
};
class Permit {
    Gate* gate_;
public:
    explicit Permit(uint32_t bytes=0):gate_(current.gate){
        if(gate_)gate_->Enter(bytes);
        else if(current.yield) current.yield(current.relay,bytes);
    }
    Permit(const Permit&)=delete;
    ~Permit(){if(gate_)gate_->Leave();}
};
}
