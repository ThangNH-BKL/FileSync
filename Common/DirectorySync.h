#pragma once
#include "SourceFileTimes.h"
#include <unordered_map>
#include <chrono>
#include <mutex>
#include <iterator>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace fsyn::directory_sync {
inline std::string Parent(const std::string& relative) {
    auto end = relative.find_last_of("\\/");
    return end == std::string::npos ? std::string{} : relative.substr(0, end);
}

// One producer (watcher), one consumer (network worker). An empty string
// denotes the watched root, not a missing value. A change during delivery
// queues another sample, so a late write cannot be masked by an older one.
class Changes {
    using Clock = std::chrono::steady_clock;
    std::mutex mu_;
    std::set<std::string> paths_;
    Clock::time_point due_{};
public:
    bool Mark(std::string path, Clock::time_point now = Clock::now()) {
        std::lock_guard<std::mutex> guard(mu_);
        if (paths_.empty()) due_ = now + std::chrono::milliseconds(500);
        for (;;) {
            if (paths_.size() >= 16384 && !paths_.count(path)) return false;
            if (!paths_.insert(path).second || path.empty()) return true;
            path = Parent(path);
        }
    }
    void Reset() {
        std::lock_guard<std::mutex> guard(mu_);
        paths_.clear();
    }
    bool Pending() {
        std::lock_guard<std::mutex> guard(mu_);
        return !paths_.empty();
    }
    std::vector<std::string> Take(Clock::time_point now = Clock::now()) {
        std::lock_guard<std::mutex> guard(mu_);
        std::vector<std::string> batch;
        if (now < due_) return batch;
        // At most 48 * (1024 UTF-8 bytes + 18 header bytes) per frame.
        while (!paths_.empty() && batch.size() < 48) {
            auto it = std::prev(paths_.end());
            batch.push_back(*it);
            paths_.erase(it);
        }
        return batch;
    }
};

// Each component is a strict prefix of its children. Reverse lexical order
// therefore restores children before every ancestor, including the root.
using Pending = std::set<std::string, std::greater<std::string>>;

// Session thread only. Cache source spelling and times for the lifetime of
// a connection. A child publish invalidates the whole chain back to root.
class Manifest {
    struct Entry {
        SourceFileTimes times{};
        bool required = false;
    };
    std::unordered_map<std::string,Entry> entries_;
    Pending pending_, failed_;
public:
    void Mark(std::string relative) {
        for (;;) {
            // Live batches are sent leaf first. Keep an ancestor requirement
            // even when its timestamp arrives in a later batch.
            auto& entry = entries_[relative];
            entry.required = true;
            if (entry.times.Valid()) {
                pending_.insert(relative);
                failed_.erase(relative);
            }
            if (relative.empty()) break;
            relative = Parent(relative);
        }
    }
    void Record(const std::string& relative, SourceFileTimes times, bool selected) {
        auto& entry = entries_[relative];
        entry.times = times;
        if (selected || entry.required) Mark(relative);
    }
    bool PendingWork() const { return !pending_.empty(); }
    bool Failed() const { return !failed_.empty(); }
    void Retry() {
        Pending retry;
        retry.swap(failed_);
        for (const auto& path : retry) Mark(path);
    }
    template<class Apply>
    void Drain(size_t limit, Apply apply) {
        while (limit-- && !pending_.empty()) {
            const auto path = *pending_.begin();
            pending_.erase(pending_.begin());
            if (!apply(path,entries_.at(path).times)) failed_.insert(path);
        }
    }
};
} // namespace fsyn::directory_sync
