#include "framework.h"
#include "MiniTest.h"
#include "ClientPresence.h"

using fsyn::ClientPresence;

TEST(client_presence_connect_disconnect_reconnect) {
    ClientPresence statuses;
    statuses.Reconcile({{"192.168.0.97\\ABC", "192.168.0.97"}});
    EXPECT_EQ(statuses.Entries().size(), size_t(1));
    EXPECT_TRUE(statuses.Entries()[0].online);
    statuses.Reconcile({});
    EXPECT_EQ(statuses.Entries().size(), size_t(1));
    EXPECT_FALSE(statuses.Entries()[0].online);
    statuses.Reconcile({{"192.168.0.97\\ABC", "192.168.0.97"}});
    EXPECT_EQ(statuses.Entries().size(), size_t(1));
    EXPECT_TRUE(statuses.Entries()[0].online);
}

TEST(client_presence_same_ip_distinct_client_folders) {
    ClientPresence statuses;
    statuses.Reconcile({
        {"192.168.0.97\\Mini", "192.168.0.97"},
        {"192.168.0.97\\Main", "192.168.0.97"}
    });
    EXPECT_EQ(statuses.Entries().size(), size_t(2));
    statuses.Reconcile({{"192.168.0.97\\Main", "192.168.0.97"}});
    EXPECT_FALSE(statuses.Entries()[0].online);
    EXPECT_TRUE(statuses.Entries()[1].online);
}

TEST(client_presence_ignore_unverified_and_duplicate_sessions) {
    ClientPresence statuses;
    statuses.Reconcile({{"", "192.168.0.97"},
                        {"192.168.0.97\\ABC", "192.168.0.97"},
                        {"192.168.0.97\\ABC", "192.168.0.97"}});
    EXPECT_EQ(statuses.Entries().size(), size_t(1));
    EXPECT_TRUE(statuses.Entries()[0].online);
}

TEST(client_presence_blink_index) {
    EXPECT_EQ(ClientPresence::IconIndex(true, true), 0);
    EXPECT_EQ(ClientPresence::IconIndex(true, false), 1);
    EXPECT_EQ(ClientPresence::IconIndex(false, true), 2);
    EXPECT_EQ(ClientPresence::IconIndex(false, false), 3);
}

TEST(client_presence_records_exact_disconnect_and_final_updated_count) {
    ClientPresence history;
    fsyn::ClientConnectionInfo first{"192.168.0.97\\ABC", "192.168.0.97", "D:\\Source"};
    fsyn::ClientConnectionInfo other{"192.168.0.97\\DEF", "192.168.0.97", "D:\\Other"};
    history.ReconcileDetailed({first, other});
    constexpr uint64_t stoppedAt = 1796960000;
    fsyn::TransferProgress lastProgress;
    lastProgress.completed = 21;
    lastProgress.unchanged = 17;
    lastProgress.updated = 4;
    first.files = fsyn::HostFileProgress::From(lastProgress, true);
    history.ReconcileDetailed({other}); // worker notification has not reached the UI yet
    EXPECT_EQ(history.Entries()[0].offlineSince, uint64_t(0));
    const auto changed = history.ReconcileDetailed({other}, {{first, stoppedAt}});
    EXPECT_EQ(changed.size(), size_t(1));
    EXPECT_EQ(changed[0], size_t(0));
    EXPECT_FALSE(history.Entries()[0].online);
    EXPECT_EQ(history.Entries()[0].offlineSince, stoppedAt);
    EXPECT_EQ(history.Entries()[0].files.updated, uint64_t(4));
    EXPECT_EQ(history.Entries()[0].files.copied, uint64_t(21));
    EXPECT_EQ(history.Entries()[0].watchRoot, std::string("D:\\Source"));
    EXPECT_TRUE(history.Entries()[1].online);

    const auto& entry = history.Entries()[0];
    const ClientPresence::OfflineHistory saved{entry.offlineSince, entry.files};
    ClientPresence restarted;
    restarted.RememberOffline(first.hostKey, first.ip, first.watchRoot,
        ClientPresence::OfflineHistory::Parse(saved.Serialize()));
    restarted.RememberOffline(other.hostKey, other.ip, other.watchRoot);
    restarted.ReconcileDetailed({});
    EXPECT_EQ(restarted.Entries()[0].offlineSince, stoppedAt);
    EXPECT_EQ(restarted.Entries()[0].files.updated, uint64_t(4));
    EXPECT_EQ(restarted.Entries()[1].offlineSince, uint64_t(0));
    auto reconnected = first;
    reconnected.files = {};
    const auto cleared = restarted.ReconcileDetailed({reconnected}, {{first, stoppedAt}});
    EXPECT_EQ(cleared.size(), size_t(1));
    EXPECT_TRUE(restarted.Entries()[0].online);
    EXPECT_EQ(restarted.Entries()[0].offlineSince, uint64_t(0));
    EXPECT_FALSE(restarted.Entries()[0].files.known);
}

TEST(client_presence_loads_only_valid_offline_history) {
    using History = ClientPresence::OfflineHistory;
    for (const auto* invalid : {"", "0", "-1", "999999999999999999999999", "32535216000",
                               "1796960000 1 2 0 0", "1796960000 1 1 2 0", "1796960000 1 1 1 2",
                               "1796960000 1 1 1", "1796960000 1 1 1 0 extra", "1796960000  "}) {
        EXPECT_EQ(History::Parse(invalid).since, uint64_t(0));
    }
    EXPECT_EQ(History::Parse("1796960000").since, uint64_t(1796960000));
    EXPECT_FALSE(History::Parse("1796960000").files.known);
    EXPECT_TRUE(History::Parse("1796960000 6 4 3 1").files.partial);
}
