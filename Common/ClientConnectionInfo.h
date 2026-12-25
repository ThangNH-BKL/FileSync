#pragma once
// Read-only, UI-only session metadata. Persistent storage keys never change.
#include <string>
#include "TransferProgress.h"
#include "ClientHealth.h"
namespace fsyn {
// Server-observed state only: never infer completion from online or a byte count.
// An empty initial inventory is still syncing until TREE_END and spool EOF.
enum class HostSyncState { Syncing, Done, Error };
inline HostSyncState ClassifyHostSync(bool inventoryComplete, bool spoolFinished,
                                     bool outstanding, bool failed) {
    if (!inventoryComplete || !spoolFinished || outstanding) return HostSyncState::Syncing;
    return failed ? HostSyncState::Error : HostSyncState::Done;
}
inline HostSyncState MergeHostSync(HostSyncState a, HostSyncState b) {
    if(a==HostSyncState::Syncing || b==HostSyncState::Syncing) return HostSyncState::Syncing;
    if(a==HostSyncState::Error || b==HostSyncState::Error) return HostSyncState::Error;
    return HostSyncState::Done;
}
enum class HostRowState { Syncing, Done, Error, Paused, Offline };
inline HostRowState HostRowStatus(bool online, bool paused, HostSyncState state) {
    if(paused) return HostRowState::Paused;
    if(!online) return HostRowState::Offline;
    switch(state) {
        case HostSyncState::Done: return HostRowState::Done;
        case HostSyncState::Error: return HostRowState::Error;
        default: return HostRowState::Syncing;
    }
}
inline int HostRowIcon(HostRowState state, bool bright) {
    switch(state) {
        case HostRowState::Syncing: return bright ? 6 : 7;
        case HostRowState::Done: return 0; // steady green check
        case HostRowState::Paused: return 4;
        case HostRowState::Error: return 2;
        default: return 3; // steady dark red/offline
    }
}

// Session-scoped work counts, not a disk inventory or lifetime unique-file count.
// A partial inventory/scheduled buffer is explicitly marked with a plus sign.
struct HostFileProgress {
    uint64_t total = 0;
    uint64_t copied = 0;
    bool known = false;
    bool partial = false;
    uint64_t updated = 0; // committed file transfers, excluding unchanged confirmations
    bool loading = false; // session-local only, until TREE_END
    static HostFileProgress Loading() { return {0,0,false,true,0,true}; }
    static HostFileProgress From(const TransferProgress& p, bool complete) {
        return {p.Total(), p.completed, true, !complete, p.updated};
    }
    std::string Label() const {
        if (loading) return "Loading...";
        if (!known) return "--/--";
        return std::to_string(total) + (partial ? "+/" : "/") + std::to_string(copied);
    }
};

struct QueueInfo {
    uint64_t pending=0,deferred=0,oldestSeconds=0,retries=0;bool known=false;
    std::string Label() const {if(!known)return "--";return std::to_string(pending)+" / "+std::to_string(deferred)+" / "+std::to_string(oldestSeconds)+"s / "+std::to_string(retries);}
};
struct ClientConnectionInfo {
    std::string hostKey;   // Stable source binding key: <peerIP>\\<bindingName>
    std::string ip;        // From accepted socket, not client-supplied HELLO.ip
    std::string watchRoot; // Authenticated HELLO.watchRoot (for display/browse only)
    HostSyncState syncState = HostSyncState::Syncing;
    HostFileProgress files{};
    QueueInfo queue{};
    client_health::Snapshot health{};
    bool centralManaged = false;
    std::string relocatedRoot{}; // display-only; watchRoot remains the durable mapping
};
struct ClientDisconnectInfo {
    ClientConnectionInfo client;
    uint64_t wallSeconds = 0;
};
}
