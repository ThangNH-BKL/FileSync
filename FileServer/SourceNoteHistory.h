#pragma once
// UI diagnostics only. Never use these names as a service ID, path or binding.
#include "SourceNote.h"
#include "HostKeyPolicy.h"
#include "UiNetworkPath.h"
#include <algorithm>
#include <charconv>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <string_view>
#include <utility>

namespace fsyn::source_notes {
inline constexpr uint64_t MaxTime = 32535215999ull;
inline constexpr size_t MaxSources = 4096, Depth = 4, MaxBytes = 4 * 1024 * 1024;
inline bool Diagnostic(const std::string& host) { return !host.empty() && host.front() == '!'; }
inline bool AdvisoryAction(const SourceNote& n) {
    return n.action=="INFO" || n.action=="RECOVERED";
}
inline std::string Key(const SourceNote& n) {
    if (!n.hostKey.empty()) return HostKeyPolicy::CanonicalKey(n.hostKey);
    // Match Server admission by socket peer and stable logical WatchRoot.
    // The service ID is advisory. HELLO rejections and DONE lack that field.
    auto root = HostKeyPolicy::CanonicalKey(n.watchRoot);
    std::replace(root.begin(),root.end(),'/','\\');
    if (root.size()>3 && root.back()=='\\') root.pop_back();
    return "?" + n.ip + "|" + root;
}
inline bool Valid(const SourceNote& n) {
    if (!ui_path::IsIpv4(n.ip) || !n.when || n.when > MaxTime ||
        n.code.empty() || n.code.size() > 64 || n.action.empty() || n.action.size() > 48 ||
        (n.sourceId.size() != 64 && !n.sourceId.empty()) ||
        n.watchRoot.empty() || n.watchRoot.size() > 4096 || n.detail.size() > 4096) return false;
    // No text arriving over the network can confirm a completed inventory.
    if (n.confirmedInventory != (n.code=="HEALTHY")) return false;
    if (n.confirmedInventory && (n.hostKey.empty() || n.action!="RECOVERED" || n.error)) return false;
    if (AdvisoryAction(n)) {
        if (!n.confirmedInventory && n.code!="MOVED" && n.code!="READY") return false;
        if (n.error) return false;
    } else if (n.action!="BLOCKED" && n.action!="OFFLINE" && n.action!="RETRYING" &&
               n.action!="STOPPED" && n.action!="AUTO PAUSED" && n.action!="PAUSED") return false;
    if (n.code=="MOVED" && !AdvisoryAction(n) && n.action!="STOPPED") return false;
    if (!n.hostKey.empty() && (!HostKeyPolicy::Valid(n.hostKey) ||
        n.hostKey.substr(0, n.hostKey.find('\\')) != n.ip)) return false;
    if (n.watchRoot.find_first_of("|\r\n\t") != std::string::npos ||
        n.code.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789") != std::string::npos ||
        n.action.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ_ ") != std::string::npos ||
        n.sourceId.find_first_not_of("0123456789ABCDEFabcdef") != std::string::npos)
        return false;
    for (const auto* v : {&n.ip, &n.watchRoot, &n.detail, &n.code, &n.action, &n.sourceId})
        if (v->find('\0') != std::string::npos) return false;
    return true;
}
inline std::string Line(std::string value) {
    for (auto& ch : value) if (static_cast<unsigned char>(ch) < 32) ch = ' ';
    return value;
}
inline std::string Label(const SourceNote& n) {
    const auto& c = n.code;
    if (c == "SOURCE_MISSING" || c == "ROOT_MISSING") return "Watch folder not found";
    if (c == "PATH_MISSING") return "Folder or marker not found";
    if (c == "NOT_READY") return "Waiting for worker";
    if (c == "IMAGE_CHANGED") return "Service EXE changed";
    if (c == "MANAGER_CHECK" || c == "MANAGER") return "Manager check failed";
    if (c == "ROLLBACK") return "Check restored path";
    if (c == "MANUAL_STOP") return "Stopped by operator";
    if (c == "WORKER_STOPPED") return "Worker stopped";
    if (c == "TRANSFER_ERROR") return "Transfer interrupted";
    if (c == "HANDSHAKE_ERROR") return "Handshake failed";
    if (c == "ROOT_REPLACED") return "Watch folder replaced";
    if (c == "ROOT_INVALID") return "Invalid watch folder";
    if (c == "EXE_MISSING") return "Service EXE not found";
    if (c == "ACCESS_DENIED") return "Access denied";
    if (c == "OVERLAP" || c == "PATH_OVERLAP") return "Overlapping folders";
    if (c == "LAYOUT") return "Storage layout conflict";
    if (c == "DESTINATION") return "Cannot create destination";
    if (c == "INVENTORY_IO") return "Server inventory error";
    if (c == "FILTER") return "Watch folder excluded";
    if (c == "CLIENT_VERSION") return "Client update required";
    if (c == "HOST_BUSY") return "Source already connected";
    if (c == "CONNECTION_LOST") return "Connection lost";
    if (c == "MOVED") return "Folder relocated";
    if (c == "DUPLICATE_ID") return "Duplicate source ID";
    if (c == "DUPLICATE_SOURCE") return "Duplicate source";
    if (c == "HEARTBEAT_TIMEOUT") return "Heartbeat timeout";
    if (c == "VERIFY_TIMEOUT") return "Verification timeout";
    if (c == "SNAPSHOT_ERROR") return "Inventory failed";
    if (c == "PAUSED" || c == "SERVER_PAUSED") return "Paused by operator";
    if (c == "HEALTHY") return "Sync complete";
    return "Client diagnostic"; // Never render arbitrary codes as trusted status.
}

struct Record {
    SourceNote note;
    uint64_t first = 0, count = 0, resolved = 0;
    bool Advisory() const { return AdvisoryAction(note); }
    std::string Summary() const {
        if (resolved && note.code!="MOVED") return {};
        if (Advisory()) return "Path change reported";
        std::string text = Label(note);
        if (note.error) text += " (" + std::to_string(note.error) + ")";
        if (note.attempts >= 3) text += " x" + std::to_string(note.attempts);
        if (!note.action.empty()) text += " | " + Line(note.action);
        return text;
    }
};
using History = std::deque<Record>;

class Book {
    std::map<std::string,History> rows_;
    static int Priority(const SourceNote& n) {
        if (AdvisoryAction(n)) return 0;
        if (n.code=="CONNECTION_LOST" || n.code=="PEER_CLOSED" ||
            n.code=="OFFLINE" || n.code=="HANDSHAKE_ERROR" || n.code=="TRANSFER_ERROR" ||
            (n.code=="SNAPSHOT_ERROR" && !n.error)) return 1;
        if (n.code=="HEARTBEAT_TIMEOUT" || n.code=="VERIFY_TIMEOUT" ||
            n.code=="HOST_BUSY" || n.code=="NOT_READY") return 2;
        return 3;
    }
    static uint64_t Newest(const History& h) {
        uint64_t when=0;
        for(const auto& r:h) when=(std::max)(when,(std::max)(r.note.when,r.resolved));
        return when;
    }
public:
    const auto& Rows() const { return rows_; }
    const History* Find(std::string host) const {
        if (Diagnostic(host)) host.erase(0,1);
        else host = HostKeyPolicy::CanonicalKey(std::move(host));
        const auto it = rows_.find(host);
        return it == rows_.end() ? nullptr : &it->second;
    }
    bool Forget(const std::string& host) {
        return rows_.erase(Diagnostic(host) ? host.substr(1) : HostKeyPolicy::CanonicalKey(host)) != 0;
    }
    // Called in receipt order on the UI thread. HEALTHY is a confirmed
    // completed inventory, never inferred from an accepted TCP connection.
    bool Accept(const SourceNote& n) {
        // READY says only that the worker opened the root. It runs before
        // authentication and cannot clear a path failure or prove sync.
        if (!Valid(n) || n.code=="READY") return false;
        const auto key = Key(n);
        const auto current=rows_.find(key);
        if (current!=rows_.end() && n.when<Newest(current->second)) return false;
        bool reconciled=false;
        if (n.confirmedInventory) {
            // Fold a resolved setup refusal into the real, verified row only
            // when the exact peer and source both match. No path-only aliases.
            auto candidate = n;
            candidate.hostKey.clear();
            auto i = rows_.find(Key(candidate));
            if (i!=rows_.end() && n.when>=Newest(i->second)) {
                auto prior = std::move(i->second);
                rows_.erase(i);
                reconciled=true;
                auto& h = rows_[key];
                for (auto& r : prior) r.note.hostKey = n.hostKey;
                h.insert(h.end(),prior.begin(),prior.end());
            }
        }
        const auto previous = rows_.find(key);
        if (previous != rows_.end()) {
            auto& h = previous->second;
            auto& last = h.front();
            if (n.confirmedInventory) {
                if (last.resolved && !reconciled) return false;
                for (auto& record : h) if (!record.resolved) record.resolved = n.when;
                std::stable_sort(h.begin(),h.end(),[](const auto& a,const auto& b) {
                    return a.note.when > b.note.when;
                });
                if (h.size() > Depth) h.resize(Depth);
                return true;
            }
            if (n.code=="MOVED" && AdvisoryAction(n)) {
                // Retried manager notices must not move an old path back to
                // the top, evict an active issue or assert a successful sync.
                const auto prior=std::find_if(h.begin(),h.end(),[](const auto& r){return r.Advisory();});
                if (prior!=h.end() && prior->note.detail==n.detail &&
                    prior->note.sourceId==n.sourceId) return false;
                if (!last.resolved && !last.Advisory()) {
                    h.insert(h.begin()+1,Record{n,n.when,1,0});
                    if(h.size()>Depth) h.pop_back();
                    return true;
                }
            }
            if (!last.resolved && Priority(n)<Priority(last.note)) return false;
            if (!last.resolved && last.note.code == n.code && last.note.error == n.error &&
                last.note.action == n.action && last.note.detail == n.detail &&
                last.note.watchRoot == n.watchRoot && last.note.sourceId == n.sourceId) {
                last.note = n;
                if (last.count < UINT64_MAX) ++last.count;
                return true;
            }
        } else {
            if (n.confirmedInventory || (AdvisoryAction(n) && rows_.size()>=MaxSources))
                return false;
            if (rows_.size() >= MaxSources) {
                auto victim = std::min_element(rows_.begin(),rows_.end(),[](const auto& a,const auto& b) {
                    const auto& x=a.second.front();const auto& y=b.second.front();
                    if (!!x.resolved != !!y.resolved) return x.resolved!=0;
                    return x.note.when < y.note.when;
                });
                rows_.erase(victim);
            }
        }
        auto& h = rows_[key];
        h.push_front({n,n.when,1,0});
        if (h.size() > Depth) h.pop_back();
        return true;
    }
    // Length-prefixed UTF-8. No untrusted field becomes a Registry key.
    // Store all current issues before older history. A corrupt snapshot
    // rejects the entire UI cache, never the actual client inventory.
    std::string Save(bool& truncated) const {
        truncated=false;
        std::string result="FSNOTE1 ";
        for (size_t index=0; index<Depth; ++index) {
            for (const auto& pair : rows_) {
                if (index>=pair.second.size()) continue;
                const auto& r = pair.second[index];
                const auto& n = r.note;
                auto line = std::to_string(r.first)+" "+std::to_string(r.count)+" "+
                    std::to_string(r.resolved)+" "+std::to_string(n.when)+" "+
                    std::to_string(n.error)+" "+std::to_string(n.attempts)+" ";
                for (const auto* v : {&n.hostKey,&n.ip,&n.watchRoot,&n.sourceId,&n.code,&n.detail,&n.action})
                    line+=std::to_string(v->size())+" "+*v;
                if (result.size()+line.size()>MaxBytes) {truncated=true;return result;}
                result+=line;
            }
        }
        return result;
    }
    bool Load(std::string_view bytes) {
        if (bytes.size()>MaxBytes || bytes.substr(0,8)!="FSNOTE1 ") return false;
        bytes.remove_prefix(8);
        auto number = [&](auto& value) {
            const auto end=bytes.data()+bytes.size();
            const auto p=std::from_chars(bytes.data(),end,value);
            if (p.ec!=std::errc{} || p.ptr==end || *p.ptr!=' ') return false;
            bytes.remove_prefix(static_cast<size_t>(p.ptr-bytes.data())+1);
            return true;
        };
        Book parsed;
        while (!bytes.empty()) {
            Record r;
            auto& n=r.note;
            if (!number(r.first) || !number(r.count) || !number(r.resolved) ||
                !number(n.when) || !number(n.error) || !number(n.attempts) ||
                !r.first || !r.count || r.first>n.when || r.resolved>MaxTime ||
                (r.resolved && r.resolved<n.when)) return false;
            for (auto* v : {&n.hostKey,&n.ip,&n.watchRoot,&n.sourceId,&n.code,&n.detail,&n.action}) {
                size_t length=0;
                if (!number(length) || length>bytes.size() || length>4096) return false;
                v->assign(bytes.data(),length);
                bytes.remove_prefix(length);
            }
            if (!Valid(n) || n.code=="HEALTHY") return false;
            if (n.code=="READY") continue;
            auto& h = parsed.rows_[Key(n)];
            if (h.size()>=Depth || parsed.rows_.size()>MaxSources) return false;
            h.push_back(std::move(r));
        }
        rows_.swap(parsed.rows_);
        return true;
    }
};
} // namespace fsyn::source_notes
