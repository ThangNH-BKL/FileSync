#pragma once
// V8.6.30: binding filenames are opaque stable identities. The complete
// mapped WatchRoot, not the executable's leaf folder, selects the record.
#include <string>
#include <mutex>
#include <unordered_set>
#include <vector>
#include "HostKeyPolicy.h"

namespace fsyn { namespace source_host {
struct Record { std::string name; std::wstring relative, watchRoot; };
constexpr size_t kMaxBindingsPerIp = 4096;
// One matching record is allowed. A second matching record, nested root,
// or occupied proposed name is never adopted. Existing legacy names remain
// stable aliases, preserving persisted pause/history and old UI routes.
struct Selection {
    const Record* match=nullptr;
    const char* error=nullptr;
};
template<class Equal, class Overlap>
Selection Select(const std::vector<Record>& records, const std::wstring& relative,
                 const std::string& proposed, Equal equal, Overlap overlaps) {
    Selection result;
    bool occupied=false;
    const std::wstring candidate(proposed.begin(),proposed.end());
    for(const auto& r:records) {
        if(equal(relative,r.relative)) {
            if(result.match) return {nullptr,"duplicate binding for the same WatchRoot"};
            result.match=&r;
        } else if(overlaps(relative,r.relative)) {
            return {nullptr,"another HostKey owns overlapping Data/Metadata root"};
        }
        if(equal(candidate,std::wstring(r.name.begin(),r.name.end()))) occupied=true;
    }
    if(!result.match && occupied) return {nullptr,"source identity collision; fail-closed"};
    if(!result.match && records.size()>=kMaxBindingsPerIp)
        return {nullptr,"binding limit per IP reached"};
    return result;
}
// Server process owns one exclusive lease per resolved stable HostKey. No
// waiting inside the handshake; reconnect retries after the old session closes.
class SessionLease {
public:
    SessionLease()=default;
    SessionLease(const SessionLease&)=delete;
    SessionLease& operator=(const SessionLease&)=delete;
    ~SessionLease(){Release();}
    bool TryAcquire(const std::string& key) {
        if(!key_.empty() || !HostKeyPolicy::Valid(key))return false;
        auto folded=HostKeyPolicy::CanonicalKey(key);
        std::lock_guard<std::mutex> lock(Mutex());
        if(!Active().insert(folded).second)return false;
        key_.swap(folded);return true;
    }
    void Release() {
        if(key_.empty())return;
        std::lock_guard<std::mutex> lock(Mutex());
        Active().erase(key_);key_.clear();
    }
private:
    static std::mutex& Mutex(){static std::mutex mu;return mu;}
    static std::unordered_set<std::string>& Active(){static std::unordered_set<std::string> active;return active;}
    std::string key_;
};
}} // namespace fsyn::source_host
