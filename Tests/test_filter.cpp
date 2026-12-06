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
