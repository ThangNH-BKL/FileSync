#include "framework.h"
#include "MiniTest.h"
#include "ExtensionFilter.h"

using namespace fsyn;

TEST(filter_accept_all) {
    ExtensionFilter f;
    f.Parse("*");
    EXPECT_TRUE(f.AcceptAll());
    EXPECT_TRUE(f.Accept("a.txt"));
    EXPECT_TRUE(f.Accept("no_ext"));
    EXPECT_TRUE(f.Accept("sub\\b.jpg"));
}

TEST(filter_by_ext) {
    ExtensionFilter f;
    f.Parse("*.txt,*.log");
    EXPECT_FALSE(f.AcceptAll());
    EXPECT_TRUE(f.Accept("a.txt"));
    EXPECT_TRUE(f.Accept("dir\\b.TXT"));   // case-insensitive
    EXPECT_TRUE(f.Accept("x.log"));
    EXPECT_FALSE(f.Accept("a.bin"));
    EXPECT_FALSE(f.Accept("no_ext"));
}

TEST(filter_empty_means_all) {
    ExtensionFilter f;
    f.Parse("");
    EXPECT_TRUE(f.AcceptAll());
}

TEST(filter_dot_prefix) {
    ExtensionFilter f;
    f.Parse(".txt,.log");
    EXPECT_TRUE(f.Accept("a.txt"));
    EXPECT_TRUE(f.Accept("a.log"));
    EXPECT_FALSE(f.Accept("a.bin"));
}

#include "LogFolderPolicy.h"
TEST(v8618_excludes_log_even_with_all_extensions) {
    ExtensionFilter f;
    for (const char* spec : {"*", "", "*.rtf,*.txt,*.log"}) {
        f.Parse(spec);
        EXPECT_FALSE(f.Accept("CAMERA_1\\Log\\2026\\11\\a.rtf"));
        EXPECT_FALSE(f.Accept("LOG/a.txt"));
        EXPECT_FALSE(f.Accept("logs/a.log"));
        EXPECT_FALSE(f.Accept("client_conn.log"));
        EXPECT_FALSE(f.Accept("client_conn.log.old"));
        EXPECT_TRUE(f.Accept("NG_log/a.rtf"));
        EXPECT_TRUE(f.Accept("LogBackup/a.log"));
    }
    EXPECT_TRUE(log_folder::ExcludedDirectory(L"D:\\Log\\Release"));
    EXPECT_FALSE(log_folder::ExcludedDirectory(L"D:\\NG_log\\Release"));
    FileEventMsg ev{};ev.action=FileAction::Renamed;
    ev.relPath="Log/a.txt";ev.newRelPath="Data/a.txt";
    EXPECT_TRUE(log_folder::NormalizeEvent(ev));
    EXPECT_EQ(ev.action,FileAction::Created);
    EXPECT_EQ(ev.relPath,std::string("Data/a.txt"));
    ev.action=FileAction::Renamed;ev.newRelPath="Log/a.txt";
    EXPECT_FALSE(log_folder::NormalizeEvent(ev));
}

TEST(sync_excludes_folder_markers_recursively) {
    ExtensionFilter filter;
    filter.Parse("*");
    REQUIRE_TRUE(filter.SetFolderSpec("Data, NG_Log"));
    EXPECT_FALSE(filter.Accept("_MEI107922/Data/result.xml"));
    EXPECT_FALSE(filter.Accept("Data/nested/run_mEi123/result.xml"));
    EXPECT_FALSE(filter.Accept("NG_Log\\.Collector\\result.xml"));
    EXPECT_FALSE(filter.Accept("Data/cache.collector.old/result.xml"));
    EXPECT_TRUE(filter.Accept("Data/result_ME.xml"));
    EXPECT_TRUE(filter.Accept("NG_Log/result.collector.xml"));
    EXPECT_TRUE(filter.Accept("Data/collector/result.xml"));
    EXPECT_TRUE(log_folder::ExcludedSyncDirectory(L"Data\\run_MeI123"));
    EXPECT_TRUE(log_folder::ExcludedSyncDirectory(L"test.COLLECTor.old"));
    EXPECT_FALSE(log_folder::ExcludedSyncDirectory(L"Data\\collector"));

    FileEventMsg move{};
    move.action = FileAction::Renamed;
    move.relPath = "Data/session.collector/result.xml";
    move.newRelPath = "Data/result.xml";
    REQUIRE_TRUE(log_folder::NormalizeEvent(move));
    EXPECT_EQ(move.action, FileAction::Created);
    EXPECT_EQ(move.relPath, std::string("Data/result.xml"));
    move.action = FileAction::Renamed;
    move.newRelPath = "Data/_MEI123/result.xml";
    EXPECT_FALSE(log_folder::NormalizeEvent(move));
}

