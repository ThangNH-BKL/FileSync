#include "../../Common/RetentionPolicy.h"
#include <cassert>
#include <iostream>
#include <mutex>
#include <thread>
#include <atomic>
int main() {
    using namespace fsyn::retention;
    constexpr std::uint64_t now=100*kSevenDays;
    assert(!Expired(0,now-kSevenDays,now));
    assert(!Expired(now-kSevenDays,0,now));
    assert(!Expired(now+1,now-kSevenDays,now));
    assert(!Expired(now-kSevenDays,now+1,now));
    assert(!Expired(now-kSevenDays+1,now-kSevenDays,now));
    assert(!Expired(now-kSevenDays,now-kSevenDays+1,now));
    assert(Expired(now-kSevenDays,now-kSevenDays,now));
    assert(Expired(now-2*kSevenDays,now-kSevenDays,now));
    assert(!Expired(now-2*kSevenDays,now-1,now));
    assert(!Expired(now-1,now-2*kSevenDays,now));
    assert(PrivateName(L".fsync_state"));
    assert(PrivateName(L".FSYNC_STATE"));
    assert(PrivateName(L"A.rtf.fsync.v5.tmp"));
    assert(PrivateName(L"A.rtf.FSYNC.TMP"));
    assert(PrivateName(L"A.rtf.fsync.versions"));
    assert(PrivateName(L"A.rtf.fsync.blocks"));
    assert(!PrivateName(L"Data.rtf"));
    assert(!PrivateName(L"File (1).xml"));
    assert(!PrivateName(L"NG_log"));
    assert(!PrivateName(L"Log")); // old synced Log data may expire, new Log still excluded
    // Cleanup and active transfer are mutually exclusive across threads.
    auto& gate=TransferGates::ForIp("192.168.0.97");
    assert(&gate==&TransferGates::ForIp("192.168.0.97"));
    std::shared_lock<std::shared_mutex> transfer(gate);
    std::atomic<bool> busy{false};
    std::thread cleanup([&]{std::unique_lock<std::shared_mutex> lock(gate,std::try_to_lock);busy=!lock.owns_lock();});
    cleanup.join();assert(busy);
    transfer.unlock();
    std::unique_lock<std::shared_mutex> deleting(gate);
    std::atomic<bool> deferred{false};
    std::thread start([&]{std::shared_lock<std::shared_mutex> lease(gate,std::try_to_lock);deferred=!lease.owns_lock();});
    start.join();assert(deferred);
    deleting.unlock();
    std::unique_lock<std::shared_mutex> available(gate,std::try_to_lock);assert(available.owns_lock());
    std::cout<<"PASS V8.6.19 retention: exact UTC boundary, future/unknown timestamp, internal artifact protection, transfer/delete exclusion\n";
}
