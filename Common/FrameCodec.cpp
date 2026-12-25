#include "pch.h"
#include "FrameCodec.h"
#include "PerfDiagnostics.h"
#include "Util.h"   // ErrStr(WSAGetLastError)
#include "AdaptiveSleepPolicy.h"
#include <iphlpapi.h>
#include <netioapi.h>
#include <thread>
#include <condition_variable>
#include <array>
#include <chrono>
#pragma comment(lib, "Iphlpapi.lib")

namespace fsyn {
namespace {

// Global per-process limiter: all FILE_CHUNK traffic shares one budget.
// Uses interface octet counters and estimated FileSync bytes to distinguish
// other applications' traffic. No network sampling means conservative rate cap.
class AdaptiveBandwidth {
public:
    bool BeforeChunk(SOCKET peer,uint32_t bytes, const std::atomic<bool>& stop) {
        using clock = std::chrono::steady_clock;
        const bool trace=perf::Enabled();
        const auto entered=perf::Clock::now();
        std::unique_lock<std::mutex> lock(mu_);
        for (;;) {
            if (stop.load(std::memory_order_relaxed)) return false;
            auto now = clock::now();
            if (!sampled_ || now - sampledAt_ >= std::chrono::milliseconds(1000)) Sample(now,peer);
            // Pause only for OTHER applications' traffic. Own FileSync traffic
            // must not cause self-triggered indefinite pauses.
            if (otherUtilization_ >= 0.50) {
                lock.unlock();
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                lock.lock();
                continue;
            }
            // 100 MB/s absolute ceiling; on slower links leave room for others.
            const double bytesPerSec = (std::min)(100000000.0,
                linkBytesPerSec_ > 0.0 ? linkBytesPerSec_ * 0.40 : 5000000.0);
            // Preserve small scheduling overshoots, but never bank more than
            // two frames of credit while idle. The process shares one budget.
            const auto carry=std::chrono::duration_cast<clock::duration>(
                std::chrono::duration<double>(131072./bytesPerSec));
            if(now>nextSend_+carry)nextSend_=now-carry;
            const auto delay = std::chrono::duration<double>(bytes / bytesPerSec);
            auto due = nextSend_;
            if (due <= now) {
                nextSend_ += std::chrono::duration_cast<clock::duration>(delay);
                accountedBytes_ += bytes;
                if(trace) {
                    statsBytes_.fetch_add(bytes,std::memory_order_relaxed);
                    statsFrames_.fetch_add(1,std::memory_order_relaxed);
                    statsWaitUs_.fetch_add(perf::Us(entered,perf::Clock::now()),std::memory_order_relaxed);
                }
                return true;
            }
            // Preserve the 40% Client cap, but do not oversleep by a fixed
            // 50ms when the remaining token wait is only a few milliseconds.
            const auto slice=AdaptiveWaitSlice(due-now);
            lock.unlock();
            std::this_thread::sleep_for(slice);
            lock.lock();
        }
    }
    AdaptiveBandwidthStats Stats() const {
        return {statsBytes_.load(std::memory_order_relaxed),
                statsFrames_.load(std::memory_order_relaxed),
                statsWaitUs_.load(std::memory_order_relaxed)};
    }
private:
    std::atomic<uint64_t> statsBytes_{0},statsFrames_{0},statsWaitUs_{0};
    using clock = std::chrono::steady_clock;
    bool sampled_=false;
    void Sample(clock::time_point now,SOCKET peer) {
        sampled_=true;
        sockaddr_in remote{};int length=sizeof(remote);
        DWORD route=0;
        const bool routed=!getpeername(peer,reinterpret_cast<sockaddr*>(&remote),&length)&&
            remote.sin_family==AF_INET&&!GetBestInterface(remote.sin_addr.s_addr,&route);
        linkBytesPerSec_=0;otherUtilization_=0;
        PMIB_IF_TABLE2 table = nullptr;
        const auto elapsed = std::chrono::duration<double>(now - sampledAt_).count();
        if (GetIfTable2(&table) == NO_ERROR && table) {
            double maxOther = 0.0;
            double activeSpeed = 0.0;
            for (ULONG i = 0; i < table->NumEntries; ++i) {
                const auto& r = table->Table[i];
                if (r.OperStatus != IfOperStatusUp || r.Type == IF_TYPE_SOFTWARE_LOOPBACK) continue;
                const double speed = static_cast<double>((std::min)(r.TransmitLinkSpeed, r.ReceiveLinkSpeed)) / 8.0;
                if (speed <= 0.0 || (routed && r.InterfaceIndex!=route)) continue;
                // The route is valid even when external traffic is zero.
                if(routed)activeSpeed=speed;
                const uint64_t count = r.InOctets + r.OutOctets;
                auto it = lastCounts_.find(r.InterfaceLuid.Value);
                if (it != lastCounts_.end() && elapsed > 0.0 && count >= it->second) {
                    const double observed = (count - it->second) / elapsed;
                    // FileSync sends FILE_CHUNK only in this protocol; estimate
                    // its contribution to avoid self-induced pause.
                    const double external = (std::max)(0.0, observed - accountedBytes_ / elapsed);
                    const double fraction = external / speed;
                    if (fraction > maxOther) maxOther=fraction;
                }
                lastCounts_[r.InterfaceLuid.Value] = count;
            }
            otherUtilization_ = maxOther;
            if (activeSpeed > 0.0) linkBytesPerSec_ = activeSpeed;
            FreeMibTable(table);
        }
        accountedBytes_ = 0.0;
        sampledAt_ = now;
    }
    std::mutex mu_;
    clock::time_point sampledAt_ = clock::now();
    clock::time_point nextSend_ = clock::now();
    std::unordered_map<ULONG64, uint64_t> lastCounts_;
    double accountedBytes_ = 0.0;
    double otherUtilization_ = 0.0;
    double linkBytesPerSec_ = 0.0;
};
AdaptiveBandwidth& Bandwidth() { static AdaptiveBandwidth b; return b; }
// A socket is shared by data and heartbeat senders. Serialize complete frames,
// including their header and payload, even when callers use different FrameCodec objects.
std::mutex& SocketSendMutex(SOCKET sock) {
    static std::array<std::mutex, 257> locks;
    return locks[static_cast<size_t>(sock) % locks.size()];
}


// Chờ socket sẵn sàng đọc/ghi trong tối đa timeoutMs, kiểm tra stop mỗi 200ms.
// Trả: 1 = ready, 0 = timeout hết, -1 = lỗi, -2 = stop.
int WaitSocket(SOCKET s, bool forRead, uint32_t timeoutMs,
               const std::atomic<bool>& stop) {
    using clock = std::chrono::steady_clock;
    auto deadline = clock::now() + std::chrono::milliseconds(timeoutMs);

    while (true) {
        if (stop.load(std::memory_order_relaxed)) return -2;

        auto now = clock::now();
        if (now >= deadline) return 0;

        uint32_t remain = (uint32_t)std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        uint32_t slice  = remain < 200u ? remain : 200u;

        fd_set set;
        FD_ZERO(&set);
        FD_SET(s, &set);
        timeval tv;
        tv.tv_sec  = (long)(slice / 1000);
        tv.tv_usec = (long)((slice % 1000) * 1000);

        int r = ::select(0, forRead ? &set : nullptr, forRead ? nullptr : &set,
                         nullptr, &tv);
        if (r > 0) return 1;
        if (r == 0) continue;           // slice hết, lặp lại
        int e = WSAGetLastError();
        if (e == WSAEINTR) continue;
        return -1;
    }
}

} // namespace
AdaptiveBandwidthStats ReadAdaptiveBandwidthStats() { return Bandwidth().Stats(); }

bool RecvFull(SOCKET s, void* buf, uint32_t len,
              uint32_t timeoutMs, const std::atomic<bool>& stop,
              std::string& err) {
    uint8_t* p = (uint8_t*)buf;
    uint32_t got = 0;
    while (got < len) {
        int w = WaitSocket(s, true, got ? (std::max)(timeoutMs,30000u) : timeoutMs, stop);
        if (w == -2) { err = "stopped";  return false; }
        if (w == 0)  { err = got ? "partial frame timeout" : "recv timeout"; return false; }
        if (w == -1) { err = "select: " + ErrStr(WSAGetLastError()); return false; }

        int r = ::recv(s, (char*)(p + got), (int)(len - got), 0);
        if (r == 0) { err = "peer closed"; return false; }
        if (r == SOCKET_ERROR) {
            int e = WSAGetLastError();
            if (e == WSAEWOULDBLOCK) continue;
            if (e == WSAEINTR) continue;
            err = "recv: " + ErrStr(e);
            return false;
        }
        got += (uint32_t)r;
    }
    return true;
}

bool SendFull(SOCKET s, const void* buf, uint32_t len,
              uint32_t timeoutMs, const std::atomic<bool>& stop,
              std::string& err) {
    const uint8_t* p = (const uint8_t*)buf;
    uint32_t sent = 0;
    while (sent < len) {
        int w = WaitSocket(s, false, timeoutMs, stop);
        if (w == -2) { err = "stopped";      return false; }
        if (w == 0)  { err = "send timeout"; return false; }
        if (w == -1) { err = "select: " + ErrStr(WSAGetLastError()); return false; }

        int r = ::send(s, (const char*)(p + sent), (int)(len - sent), 0);
        if (r == SOCKET_ERROR) {
            int e = WSAGetLastError();
            if (e == WSAEWOULDBLOCK) continue;
            if (e == WSAEINTR) continue;
            err = "send: " + ErrStr(e);
            return false;
        }
        if(r==0){err="send made no progress";return false;}
        sent += (uint32_t)r;
    }
    return true;
}

bool FrameCodec::RecentlyActive(uint32_t intervalMs) const {
    return activity_->TxAge()<intervalMs;
}

bool FrameCodec::SendFrame(MsgType type,
                           const uint8_t* payload, uint32_t payloadLen,
                           uint32_t timeoutMs,
                           const std::atomic<bool>& stop,
                           std::string& err) {
    if (payloadLen > kMaxPayload) { err = "payload too large"; return false; }
    // V8.4: preserve the original CLIENT adaptive limiter for upload payloads.
    // Signature pages travel Server->Client: they must not be throttled by the
    // Client's upload algorithm. TCP/network QoS still governs the socket.
    if ((type == MsgType::FILE_CHUNK || type == MsgType::V5_BYTES || type == MsgType::CLIENT_REPORT_DATA) && !Bandwidth().BeforeChunk(sock_,payloadLen + kHeaderSize, stop)) {
        err = "stopped during bandwidth wait"; return false;
    }

    std::lock_guard<std::mutex> sendGuard(activity_==&localActivity_?SocketSendMutex(sock_):activity_->SendMutex());
    FrameHeader h{};
    h.magic      = kMagic;
    h.version    = kVersion;
    h.type       = (uint16_t)type;
    h.payloadLen = payloadLen;
    h.seq        = seq_++;
    h.reserved   = 0;

    if (!SendFull(sock_, &h, kHeaderSize, timeoutMs, stop, err)) return false;
    if (payloadLen > 0) {
        if (!SendFull(sock_, payload, payloadLen, timeoutMs, stop, err)) return false;
    }
    activity_->Sent();
    return true;
}

bool FrameCodec::RecvFrame(MsgType& outType, std::vector<uint8_t>& outPayload,
                           uint32_t timeoutMs,
                           const std::atomic<bool>& stop,
                           std::string& err, uint32_t maxBody) {
    FrameHeader h{};
    if (!RecvFull(sock_, &h, kHeaderSize, timeoutMs, stop, err)) return false;

    if (h.magic != kMagic)     { err = "bad magic";    return false; }
    if (h.version != kVersion) { err = "bad version";  return false; }
    if (h.reserved != 0)       { err = "bad reserved"; return false; }
    if (h.payloadLen > kMaxPayload || h.payloadLen > maxBody) { err = "payload too large"; return false; }

    outType = (MsgType)h.type;
    outPayload.resize(h.payloadLen);
    if (h.payloadLen > 0) {
        const uint32_t bodyTimeout=maxBody<kMaxPayload?timeoutMs:(std::max)(timeoutMs,30000u);
        if (!RecvFull(sock_, outPayload.data(), h.payloadLen, bodyTimeout, stop, err)) {
            // Even if zero payload bytes arrived, the header has already been
            // consumed. Never interpret the delayed body as a fresh header.
            if (err == "recv timeout") err = "partial frame timeout";
            return false;
        }
    }
    activity_->Received();
    return true;
}

bool SendMessage(SOCKET s, MsgType type, const std::vector<uint8_t>& payload,
                 uint32_t timeoutMs, const std::atomic<bool>& stop,
                 std::string& err) {
    FrameCodec c(s);  // seq tạm; KHÔNG dùng lại cho socket lâu dài
    return c.SendFrame(type, payload.data(), (uint32_t)payload.size(),
                       timeoutMs, stop, err);
}

} // namespace fsyn
