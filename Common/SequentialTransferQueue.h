#pragma once
// Single-flight queue. Prefer live changes, then small files. Aging overrides
// both priorities. Updates and retries preserve the original arrival.
#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <algorithm>
namespace fsyn {
class SequentialTransferQueue {
public:
    using Clock=std::chrono::steady_clock;
    using TimePoint=Clock::time_point;
    static constexpr auto kAging=std::chrono::minutes(5);
    struct File {
        std::string path;uint64_t size=0;int64_t modifiedNs=0;
        TimePoint notBefore{}, firstQueued{};
        bool deferred=false, fromWatcher=false;
    };
    struct Stats {size_t pending=0,deferred=0;uint64_t oldestSeconds=0;};
    void Enqueue(const std::string& path,uint64_t size,int64_t modifiedNs,
                 TimePoint notBefore=TimePoint{},TimePoint now=Clock::now(),bool fromWatcher=false) {
        if(path.empty())return;
        auto old=files_.find(path);
        auto first=now;bool deferred=notBefore>now;
        if(old!=files_.end()){
            fromWatcher=fromWatcher||old->second.fromWatcher;
            first=old->second.firstQueued;deferred=deferred||old->second.deferred;
            notBefore=(std::max)(notBefore,old->second.notBefore);
            Erase(old->second);files_.erase(old);
        }
        Insert({path,size,modifiedNs,notBefore,first,deferred,fromWatcher});
    }
    bool BeginNext(File& out,TimePoint now=Clock::now()) {
        if(active_)return false;
        auto aged=age_.end();
        for(auto it=age_.begin();it!=age_.end() && now-it->firstQueued>=kAging;++it){
            if(it->notBefore<=now){aged=it;break;}
        }
        if(aged!=age_.end())out=*aged;
        else {
            auto it=std::find_if(order_.begin(),order_.end(),[now](const File& e){return e.notBefore<=now;});
            if(it==order_.end())return false;
            out=*it;
        }
        active_=out;Erase(out);files_.erase(out.path);return true;
    }
    const File* Active() const {return active_?&*active_:nullptr;}
    size_t PendingCount() const {return files_.size();}
    bool HasEligible(TimePoint now=Clock::now()) const {return !due_.empty()&&due_.begin()->notBefore<=now;}
    bool HasReadyChange(TimePoint now=Clock::now()) const {
        return !changes_.empty() && changes_.begin()->notBefore<=now;
    }
    bool HasPending(const std::string& path) const {return files_.find(path)!=files_.end();}
    void RemovePending(const std::string& path) {
        const auto found = files_.find(path);
        if (found == files_.end()) return;
        Erase(found->second);
        files_.erase(found);
    }
    Stats GetStats(TimePoint now=Clock::now()) const {
        Stats s;s.pending=files_.size();
        s.deferred=deferredCount_;
        if(!age_.empty() && now>age_.begin()->firstQueued)
            s.oldestSeconds=static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(now-age_.begin()->firstQueued).count());
        return s;
    }
    bool Commit(const std::string& path){if(!active_||active_->path!=path)return false;active_.reset();return true;}
    bool Defer(const std::string& path,TimePoint eligibleAt){
        if(!active_||active_->path!=path)return false;
        File prior=*active_;active_.reset();auto it=files_.find(path);
        if(it!=files_.end()){
            File updated=it->second;Erase(updated);files_.erase(it);
            updated.firstQueued=(std::min)(updated.firstQueued,prior.firstQueued);
            updated.notBefore=(std::max)(updated.notBefore,eligibleAt);updated.deferred=true;Insert(updated);
        }else{prior.notBefore=eligibleAt;prior.deferred=true;Insert(prior);}
        return true;
    }
private:
    struct Order {bool operator()(const File& a,const File& b)const {if(a.fromWatcher!=b.fromWatcher)return a.fromWatcher;
        if(a.size!=b.size)return a.size<b.size;if(a.modifiedNs!=b.modifiedNs)return a.modifiedNs>b.modifiedNs;return a.path<b.path;}};
    struct Age {bool operator()(const File& a,const File& b)const {if(a.firstQueued!=b.firstQueued)return a.firstQueued<b.firstQueued;return a.path<b.path;}};
    struct Due {bool operator()(const File& a,const File& b)const {if(a.notBefore!=b.notBefore)return a.notBefore<b.notBefore;return a.path<b.path;}};
    void Insert(const File& f){files_.emplace(f.path,f);order_.insert(f);age_.insert(f);due_.insert(f);if(f.fromWatcher)changes_.insert(f);if(f.deferred)++deferredCount_;}
    void Erase(const File& f){order_.erase(f);age_.erase(f);due_.erase(f);if(f.fromWatcher)changes_.erase(f);if(f.deferred)--deferredCount_;}
    std::set<File,Order> order_;std::set<File,Age> age_;std::set<File,Due> due_,changes_;
    size_t deferredCount_=0;
    std::map<std::string,File> files_;std::optional<File> active_;
};
}
