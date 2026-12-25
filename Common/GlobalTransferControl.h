#pragma once
// Shared among ServerEngine's ClientSessions: admission of active file
// transfers and receive-side TCP backpressure. No SQLite/protocol change.
// This is not an exact network-wire QoS guarantee; router shaping is required
// for a strict LAN cap. Control/heartbeat frames are never delayed here.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <deque>
#include <unordered_set>
#include <unordered_map>
#include <algorithm>
#include "PerfDiagnostics.h"
#include "AdaptiveServerPolicy.h"
#include "DiskBudget.h"
#include "AdaptiveVerification.h"
#include "VerificationLane.h"

namespace fsyn {
class GlobalTransferControl {
public:
    explicit GlobalTransferControl(unsigned activeLimit=12,uint64_t bytesPerSec=4ull*1024*1024,
                                   uint64_t spoolBudget=64ull*1024*1024*1024,
                                   bool adaptive=false,uint64_t maximum=10ull*1024*1024,
                                   const std::wstring& verificationRoot={},bool autoDisk=false)
        : limit_((std::max)(1u,activeLimit)),
          rate_(bytesPerSec),
          drive_(verificationRoot.empty()?AdaptiveVerification::Drive::Unknown:
              AdaptiveVerification::DetectDrive(verificationRoot)),
          auto_(autoDisk),cap_(limit_),maxRate_(adaptive?maximum:bytesPerSec),
          tuner_(cap_,drive_==AdaptiveVerification::Drive::NVMe?6u:drive_==AdaptiveVerification::Drive::SSD?4u:2u,
              drive_==AdaptiveVerification::Drive::NVMe?8.:drive_==AdaptiveVerification::Drive::SSD?12.:25.,
              drive_==AdaptiveVerification::Drive::NVMe?12.:drive_==AdaptiveVerification::Drive::SSD?6.:2.),
          diskPolicy_(drive_,verificationRoot),
          diskReads_(diskPolicy_.Limit()),spoolBudget_(spoolBudget),
          last_(std::chrono::steady_clock::now()),
          credit_(static_cast<double>(bytesPerSec)),
          adaptive_(adaptive), policy_(1024ull*1024,maximum,bytesPerSec) {
        if(adaptive_) rate_=policy_.Rate();
        if(auto_){limit_=tuner_.slots;gate_.Set(limit_,tuner_.mode);diskReads_.SetLimit(VerificationLimit());}
        status_.maxSlots=cap_;status_.maxRate=maxRate_;status_.io=limit_;
        status_.mode=auto_?tuner_.mode:disk::Mode::Off;
    }
    bool TryEnter() {
        std::lock_guard<std::mutex> lock(mu_);
        if(active_>=limit_) return false;
        ++active_;
        return true;
    }
    void Leave() {
        std::lock_guard<std::mutex> lock(mu_);
        if(active_>0) --active_;
        WakeHead();
    }
    // Diagnostic reports use at most one low-priority slot globally.
    // They never jump ahead of a queued normal file.
    bool TryEnterReport() {
        std::lock_guard<std::mutex> lock(mu_);
        if(reportActive_ || active_>=limit_ || !waiters_.empty())return false;
        reportActive_=true;++active_;return true;
    }
    void LeaveReport() {
        std::lock_guard<std::mutex> lock(mu_);
        if(reportActive_){reportActive_=false;if(active_>0)--active_;WakeHead();}
    }
    // FIFO fairness among sessions that have an eligible pending file.
    bool TryEnter(const void* session) {
        if(!session) return false;
        std::lock_guard<std::mutex> lock(mu_);
        if(owners_.count(session)) return true;
        if(!queued_.count(session)){
            queued_.emplace(session,nullptr);waiters_.push_back(session);
        }
        if(active_>=limit_ || waiters_.empty() || waiters_.front()!=session) return false;
        waiters_.pop_front(); queued_.erase(session);
        owners_.insert(session);
        ++active_;
        WakeHead();
        return true;
    }
    // Wait only until the next socket check. Wake exactly the next owner.
    bool WaitForSlot(const void* session) {
        std::unique_lock<std::mutex> lock(mu_);
        auto it=queued_.find(session);
        if(it==queued_.end())return false;
        if(!it->second)it->second=std::make_shared<std::condition_variable>();
        auto cv=it->second;
        cv->wait_for(lock,std::chrono::milliseconds(80),[&]{
            return !queued_.count(session)||(active_<limit_&&!waiters_.empty()&&waiters_.front()==session);
        });
        return true;
    }
    void Leave(const void* session) {
        std::lock_guard<std::mutex> lock(mu_);
        if(owners_.erase(session) && active_>0) --active_;
        WakeHead();
    }
    void Cancel(const void* session) {
        std::lock_guard<std::mutex> lock(mu_);
        if(owners_.erase(session) && active_>0) --active_;
        if(queued_.erase(session)) {
            auto it=std::find(waiters_.begin(),waiters_.end(),session);
            if(it!=waiters_.end()) waiters_.erase(it);
        }
        WakeHead();
    }
    // Probe credits cover remote work. Disk permits only cover local reads.
    bool TryEnterProbe(const void* s){return probes_.TryEnter(s);}
    void CancelProbe(const void* s){probes_.Cancel(s);}
    bool TryEnterVerification(const void* s){return diskReads_.TryEnter(s);}
    void CancelVerification(const void* s){diskReads_.Cancel(s);}
    bool WaitForVerification(const void* s,bool disk){
        return (disk?diskReads_:probes_).WaitIfQueued(s,std::chrono::milliseconds(50));
    }
    unsigned VerificationLimit()const{return verifiedLimit_.load()?verifiedLimit_.load():(auto_?(std::min)(Limit(),diskPolicy_.Limit()):diskPolicy_.Limit());}
    void ObserveVerification(uint64_t us,uint64_t bytes,size_t count){
        diskPolicy_.Observe(us,bytes,count);
    }
    void TickVerification(){
        diskPolicy_.Tick();
        auto n=diskPolicy_.Limit();
        if(auto_){
            auto m=gate_.mode.load();
            if(m==disk::Mode::Limited||m==disk::Mode::Protect)n=1;
            else n=(std::min)(n,Limit());
        }
        verifiedLimit_=n;
        diskReads_.SetLimit(n);
        probes_.SetLimit((std::max)(12u,n+4u));
    }
    // Conservative best-effort disk inventory budget shared across sessions.
    // Reserve BEFORE writing each snapshot frame; refund when spool is deleted.
    bool ReserveSpool(uint64_t n) {
        std::lock_guard<std::mutex> lock(mu_);
        if(n>spoolBudget_ || spoolUsed_>spoolBudget_-n) return false;
        spoolUsed_+=n;return true;
    }
    void ReleaseSpool(uint64_t n) {
        std::lock_guard<std::mutex> lock(mu_);
        spoolUsed_=spoolUsed_>=n?spoolUsed_-n:0;
    }
    uint64_t SpoolUsed() const {std::lock_guard<std::mutex> lock(mu_);return spoolUsed_;}
    unsigned Active() const {std::lock_guard<std::mutex> lock(mu_); return active_;}
    unsigned Limit() const {std::lock_guard<std::mutex> lock(mu_);return limit_;}
    bool AutoDisk()const{return auto_;}
    disk::Gate* DiskGate(){return auto_?&gate_:nullptr;}
    disk::Status Status()const{
        std::lock_guard<std::mutex> lock(mu_);
        auto s=status_;s.active=active_;s.slots=limit_;s.rate=rate_;return s;
    }
    unsigned SweepPause()const{
        if(!auto_)return 20;
        const auto mode=gate_.mode.load();
        if(mode==disk::Mode::Protect)return 200;
        if(mode==disk::Mode::Limited)return 80;
        return Active()?40:20;
    }
    void SampleDisk(const disk::Sample& s,double received){
        const auto peak=peakUs_.exchange(0);
        std::lock_guard<std::mutex> lock(mu_);
        status_.sample=s;status_.flushUs=peak;status_.received=received;
        if(!auto_)return;
        tuner_.Tick(s,peak,active_>0||!waiters_.empty()||received>0);
        limit_=tuner_.slots;
        status_.mode=tuner_.mode;
        status_.io=tuner_.mode==disk::Mode::Protect?1u:limit_;
        WakeHead();
        gate_.Set(status_.io,tuner_.mode);
    }
    uint64_t BytesPerSecond() const {std::lock_guard<std::mutex> g(mu_);return rate_;}
    bool Adaptive() const {return adaptive_;}
    bool VerificationBusy(){return diskReads_.Busy() || probes_.Busy();}
    bool SlowFlushRecently()const{return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()<slowUntil_.load(std::memory_order_relaxed);}
    void ObserveStageFlush(uint64_t elapsedUs) {
        if(elapsedUs>=40000)slowUntil_.store(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()+2000,std::memory_order_relaxed);
        auto peak=peakUs_.load();
        while(peak<elapsedUs&&!peakUs_.compare_exchange_weak(peak,elapsedUs)){}
        diskPolicy_.ObserveFlush(elapsedUs);
        stageFlushUs_.fetch_add(elapsedUs,std::memory_order_relaxed);
        stageFlushCount_.fetch_add(1,std::memory_order_relaxed);
    }
    // Called by ServerEngine's 1-second monitor thread, not by recv workers.
    void UpdateAdaptive(double otherFraction,uint64_t linkBudget=0) {
        if(!adaptive_) return;
        AdaptiveServerPolicy::Sample sample{};
        sample.externalFraction=otherFraction;
        sample.flushUs=stageFlushUs_.exchange(0,std::memory_order_relaxed);
        sample.flushCount=stageFlushCount_.exchange(0,std::memory_order_relaxed);
        std::lock_guard<std::mutex> lock(mu_);
        sample.activeTransfers=active_;
        if(auto_){
            using disk::Mode;
            sample.reduce=status_.mode==Mode::Protect||status_.sample.busy>=85||status_.flushUs>=40000;
            sample.hold=status_.mode!=Mode::Boost;
            sample.ceiling=linkBudget?linkBudget:10*disk::MiB;
            if(status_.mode==Mode::Learning)sample.ceiling=(std::min)(sample.ceiling,10*disk::MiB);
        }
        rate_=policy_.Step(sample);
        credit_=(std::min)(credit_,static_cast<double>(rate_));
    }
    uint64_t FlushCount() const {return stageFlushCount_.load(std::memory_order_relaxed);}
    uint64_t ReceivedBytes() const {return pacedBytes_.load(std::memory_order_relaxed);}
    uint64_t PaceWaitUs() const {return pacedWaitUs_.load(std::memory_order_relaxed);}
    // Call after receiving a data payload, before consuming the next data
    // frame. Deliberately reserves credit for all sessions from one bucket.
    bool PaceReceived(uint64_t bytes, const std::atomic<bool>& stopped) {
        if(bytes==0) return true;
        const bool trace=perf::Enabled();
        const auto entered=perf::Clock::now();
        for(;;) {
            if(stopped.load()) return false;
            std::chrono::milliseconds pause{10};
            {
                std::lock_guard<std::mutex> lock(mu_);
                const auto now=std::chrono::steady_clock::now();
                const double elapsed=std::chrono::duration<double>(now-last_).count();
                last_=now;
                if(rate_==0) return true;
                // Allow a single oversized payload eventually to pass.
                const double bucketCap=(std::max)(static_cast<double>(rate_),static_cast<double>(bytes));
                credit_=(std::min)(bucketCap,credit_+elapsed*rate_);
                if(credit_>=bytes) {
                    credit_-=bytes;
                    // Always track received payload for network self-traffic subtraction.
                    pacedBytes_.fetch_add(bytes,std::memory_order_relaxed);
                    if(trace) pacedWaitUs_.fetch_add(perf::Us(entered,perf::Clock::now()),std::memory_order_relaxed);
                    return true;
                }
                double wait=(static_cast<double>(bytes)-credit_)/rate_;
                pause=std::chrono::milliseconds(static_cast<unsigned>((std::min)(200.0,(std::max)(5.0,wait*1000))));
            }
            std::this_thread::sleep_for(pause);
        }
    }
private:
    mutable std::mutex mu_;
    unsigned limit_;
    uint64_t rate_;
    unsigned active_=0;
    bool reportActive_=false;
    std::deque<const void*> waiters_;
    std::unordered_set<const void*> owners_;
    std::unordered_map<const void*,std::shared_ptr<std::condition_variable>> queued_;
    void WakeHead(){
        if(waiters_.empty()||active_>=limit_)return;
        auto it=queued_.find(waiters_.front());
        if(it!=queued_.end()&&it->second)it->second->notify_one();
    }
    const AdaptiveVerification::Drive drive_;
    const bool auto_;
    const unsigned cap_;
    const uint64_t maxRate_;
    disk::Policy tuner_;
    disk::Status status_{};
    disk::Gate gate_;
    std::atomic<unsigned> verifiedLimit_{0};
    std::atomic<uint64_t> peakUs_{0};
    AdaptiveVerification diskPolicy_;
    VerificationLane probes_{12},diskReads_;
    uint64_t spoolBudget_=0, spoolUsed_=0;
    std::chrono::steady_clock::time_point last_;
    double credit_;
    bool adaptive_=false;
    AdaptiveServerPolicy policy_;
    std::atomic<int64_t> slowUntil_{0};
    std::atomic<uint64_t> stageFlushUs_{0},stageFlushCount_{0};
    std::atomic<uint64_t> pacedBytes_{0},pacedWaitUs_{0};
};
} // namespace fsyn
