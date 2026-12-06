#include "MiniTest.h"
#include "ExecutableRootPolicy.h"
#include "UiMirroredTreeMapping.h"
#include "ServerLayoutBinding.h"
#include <filesystem>
#include <windows.h>
using namespace fsyn;
TEST(v8617_executable_directory_scope_is_exact) {
    EXPECT_TRUE(executable_root_policy::SameDirectory(
        L"D:\\MyApp\\FileServer", L"d:/myapp/fileserver/"));
    EXPECT_FALSE(executable_root_policy::SameDirectory(
        L"D:\\MyApp\\FileServer", L"D:\\MyApp\\FileServer2"));
    EXPECT_TRUE(executable_root_policy::LooksLikeIpv4DataFolder(L"192.168.0.97"));
    EXPECT_FALSE(executable_root_policy::LooksLikeIpv4DataFolder(L"Release"));
    EXPECT_FALSE(executable_root_policy::LooksLikeIpv4DataFolder(L"FileServer.exe"));
}
TEST(v8617_each_tree_level_is_mapped_to_correct_server_directory) {
    const auto tree=ui_mirrored_tree::Make("192.168.0.97",L"D:\\MyProject\\Release\\Data",
                        L"192.168.0.97\\D\\MyProject\\Release\\Data");
    REQUIRE_EQ(tree.display.size(),size_t(5));
    EXPECT_EQ(tree.display[1],std::wstring(L"D:"));
    EXPECT_EQ(tree.storage[1],std::wstring(L"192.168.0.97\\D"));
    EXPECT_EQ(tree.storage[2],std::wstring(L"192.168.0.97\\D\\MyProject"));
    EXPECT_EQ(tree.storage[3],std::wstring(L"192.168.0.97\\D\\MyProject\\Release"));
    EXPECT_EQ(tree.storage[4],std::wstring(L"192.168.0.97\\D\\MyProject\\Release\\Data"));
}
TEST(v8617_exe_directory_is_read_only_inspected_without_creating_state) {
    // InspectRoot MUST NOT create a .fsync_state folder.  This test does not
    // activate the real EXE folder because it may contain production binaries.
    wchar_t buf[32768]{};
    const DWORD count=GetModuleFileNameW(nullptr,buf,32768);
    REQUIRE_TRUE(count>0 && count<32768);
    const auto dir=std::filesystem::path(std::wstring(buf,count)).parent_path();
    const auto marker=dir/L".fsync_state"/L"layout_v8614"/L"ACTIVE_V8614";
    std::error_code ec;
    const bool oldMarker=std::filesystem::exists(marker,ec);
    std::string why;
    const auto state=server_layout_binding::detail::InspectRoot(dir.wstring(),why);
    // An ordinary build output directory with EXEs/PDBs and no metadata is
    // permitted. If this directory has a V8.6.14 marker, it's already Active.
    if(!oldMarker && !std::filesystem::exists(dir/L".fsync_state",ec))
        EXPECT_EQ(state,server_layout_binding::detail::RootState::Empty);
    if(oldMarker) EXPECT_EQ(state,server_layout_binding::detail::RootState::Active);
    EXPECT_EQ(std::filesystem::exists(marker,ec),oldMarker);
}