TEST(v8629_skip_log_checkbox_policy_and_ack) {
    ExtensionFilter f; f.Parse("*");
    EXPECT_TRUE(f.Accept("outside.LOG"));
    f.SetSkipLog(true);
    EXPECT_FALSE(f.Accept("outside.LOG"));
    EXPECT_TRUE(f.Accept("Folder.log/data.xml"));
    EXPECT_FALSE(f.Accept("client_conn.log"));
    EXPECT_FALSE(f.Accept("Logs/data.xml"));
    HelloAckMsg a{}; a.ok=1; a.serverTimeMs=10; a.skipLogFiles=1;
    std::vector<uint8_t> bytes;
    REQUIRE_TRUE(Marshal(a,bytes)); REQUIRE_EQ(bytes.size(),size_t(13));
    HelloAckMsg b{}; REQUIRE_TRUE(Unmarshal(bytes.data(),static_cast<uint32_t>(bytes.size()),b));
    EXPECT_EQ(b.skipLogFiles,uint8_t(1));
    bytes[9]=2; EXPECT_FALSE(Unmarshal(bytes.data(),static_cast<uint32_t>(bytes.size()),b));
    f.SetSkipLog(false); EXPECT_TRUE(f.Accept("outside.LOG"));
}

TEST(folder_filter_matches_ancestors_and_file_types) {
    ExtensionFilter filter;
    filter.Parse("*.xml");
    REQUIRE_TRUE(filter.SetFolderSpec(u8" Data , \u1ea2nh ; Photos "));
    EXPECT_TRUE(filter.Accept("data/1.XML"));
    EXPECT_TRUE(filter.Accept("camera\\DATA\\nested\\1.xml"));
    EXPECT_TRUE(filter.Accept(u8"source/\u1ea3NH/1.xml"));
    EXPECT_TRUE(filter.Accept("Photos/1.xml"));
    EXPECT_FALSE(filter.Accept("DataBackup/1.xml"));
    EXPECT_FALSE(filter.Accept("Data.xml"));
    EXPECT_FALSE(filter.Accept("Data/1.json"));
    EXPECT_FALSE(filter.Accept("Data/Logs/1.xml"));
    EXPECT_FALSE(filter.SetFolderSpec("   "));
    EXPECT_FALSE(filter.SetFolderSpec("Data,"));
    EXPECT_FALSE(filter.SetFolderSpec(".."));
    EXPECT_FALSE(filter.SetFolderSpec("D:\\Data"));
    EXPECT_FALSE(filter.SetFolderSpec("Data*"));
    EXPECT_FALSE(filter.SetFolderSpec("Data/Nested"));
    EXPECT_FALSE(filter.SetFolderSpec(std::string(4097, 'x')));
    EXPECT_FALSE(filter.SetFolderSpec(std::string("\xC3", 1)));
    EXPECT_TRUE(filter.Accept("Data/1.xml"));
    EXPECT_FALSE(filter.Accept("Other/1.xml"));
    REQUIRE_TRUE(filter.SetFolderSpec(""));
    EXPECT_TRUE(filter.Accept("Other/1.xml"));
}

TEST(folder_filter_optional_handshake_field) {
    HelloAckMsg message{};
    message.ok = 1;
    std::vector<uint8_t> wire;
    REQUIRE_TRUE(Marshal(message, wire));
    EXPECT_EQ(wire.size(), size_t(13)); // unchanged when OFF
    HelloAckMsg result{};
    message.folderSpec = u8"Data,\u1ea2nh";
    REQUIRE_TRUE(Marshal(message, wire));
    REQUIRE_TRUE(Unmarshal(wire.data(), static_cast<uint32_t>(wire.size()), result));
    EXPECT_EQ(result.folderSpec, message.folderSpec);
    wire.pop_back();
    EXPECT_FALSE(Unmarshal(wire.data(), static_cast<uint32_t>(wire.size()), result));
    message.folderSpec = std::string(4097, 'x');
    EXPECT_FALSE(Marshal(message, wire));
    message.folderSpec.clear();
    REQUIRE_TRUE(Marshal(message, wire));
    REQUIRE_TRUE(Unmarshal(wire.data(), static_cast<uint32_t>(wire.size()), result));
    EXPECT_TRUE(result.folderSpec.empty()); // OFF clears previous session policy
}

