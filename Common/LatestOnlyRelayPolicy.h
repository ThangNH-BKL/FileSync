#pragma once

#include "UiNetworkPath.h"
#include <mutex>
#include <set>
#include <string>

namespace fsyn {

// Keys are IPv4 addresses from the accepted socket, not from the HELLO body.
class LatestOnlyRelayPolicy {
public:
    bool IsEnabled(const std::string& ip) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return ips_.count(ip) != 0;
    }

    bool SetEnabled(const std::string& ip, bool enabled) {
        if (!ui_path::IsIpv4(ip)) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        if (enabled) ips_.insert(ip);
        else ips_.erase(ip);
        return true;
    }

    std::string Serialize() const {
        std::lock_guard<std::mutex> lock(mutex_);
        std::string result;
        for (const auto& ip : ips_) {
            if (!result.empty()) result += ';';
            result += ip;
        }
        return result;
    }

    void Load(const std::string& settings) {
        std::set<std::string> parsed;
        for (size_t begin = 0; begin < settings.size();) {
            const auto end = settings.find(';', begin);
            auto ip = settings.substr(begin, end == std::string::npos ? end : end - begin);
            if (ui_path::IsIpv4(ip)) parsed.insert(std::move(ip));
            if (end == std::string::npos) break;
            begin = end + 1;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        ips_.swap(parsed);
    }

private:
    mutable std::mutex mutex_;
    std::set<std::string> ips_;
};

}
