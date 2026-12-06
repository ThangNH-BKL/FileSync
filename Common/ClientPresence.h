#pragma once
// ClientPresence.h - UI-only history of authenticated FileSync client sessions.
// No socket operations are performed here. Retain disconnected clients so that
// their offline state remains visible in the Server's Clients table.

#include "ClientConnectionInfo.h"
#include <cstddef>
#include <algorithm>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fsyn {

class ClientPresence {
public:
    struct Entry {
        std::string hostKey;
        std::string ip;
        std::string watchRoot;
        bool online = false;
        HostSyncState syncState = HostSyncState::Syncing;
        HostFileProgress files{};
        QueueInfo queue{};
        client_health::Snapshot health{}; // last observation retained only in UI memory
    };

    // The caller passes only authenticated, currently live sessions. Entries
    // absent from the snapshot become offline, but remain in the table.
    // The same IP may host several FileClient.exe instances with different
    // executable-folder keys, so identity includes both fields.
    void Reconcile(const std::vector<std::pair<std::string, std::string>>& live) {
        std::vector<ClientConnectionInfo> details;
        details.reserve(live.size());
        for (const auto& item : live) details.push_back({item.first, item.second, ""});
        ReconcileDetailed(details);
    }

    void ReconcileDetailed(const std::vector<ClientConnectionInfo>& live) {
        for (auto& entry : entries_) { entry.online = false; entry.syncState = HostSyncState::Syncing; entry.files = {};entry.queue={}; }
        for (const auto& item : live) {
            if (item.hostKey.empty() || item.ip.empty()) continue;
            const auto key = Key(item.hostKey, item.ip);
            const auto found = positions_.find(key);
            if (found != positions_.end()) {
                Entry& entry = entries_[found->second];
                entry.syncState = entry.online ? MergeHostSync(entry.syncState,item.syncState) : item.syncState;
                // Duplicate sessions for a single identity may overlap during reconnect.
                // Do not sum overlapping inventories or mix different session counters.
                entry.files = entry.online ? HostFileProgress{} : item.files;
                entry.queue = entry.online ? QueueInfo{} : item.queue;
                entry.health = entry.online ? client_health::Snapshot{} : item.health;
                entry.online = true;
                if (!item.watchRoot.empty()) entry.watchRoot = item.watchRoot;
            } else {
                positions_.emplace(key, entries_.size());
                entries_.push_back({item.hostKey, item.ip, item.watchRoot, true, item.syncState, item.files, item.queue, item.health});
            }
        }
    }

    // Stable within each group. Rebuild the lookup after moving entries;
    // reconciliation and Forget must never use old row positions.
    template<class IsPaused> void SortForDisplay(IsPaused paused) {
        const auto rank=[&](const Entry& e) {
            return HostRowStatus(e.online,paused(e.hostKey),e.syncState);
        };
        const auto less=[&](const Entry& a,const Entry& b) {return rank(a)<rank(b);};
        if(std::is_sorted(entries_.begin(),entries_.end(),less)) return;
        std::stable_sort(entries_.begin(),entries_.end(),less);
        positions_.clear();
        for(std::size_t i=0;i<entries_.size();++i)
            positions_.emplace(Identity(entries_[i]),i);
    }
    static std::string Identity(const Entry& e) { return Key(e.hostKey,e.ip); }
    int RowOf(const std::string& identity) const {
        const auto it=positions_.find(identity);
        return it==positions_.end() ? -1 : static_cast<int>(it->second);
    }
    const std::vector<Entry>& Entries() const { return entries_; }
    void Clear() {entries_.clear();positions_.clear();}

    void RememberOffline(const std::string& hostKey,const std::string& ip,
                         const std::string& watchRoot) {
        if(hostKey.empty() || ip.empty()) return;
        const auto key=Key(hostKey,ip);
        if(positions_.count(key)) return;
        positions_.emplace(key,entries_.size());
        entries_.push_back({hostKey,ip,watchRoot,false});
    }
    bool Forget(const std::string& hostKey,const std::string& ip) {
        auto found=positions_.find(Key(hostKey,ip));
        if(found==positions_.end()) return false;
        entries_.erase(entries_.begin()+static_cast<std::ptrdiff_t>(found->second));
        positions_.clear();
        for(std::size_t i=0;i<entries_.size();++i)
            positions_.emplace(Key(entries_[i].hostKey,entries_[i].ip),i);
        return true;
    }
    struct Counts { std::size_t online=0,offline=0; };
    Counts Count() const {
        Counts counts;
        for(const auto& entry:entries_) {if(entry.online) ++counts.online; else ++counts.offline;}
        return counts;
    }

    struct SyncCounts {
        std::size_t done=0,syncing=0,error=0,paused=0,offline=0;
        std::size_t NotDone() const {return syncing+error+paused+offline;}
        std::size_t Total() const {return done+NotDone();}
    };
    template<class IsPaused> SyncCounts CountSync(IsPaused paused) const {
        SyncCounts c;
        for(const auto& e:entries_) {
            switch(HostRowStatus(e.online,paused(e.hostKey),e.syncState)) {
                case HostRowState::Done: ++c.done;break;
                case HostRowState::Syncing: ++c.syncing;break;
                case HostRowState::Error: ++c.error;break;
                case HostRowState::Paused: ++c.paused;break;
                case HostRowState::Offline: ++c.offline;break;
            }
        }
        return c;
    }

    // Indexes in the four-image status icon strip created by CFServerDlg.
    // Keep two brightness levels for each color to create a visible blink.
    static int IconIndex(bool online, bool bright) {
        return online ? (bright ? 0 : 1) : (bright ? 2 : 3);
    }

private:
    static std::string Key(const std::string& hostKey, const std::string& ip) {
        // Length prefix avoids collisions even with delimiters in hostKey.
        return std::to_string(hostKey.size()) + ":" + hostKey + ip;
    }

    std::vector<Entry> entries_;
    std::unordered_map<std::string, std::size_t> positions_;
};

} // namespace fsyn
