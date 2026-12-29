#pragma once
#include "FastUnchangedFile.h"
#include "PathSanitizer.h"
#include "Protocol.h"
#include "SafeDeferredSyncPolicy.h"
#include <atomic>
#include <chrono>
#include <vector>

namespace fsyn::fast_unchanged {

// Short-lived evidence, private to one request. The source is never held
// open between items, and the second pass reopens the original path.
struct SourceProbe {
    std::wstring path;
    int64_t change = 0;
    HashResult hash;

    static bool Matches(const ReadLease& file, const TreeEntry& e) {
        return file.Size() == e.size && file.MtimeNs() == e.mtimeNs &&
            file.Identity() == e.instanceId;
    }

    void Read(const std::wstring& root, const TreeEntry& e, const std::atomic<bool>& stop,
              std::chrono::steady_clock::time_point deadline) {
        hash = {};
        if (!safe_defer::HasStableAge(e.mtimeNs, safe_defer::SystemNowNs()) ||
            !PathSanitizer::ValidateSource(root, e.relPath, path)) return;
        ReadLease file;
        if (!file.Open(path,true) || !Matches(file, e) || !file.ChangeStamp(change)) return;
        const auto first = file.Hash(stop, deadline);
        if (!first.available) return;
        const auto second = file.Hash(stop, deadline);
        if (SameDigest(first,second)) hash = second;
    }

    bool Confirm(const TreeEntry& e) const {
        // Even a deleted or renamed source may still have a readable handle.
        // Check the current path, ID, size, mtime and NTFS change time anew.
        ReadLease current;
        int64_t now = 0;
        return hash.available && current.Open(path,true) && Matches(current, e) &&
            current.ChangeStamp(now) && now == change;
    }
};

// Only the connection thread sends frames and touches the WAL. Worker tasks
// own individual result indices. Every unconfirmed slot stays unavailable,
// including on cancellation, deadline expiry or a failed file/metadata read.
class SourceBatch {
    using Clock = std::chrono::steady_clock;
public:
    SourceBatch(const std::wstring& root, const std::vector<TreeEntry>& entries,
                const std::atomic<bool>& stop, const std::atomic<bool>& disconnected,
                Clock::time_point deadline)
        : root_(root), entries_(entries), stop_(stop), disconnected_(disconnected),
          deadline_(deadline), probes_(entries.size()), results_(entries.size()) {}

    std::vector<HashResult> Run(unsigned readers) && {
        // A single process may host multiple sources. Share at most two extra
        // Windows pool callbacks across them. The calling thread always works.
        static std::atomic<unsigned> inUse{0};
        constexpr unsigned maxHelpers = 2;
        unsigned helpers = 0;
        auto work = readers > 1 && entries_.size() > 1
            ? CreateThreadpoolWork(Worker, this, nullptr) : nullptr;
        if (work) {
            unsigned used = inUse.load();
            while (helpers + 1 < readers && used < maxHelpers) {
                if (inUse.compare_exchange_weak(used, used + 1)) {
                    ++helpers;
                    ++used;
                }
            }
        }
        // Reserve time for fresh-path checks, even on slow volumes.
        Pass(work, helpers, false, deadline_ - std::chrono::milliseconds(500));
        Pass(work, helpers, true, deadline_);
        if (work) CloseThreadpoolWork(work);
        if (helpers) inUse.fetch_sub(helpers);
        return std::move(results_);
    }

private:
    static void CALLBACK Worker(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) noexcept {
        static_cast<SourceBatch*>(context)->Drain();
    }
    void Pass(PTP_WORK work, unsigned helpers, bool confirm, Clock::time_point until) noexcept {
        confirm_ = confirm;
        until_ = until;
        next_.store(0);
        for (unsigned n = 0; n < helpers; ++n) SubmitThreadpoolWork(work);
        Drain();
        // Cancel unstarted helpers rather than waiting for pool capacity.
        // All running callbacks finish before phase changes or storage release.
        if (helpers) WaitForThreadpoolWorkCallbacks(work, TRUE);
    }
    void Drain() noexcept {
        while (!stop_.load() && !disconnected_.load() && Clock::now() < until_) {
            const auto i = next_.fetch_add(1, std::memory_order_relaxed);
            if (i >= entries_.size()) return;
            try {
                auto& probe = probes_[i];
                if (!confirm_) probe.Read(root_, entries_[i], stop_, until_);
                else if (probe.Confirm(entries_[i]) && Clock::now() < until_)
                    results_[i] = probe.hash;
            } catch (...) {
                // An unavailable slot is retried by the normal sync path.
                results_[i] = {};
            }
        }
    }
    const std::wstring& root_;
    const std::vector<TreeEntry>& entries_;
    const std::atomic<bool>& stop_;
    const std::atomic<bool>& disconnected_;
    Clock::time_point deadline_, until_;
    std::vector<SourceProbe> probes_;
    std::vector<HashResult> results_;
    std::atomic<size_t> next_{0};
    bool confirm_ = false;
};

} // namespace fsyn::fast_unchanged
