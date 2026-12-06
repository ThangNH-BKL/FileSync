#include "MiniTest.h"
#include "ServerLayoutBinding.h"
#include "FileIo.h"
#include <filesystem>
#include <thread>
#include <atomic>
#include <vector>
#include <windows.h>
using namespace fsyn;
namespace {
std::wstring FreshTestPath(const wchar_t* suffix, bool create) {
    wchar_t dir[MAX_PATH]{};
    GetTempPathW(MAX_PATH,dir);
    static std::atomic<unsigned> nonce{0};
    const auto file=std::filesystem::path(dir)/
        (L"FS_V8615_"+std::wstring(suffix)+L"_"+
         std::to_wstring(GetCurrentProcessId())+L"_"+
         std::to_wstring(++nonce));
    std::error_code ec;
    if(create) std::filesystem::create_directories(file,ec);
    return file.wstring();
}
}
TEST(v8615_startup_missing_root_created_and_binding_accepts_first_client) {
    auto root=FreshTestPath(L"missing",false);
    std::string err;
    EXPECT_EQ(server_layout_binding::detail::InspectRoot(root,err),
              server_layout_binding::detail::RootState::Missing);
    REQUIRE_TRUE(server_layout_binding::detail::RootActivatedOrFresh(root,err));
    EXPECT_EQ(server_layout_binding::detail::InspectRoot(root,err),
              server_layout_binding::detail::RootState::Active);
    std::wstring physical,meta;
    REQUIRE_TRUE(server_layout_binding::Prepare(root,"192.168.0.97","Release",
        L"D:\\Project_Codex\\x64\\Release",physical,meta,err));
    EXPECT_EQ(physical,root+L"\\192.168.0.97\\D\\Project_Codex\\x64\\Release");
    EXPECT_EQ(meta,root+L"\\.fsync_state\\192.168.0.97\\D\\Project_Codex\\x64\\Release");
    EXPECT_TRUE(server_layout_binding::detail::RootActivatedOrFresh(root,err));
}
TEST(v8615_missing_root_with_trailing_separator_creates_safely) {
    const auto root=FreshTestPath(L"trailing",false);
    const auto withSlash=root+L"\\";
    std::string err;
    EXPECT_EQ(server_layout_binding::detail::InspectRoot(withSlash,err),
              server_layout_binding::detail::RootState::Missing);
    REQUIRE_TRUE(server_layout_binding::detail::RootActivatedOrFresh(withSlash,err));
    EXPECT_EQ(server_layout_binding::detail::InspectRoot(withSlash,err),
              server_layout_binding::detail::RootState::Active);
    EXPECT_TRUE(std::filesystem::exists(std::filesystem::path(root)/L".fsync_state"/
                L"layout_v8614"/L"ACTIVE_V8614"));
}
TEST(v8615_startup_existing_empty_root_and_restart_stable) {
    auto root=FreshTestPath(L"fresh",true);
    std::string err;
    EXPECT_EQ(server_layout_binding::detail::InspectRoot(root,err),
              server_layout_binding::detail::RootState::Empty);
    REQUIRE_TRUE(server_layout_binding::detail::RootActivatedOrFresh(root,err));
    EXPECT_EQ(server_layout_binding::detail::InspectRoot(root,err),
              server_layout_binding::detail::RootState::Active);
    EXPECT_TRUE(server_layout_binding::detail::RootActivatedOrFresh(root,err));
}
TEST(v8615_legacy_data_and_metadata_never_overwritten) {
    for(const bool useMetadata:{false,true}) {
        const auto root=FreshTestPath(useMetadata?L"legacy_meta":L"legacy_data",true);
        const auto data=useMetadata?root+L"\\.fsync_state\\layout_v8613\\marker":
                                    root+L"\\192.168.0.97\\Release\\Data\\A.xml";
        REQUIRE_TRUE(FileIo::EnsureParentDir(data));
        REQUIRE_TRUE(FileIo::WriteAll(data,"keep_me",7));
        std::string err;
        EXPECT_EQ(server_layout_binding::detail::InspectRoot(root,err),
                  server_layout_binding::detail::RootState::Legacy);
        EXPECT_FALSE(server_layout_binding::detail::RootActivatedOrFresh(root,err));
        EXPECT_EQ(std::filesystem::file_size(data),uintmax_t(7));
        EXPECT_FALSE(std::filesystem::exists(
            std::filesystem::path(root)/L".fsync_state"/L"layout_v8614"/L"ACTIVE_V8614"));
    }
}
TEST(v8615_invalid_marker_stays_fail_closed) {
    const auto root=FreshTestPath(L"corrupt",true);
    const auto marker=root+L"\\.fsync_state\\layout_v8614\\ACTIVE_V8614";
    REQUIRE_TRUE(FileIo::EnsureParentDir(marker));
    REQUIRE_TRUE(FileIo::WriteAll(marker,"partial",7));
    std::string err;
    EXPECT_EQ(server_layout_binding::detail::InspectRoot(root,err),
              server_layout_binding::detail::RootState::Invalid);
    EXPECT_FALSE(server_layout_binding::detail::RootActivatedOrFresh(root,err));
}
TEST(v8615_concurrent_first_time_activation_does_not_race) {
    const auto root=FreshTestPath(L"parallel",true);
    std::atomic<unsigned> success{0};
    std::vector<std::thread> workers;
    for(unsigned i=0;i<12;++i) workers.emplace_back([&](){
        std::string err;
        if(server_layout_binding::detail::RootActivatedOrFresh(root,err)) ++success;
    });
    for(auto& t:workers)t.join();
    EXPECT_EQ(success.load(),12u);
}
