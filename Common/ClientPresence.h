#pragma once
// ClientPresence.h - UI-only history of authenticated FileSync client sessions.
// No socket operations are performed here. Retain disconnected clients so that
// their offline state remains visible in the Server's Clients table.

#include "ClientConnectionInfo.h"
#include <array>
#include <charconv>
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
        uint64_t offlineSince = 0; // UTC epoch seconds; zero when time is unknown
        bool centralManaged = false;
        std::string relocatedRoot{};
        HostFileProgress lastOffline{}; // Display fallback only during a failed reconnect.
    };

    struct OfflineHistory {
        uint64_t since = 0;
        HostFileProgress files{};

        std::string Serialize() const {
            if (!since) return {};
            std::string text = std::to_string(since);
            if (files.known) {
                text += " " + std::to_string(files.total) + " " + std::to_string(files.copied) +
                    " " + std::to_string(files.updated) + (files.partial ? " 1" : " 0");
            }
            return text;
        }

        static OfflineHistory Parse(const std::string& text) {
            constexpr uint64_t maxWindowsTime = 32535215999ull; // CTime accepts year <= 3000.
            std::array<uint64_t, 5> fields{};
            size_t count = 0;
            auto* cursor = text.data();
            const auto* end = cursor + text.size();
            while (cursor < end && count < fields.size()) {
                const auto parsed = std::from_chars(cursor, end, fields[count]);
                if (parsed.ec != std::errc{}) return {};
                ++count;
                cursor = parsed.ptr;
                if (cursor == end) break;
                if (*cursor++ != ' ' || cursor == end) return {};
            }
            if (cursor != end || (count != 1 && count != fields.size()) ||
                fields[0] == 0 || fields[0] > maxWindowsTime) return {};
            if (count == 1) return {fields[0], {}};
            if (fields[1] < fields[2] || fields[2] < fields[3] || fields[4] > 1) return {};
            return {fields[0], {fields[1], fields[2], true, fields[4] == 1, fields[3]}};
        }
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

    // Return indices of rows whose persisted history should be updated.
    std::vector<size_t> ReconcileDetailed(const std::vector<ClientConnectionInfo>& live,
        const std::vector<ClientDisconnectInfo>& disconnects = {}) {
        std::vector<size_t> changed;
        for (auto& entry : entries_) {
            entry.online = false;
            entry.syncState = HostSyncState::Syncing;
            entry.queue = {};
        }
        for (const auto& item : live) {
            if (item.hostKey.empty() || item.ip.empty()) continue;
            const auto key = Key(item.hostKey, item.ip);
            const auto found = positions_.find(key);
            if (found != positions_.end()) {
                Entry& entry = entries_[found->second];
                entry.syncState = entry.online ? MergeHostSync(entry.syncState,item.syncState) : item.syncState;
                // Duplicate sessions for a single identity may overlap during reconnect.
                // Do not sum overlapping inventories or mix different session counters.
                if ((!item.watchRoot.empty() && item.watchRoot!=entry.watchRoot) ||
                    (!item.relocatedRoot.empty() && entry.relocatedRoot!=item.relocatedRoot))
                    entry.lastOffline={};
                if(!item.relocatedRoot.empty())entry.relocatedRoot=item.relocatedRoot;
                entry.files = entry.online ? HostFileProgress{} : item.files;
                entry.queue = entry.online ? QueueInfo{} : item.queue;
                entry.health = entry.online ? client_health::Snapshot{} : item.health;
                entry.online = true;
                if (entry.offlineSince || entry.centralManaged != item.centralManaged) {
                    entry.offlineSince = 0;
                    changed.push_back(found->second);
                }
                entry.centralManaged = item.centralManaged;
                if (!item.watchRoot.empty()) entry.watchRoot = item.watchRoot;
            } else {
                changed.push_back(entries_.size()); // clear stale history for this authenticated key
                positions_.emplace(key, entries_.size());
                entries_.push_back({item.hostKey, item.ip, item.watchRoot, true, item.syncState,
                    item.files, item.queue, item.health, 0, item.centralManaged,item.relocatedRoot});
            }
        }
        for (const auto& disconnect : disconnects) {
            const auto& client = disconnect.client;
            if (client.hostKey.empty() || client.ip.empty() || !disconnect.wallSeconds) continue;
            RememberOffline(client.hostKey, client.ip, client.watchRoot);
            const auto found = positions_.find(Key(client.hostKey, client.ip));
            auto& entry = entries_[found->second];
            if (entry.online || entry.offlineSince > disconnect.wallSeconds) continue;
            entry.offlineSince = disconnect.wallSeconds;
            // A session may end before TREE_END or any candidate has arrived.
            // Never replace a confirmed empty inventory with old counts.
            const bool noInventory=!client.files.known || (client.files.partial && !client.files.total);
            const bool samePath=(client.watchRoot.empty() || entry.watchRoot==client.watchRoot) &&
                (client.relocatedRoot.empty() || client.relocatedRoot==entry.relocatedRoot);
            if(!client.relocatedRoot.empty())entry.relocatedRoot=client.relocatedRoot;
            // Never persist a partial list from an interrupted scan as a completed count.
            entry.files=client.files.loading ? HostFileProgress{} : client.files;
            if(noInventory && samePath && entry.lastOffline.known){
                entry.files=entry.lastOffline;
                entry.files.partial=true;
            }
            entry.lastOffline=entry.files;
            entry.health = client.health;
            entry.centralManaged = client.centralManaged;
            if (!client.watchRoot.empty()) entry.watchRoot = client.watchRoot;
            changed.push_back(found->second);
        }
        return changed;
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
    // Only the dashboard uses this order. A group inherits its highest priority.
    // Resolve pause once per identity, never under a sorting comparator.
    template<class IsPaused> void SortGroupedForDisplay(IsPaused paused) {
        struct Rank { int priority=5; size_t first=0; };
        std::unordered_map<std::string,Rank> groups;
        std::vector<int> states;
        std::vector<size_t> order;
        for (size_t i=0; i<entries_.size(); ++i) {
            const auto& e=entries_[i];
            const auto state=HostRowStatus(e.online,paused(e.hostKey),e.syncState);
            const int priority=state==HostRowState::Syncing?0:state==HostRowState::Error?1:
                state==HostRowState::Paused?2:state==HostRowState::Done?3:4;
            auto& group=groups.try_emplace(e.ip,Rank{5,i}).first->second;
            group.priority=(std::min)(group.priority,priority);
            states.push_back(priority);
            order.push_back(i);
        }
        const auto less=[&](size_t a,size_t b) {
            const auto& x=groups.at(entries_[a].ip);
            const auto& y=groups.at(entries_[b].ip);
            if(x.priority!=y.priority) return x.priority<y.priority;
            if(x.first!=y.first) return x.first<y.first;
            // Within an active IP, keep its disconnected sources just below SYNCING.
            auto rank=[&](int n){return x.priority==0 && n==4 ? 1 : n*2;};
            return rank(states[a])<rank(states[b]);
        };
        if(std::is_sorted(order.begin(),order.end(),less)) return;
        std::stable_sort(order.begin(),order.end(),less);
        std::vector<Entry> sorted;
        sorted.reserve(entries_.size());
        for(auto i:order) sorted.push_back(std::move(entries_[i]));
        entries_.swap(sorted);
        positions_.clear();
        for(size_t i=0;i<entries_.size();++i) positions_.emplace(Identity(entries_[i]),i);
    }
    static std::string Identity(const Entry& e) { return Key(e.hostKey,e.ip); }
    int RowOf(const std::string& identity) const {
        const auto it=positions_.find(identity);
        return it==positions_.end() ? -1 : static_cast<int>(it->second);
    }
    const std::vector<Entry>& Entries() const { return entries_; }
    void Clear() {entries_.clear();positions_.clear();}

    void RememberOffline(const std::string& hostKey,const std::string& ip,
                         const std::string& watchRoot, const OfflineHistory& history,
                         bool centralManaged = false,const std::string& relocated = {}) {
        if(hostKey.empty() || ip.empty()) return;
        const auto key=Key(hostKey,ip);
        if(positions_.count(key)) return;
        positions_.emplace(key,entries_.size());
        entries_.push_back({hostKey,ip,watchRoot,false});
        auto& entry = entries_.back();
        entry.offlineSince = history.since;
        entry.files = entry.lastOffline = history.files;
        entry.centralManaged = centralManaged;
        entry.relocatedRoot = relocated;
    }
    void RememberOffline(const std::string& hostKey,const std::string& ip,
                         const std::string& watchRoot) {
        RememberOffline(hostKey, ip, watchRoot, {});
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
