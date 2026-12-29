#include "MiniTest.h"
#include "SyncQueue.h"
#include <string>

TEST(syncqueue_overflow_requires_reconciliation) {
    fsyn::SyncQueue q;
    fsyn::FileEventMsg ev;
    ev.action = fsyn::FileAction::Created;
    for (size_t i = 0; i < fsyn::SyncQueue::kMax + 5; ++i) {
        ev.relPath = "event" + std::to_string(i);
        q.Push(ev);
    }
    EXPECT_TRUE(q.Overflowed());
    EXPECT_EQ(q.Size(), fsyn::SyncQueue::kMax);
    EXPECT_TRUE(q.ConsumeOverflow());
    EXPECT_FALSE(q.Overflowed());
    EXPECT_FALSE(q.ConsumeOverflow());
}

TEST(syncqueue_rename_then_recreate_keeps_both_targets) {
    fsyn::SyncQueue q;
    fsyn::FileEventMsg ev{};
    ev.action=fsyn::FileAction::Renamed;
    ev.relPath="A.csv";ev.newRelPath="B.csv";q.Push(ev);
    ev.action=fsyn::FileAction::Created;ev.newRelPath.clear();q.Push(ev);
    std::vector<fsyn::FileEventMsg> out;
    REQUIRE_TRUE(q.PopAll(out));
    REQUIRE_EQ(out.size(),size_t(2));
    EXPECT_EQ(out[0].newRelPath,std::string("B.csv"));
    EXPECT_EQ(out[1].relPath,std::string("A.csv"));
}
