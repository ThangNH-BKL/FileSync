#pragma once
#include "ClientConnectionInfo.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <memory>
#include <string>
namespace fsyn {
class GlobalTransferControl;
namespace inventory {
// Counts are a presentation overlay. They cannot enter the transfer queue,
// identity store, deletion history, or retention eligibility checks.
struct View {
    HostFileProgress files{};
    std::string note;
    bool replacing=false;
    uint64_t uncertain=0;
    std::string cache;
};
struct Load {
    bool measured=false,slowFlush=false,verifying=false;
    unsigned active=0;
    double busy=0,latencyMs=0,queue=0;
};
struct Policy {
    uint64_t resumeAfter=0;
    unsigned Rate(const Load& v,uint64_t now) {
        if(v.slowFlush || (v.measured && (v.busy>=75 || v.latencyMs>=40 || v.queue>=8))){
            resumeAfter=now+7000;return 0;
        }
        if(now<resumeAfter)return 0;
        unsigned speed=!v.measured?50:v.busy<20?2000:v.busy<40?1000:v.busy<60?300:50;
        if(v.verifying||v.active>=4||v.latencyMs>=15||v.queue>=3)return 50;
        if(v.active&&speed>300)return 300;
        return speed;
    }
};
// Single consumer on the session thread. The sweeper never touches its index.
struct LiveDeletes {
    std::mutex mu;
    std::deque<std::wstring> paths;
    bool overflow=false;
    std::atomic<bool> ready{false};
};
class Coordinator {
    struct Slot {
        std::string key,source;
        std::wstring physical;
        uint64_t generation=0,connectedEpoch=0;
        bool online=false,queued=false,manual=false,plain=false;
        std::string saved;
        View view;
        std::weak_ptr<LiveDeletes> live;
    };
    std::wstring root_;
    std::function<Load()> sensor_;
    mutable std::mutex mu_;
    std::condition_variable changed_;
    std::map<std::string,Slot> slots_;
    std::deque<std::string> pending_;
    bool sweep_=false;
    uint64_t sweepEpoch_=0;
    static std::string Fold(std::string);
    void Queue(Slot&,bool replace);
    void Scan(const Slot&,uint64_t,const std::atomic<bool>&,GlobalTransferControl&);
public:
    explicit Coordinator(std::wstring root,bool sweeping=false,std::function<Load()> sensor={})
        :root_(std::move(root)),sensor_(std::move(sensor)),sweep_(sweeping){}
    void Register(const std::string& key,const std::string& source,bool known,const std::string& saved={},bool manual=false);
    View Get(const std::string& key)const;
    void Connection(const std::string& key,bool online);
    void Attach(const std::string& key,const std::wstring& physical,const std::shared_ptr<LiveDeletes>& live){
        std::lock_guard<std::mutex> guard(mu_);
        auto& s=slots_[Fold(key)];s.physical=physical;s.live=live;
    }
    void Sweep(bool active);
    void Offer(const std::wstring& root,void* pinned,uint64_t count);
    void Deleted(const std::wstring& root,const std::wstring& path);
    void Run(const std::atomic<bool>& stop,GlobalTransferControl& traffic);
};
}
}
