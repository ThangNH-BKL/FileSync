#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>
#include <mutex>
#include <utility>
namespace fsyn {
// One activity clock per TCP connection. RX and TX are independent, never
// indexed by SOCKET value (handles can be recycled/collide).
class SessionActivity {
public:
    using Clock=std::chrono::steady_clock;
    static uint64_t NowMs(){return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count());}
    explicit SessionActivity(uint64_t now=NowMs()):rx_(now),tx_(now),readReady_(now){}
    void Received(uint64_t now=NowMs()){rx_.store(now);}
    void Sent(uint64_t now=NowMs()){tx_.store(now);}
    // Set only after successfully handling a frame or finishing local work
    // which prevented the receive loop from running, never on idle polling.
    void ReadyToRead(uint64_t now=NowMs()){readReady_.store(now);}
    std::mutex& SendMutex(){return sendMu_;}
    uint64_t RxAge(uint64_t now=NowMs()) const {return Age(now,rx_.load());}
    uint64_t TxAge(uint64_t now=NowMs()) const {return Age(now,tx_.load());}
    bool ReceiveIdleExpired(uint64_t now,uint64_t limit) const {
        return RxAge(now)>=limit && Age(now,readReady_.load())>=limit;
    }
private:
    static uint64_t Age(uint64_t now,uint64_t then){return now>=then?now-then:0;}
    std::atomic<uint64_t> rx_,tx_,readReady_;
    std::mutex sendMu_;
};
// Prevent std::terminate if a local allocation/I/O exception unwinds while
// the heartbeat std::thread is still joinable. Cancel before joining.
template<class Cancel> class HeartbeatJoin {
public:
    HeartbeatJoin(std::thread& th,std::atomic<bool>& done,Cancel cancel):th_(th),done_(done),cancel_(std::move(cancel)){}
    ~HeartbeatJoin(){Finish();}
    void Finish(){done_.store(true);if(th_.joinable()){cancel_();th_.join();}}
    HeartbeatJoin(const HeartbeatJoin&)=delete;
private:
    std::thread& th_;std::atomic<bool>& done_;Cancel cancel_;
};
template<class Cancel> HeartbeatJoin(std::thread&,std::atomic<bool>&,Cancel)->HeartbeatJoin<Cancel>;
}
