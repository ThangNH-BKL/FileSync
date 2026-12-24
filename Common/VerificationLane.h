#pragma once
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_set>
namespace fsyn {
// Only the first eligible session wakes. Cancellation keeps its waiter alive.
class VerificationLane {
    struct Ticket {
        explicit Ticket(const void* s):session(s){}
        const void* session;
        std::condition_variable ready;
        bool cancelled=false;
    };
    std::mutex mutex_;
    std::deque<std::shared_ptr<Ticket>> fifo_;
    std::unordered_set<const void*> owners_;
    unsigned limit_;
    auto Find(const void* s) {
        return std::find_if(fifo_.begin(),fifo_.end(),[s](const auto& t){return t->session==s;});
    }
    bool Ready(const void* s)const{
        return owners_.size()<limit_ && !fifo_.empty() && fifo_.front()->session==s;
    }
    void WakeNext(){
        if(!fifo_.empty() && owners_.size()<limit_)fifo_.front()->ready.notify_one();
    }
public:
    explicit VerificationLane(unsigned limit):limit_((std::max)(1u,limit)){}
    bool Busy(){
        std::lock_guard<std::mutex> guard(mutex_);
        return !owners_.empty() || !fifo_.empty();
    }
    void SetLimit(unsigned n){
        std::lock_guard<std::mutex> guard(mutex_);
        limit_=(std::max)(1u,n);
        WakeNext();
    }
    bool TryEnter(const void* s){
        if(!s)return false;
        std::lock_guard<std::mutex> guard(mutex_);
        if(owners_.count(s))return true;
        if(owners_.size()<limit_ && (fifo_.empty() || Ready(s))){
            owners_.insert(s);
            if(!fifo_.empty())fifo_.pop_front();
            WakeNext();
            return true;
        }
        if(Find(s)==fifo_.end())fifo_.push_back(std::make_shared<Ticket>(s));
        return false;
    }
    void Cancel(const void* s){
        std::lock_guard<std::mutex> guard(mutex_);
        if(!owners_.erase(s)){
            auto it=Find(s);
            if(it==fifo_.end())return;
            (*it)->cancelled=true;
            (*it)->ready.notify_one();
            fifo_.erase(it);
        }
        WakeNext();
    }
    bool WaitIfQueued(const void* s,std::chrono::milliseconds timeout){
        std::unique_lock<std::mutex> lock(mutex_);
        const auto it=Find(s);
        if(it==fifo_.end())return false;
        const auto ticket=*it;
        ticket->ready.wait_for(lock,timeout,[&]{return ticket->cancelled || Ready(s);});
        return true;
    }
};
}