TEST(named_exclusions_use_exact_folder_components_and_file_names) {
    ExtensionFilter filter;
    filter.Parse("*.txt");
    REQUIRE_TRUE(filter.SetExclusionSpecs(u8"cache, \u1ea2nh", "draft.txt; export.txt"));
    EXPECT_TRUE(filter.IsExcludedFolderName(L"CaChE"));
    EXPECT_FALSE(filter.IsExcludedFolderName(L"CacheBackup"));
    EXPECT_FALSE(filter.Accept("parent\\CaChE\\nested\\good.txt"));
    EXPECT_FALSE(filter.Accept(u8"parent/\u1ea3NH/good.txt"));
    EXPECT_FALSE(filter.Accept("Draft.TXT"));
    EXPECT_FALSE(filter.Accept("nested/export.TXT"));
    EXPECT_TRUE(filter.Accept("CacheBackup/good.txt"));
    EXPECT_TRUE(filter.Accept("nested/draft.txt.bak.txt"));
    EXPECT_TRUE(filter.Accept("draft.txt/good.txt"));
    EXPECT_TRUE(filter.Accept("cache.txt"));
    EXPECT_FALSE(filter.Accept("nested/good.csv"));
    REQUIRE_TRUE(filter.SetFolderSpec("parent,cache"));
    EXPECT_TRUE(filter.Accept("parent/good.txt"));
    EXPECT_FALSE(filter.Accept("cache/good.txt"));
    EXPECT_FALSE(filter.Accept("parent/draft.txt"));
    EXPECT_FALSE(filter.SetExclusionSpecs("other", "bad*.txt"));
    EXPECT_FALSE(filter.SetExclusionSpecs("C:\\folder", "good.txt"));
    EXPECT_FALSE(filter.Accept("parent/cache/good.txt")); // atomic validation retained prior rules
    REQUIRE_TRUE(filter.SetExclusionSpecs("", "draft.txt"));
    EXPECT_TRUE(filter.Accept("cache/good.txt"));
    EXPECT_FALSE(filter.Accept("parent/draft.txt"));
    REQUIRE_TRUE(filter.SetExclusionSpecs("cache", ""));
    EXPECT_FALSE(filter.Accept("cache/good.txt"));
    EXPECT_TRUE(filter.Accept("parent/draft.txt"));
}

TEST(named_exclusion_handshake_supports_enabled_and_disabled_lists) {
    HelloAckMsg ack{}, received{};
    ack.ok = 1;
    ack.excludedFiles = "draft.txt";
    std::vector<uint8_t> wire;
    REQUIRE_TRUE(Marshal(ack, wire));
    REQUIRE_TRUE(Unmarshal(wire.data(), static_cast<uint32_t>(wire.size()), received));
    EXPECT_TRUE(received.folderSpec.empty());
    EXPECT_TRUE(received.excludedFolders.empty());
    EXPECT_EQ(received.excludedFiles, ack.excludedFiles);
    ack.folderSpec = "Data";
    ack.excludedFolders = "Cache";
    REQUIRE_TRUE(Marshal(ack, wire));
    REQUIRE_TRUE(Unmarshal(wire.data(), static_cast<uint32_t>(wire.size()), received));
    EXPECT_EQ(received.folderSpec, ack.folderSpec);
    EXPECT_EQ(received.excludedFolders, ack.excludedFolders);
    wire.pop_back();
    EXPECT_FALSE(Unmarshal(wire.data(), static_cast<uint32_t>(wire.size()), received));
    ack.excludedFolders = std::string(4097, 'x');
    EXPECT_FALSE(Marshal(ack, wire));
    ack.excludedFolders.clear();
    ack.excludedFiles.clear();
    REQUIRE_TRUE(Marshal(ack, wire));
    REQUIRE_TRUE(Unmarshal(wire.data(), static_cast<uint32_t>(wire.size()), received));
    EXPECT_TRUE(received.excludedFiles.empty());
    EXPECT_TRUE(received.excludedFolders.empty());
}
