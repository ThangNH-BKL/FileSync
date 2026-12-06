#include "MiniTest.h"
#include "ServerLayoutBinding.h"
#include "FileIo.h"
#include <windows.h>
#include <filesystem>
#include <atomic>
using namespace fsyn;
namespace {
std::wstring TestRootV8616(const wchar_t* label) {
    wchar_t temporary[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH,temporary)) return {};
    static std::atomic<unsigned> serial{0};
    auto path=std::filesystem::path(temporary) /
        (std::wstring(L"FS_V8616_")+label+L"_"+
         std::to_wstring(GetCurrentProcessId())+L"_"+
         std::to_wstring(++serial));
    std::error_code ec;
    std::filesystem::create_directories(path,ec);
    return ec ? L"" : path.wstring();
}
}
TEST(v8616_first_connection_creates_missing_binding_folder) {
    // Regression: the V8.6.15 log from 2026-11-26 accepted the fresh root,
    // then rejected the very first HELLO with 'cannot inspect binding directory'.
    const auto root=TestRootV8616(L"first");
    REQUIRE_TRUE(!root.empty());
    std::string err;
    REQUIRE_TRUE(server_layout_binding::detail::RootActivatedOrFresh(root,err));
    const std::wstring firstParent=(std::filesystem::path(root)/L".fsync_state"/
        L"layout_v8614"/L"192.168.0.97").wstring();
    // Exactly like a new ServerRoot just after V8615_SERVERROOT_READY.
    EXPECT_EQ(GetFileAttributesW(firstParent.c_str()),INVALID_FILE_ATTRIBUTES);
    std::wstring physical,meta;
    std::string name;
    REQUIRE_TRUE(server_layout_binding::Prepare(root,"192.168.0.97","Release",
        L"D:\\Project_Codex\\x64\\Release",physical,meta,err,&name));
    EXPECT_TRUE(std::filesystem::is_directory(firstParent));
    EXPECT_TRUE(std::filesystem::is_regular_file(server_layout_binding::BindingPath(
        root,"192.168.0.97",name)));
    EXPECT_EQ(physical,root+L"\\192.168.0.97\\D\\Project_Codex\\x64\\Release");
    EXPECT_EQ(meta,root+L"\\.fsync_state\\192.168.0.97\\D\\Project_Codex\\x64\\Release");
    // Reconnect and restart path: the previously written binding is accepted.
    REQUIRE_TRUE(server_layout_binding::Prepare(root,"192.168.0.97","Release",
        L"D:\\Project_Codex\\x64\\Release",physical,meta,err));
}
TEST(v8616_second_hostkey_and_other_drive_admitted_no_collision) {
    const auto root=TestRootV8616(L"two_hosts");
    REQUIRE_TRUE(!root.empty());
    std::wstring physical,meta;
    std::string err;
    REQUIRE_TRUE(server_layout_binding::Prepare(root,"192.168.0.97","Release",
        L"D:\\Project_Codex\\x64\\Release",physical,meta,err));
    REQUIRE_TRUE(server_layout_binding::Prepare(root,"192.168.0.97","5.MCN5_T_OIS_EVT1.1_Main_261109",
        L"E:\\Factory\\Main",physical,meta,err));
    EXPECT_EQ(physical,root+L"\\192.168.0.97\\E\\Factory\\Main");
    EXPECT_FALSE(server_layout_binding::Prepare(root,"192.168.0.97","Conflict",
        L"D:\\Project_Codex\\x64\\Release\\Data",physical,meta,err));
    EXPECT_TRUE(err.find("overlapping")!=std::string::npos);
}
TEST(v8616_parent_is_file_does_not_bypass_security) {
    const auto root=TestRootV8616(L"file_parent");
    REQUIRE_TRUE(!root.empty());
    std::string err;
    REQUIRE_TRUE(server_layout_binding::detail::RootActivatedOrFresh(root,err));
    const auto file=(std::filesystem::path(root)/L".fsync_state"/
        L"layout_v8614"/L"192.168.0.97").wstring();
    REQUIRE_TRUE(FileIo::EnsureParentDir(file));
    REQUIRE_TRUE(FileIo::WriteAll(file,"bad",3));
    std::wstring physical,meta;
    EXPECT_FALSE(server_layout_binding::Prepare(root,"192.168.0.97","Release",
        L"D:\\Project_Codex\\x64\\Release",physical,meta,err));
    EXPECT_TRUE(err.find("unsafe binding directory")!=std::string::npos);
    // A corrupt path must not cause deletion or a new binding to be published.
    EXPECT_TRUE(std::filesystem::is_regular_file(file));
}

TEST(v8630_four_sources_preserve_legacy_binding_and_data) {
    using namespace fsyn::server_layout_binding;
    const auto root=TestRootV8616(L"multisource");
    REQUIRE_TRUE(!root.empty());
    const std::string ip="107.120.26.197",leaf="1.WIDE_Only_Preview_260810";
    const std::wstring b7=L"D:\\NEWMODEL\\9.KSH5_TELE_OIS30_EVT1.1_MINI_BUILD7_261030\\1.WIDE_Only_Preview_260810";
    const std::wstring b8=L"D:\\NEWMODEL\\9.KSH5_TELE_DUAL_OIS30_EVT1.1_MAIN_BUILD8_261119\\1.WIDE_Only_Preview_260810";
    const std::wstring b9=L"E:\\Other\\1.WIDE_Only_Preview_260810",b10=L"D:\\Other\\1.WIDE_Only_Preview_260810";
    std::string err,name;
    std::wstring data,meta,relative,bound;
    REQUIRE_TRUE(detail::RootActivatedOrFresh(root,err));
    REQUIRE_TRUE(server_data_layout::DataRelative(ip,b7,relative));
    const auto oldBinding=BindingPath(root,ip,leaf);
    const auto oldBytes=Serialize(relative,b7);
    REQUIRE_TRUE(detail::DurableCreate(oldBinding,oldBytes));
    REQUIRE_TRUE(Prepare(root,ip,leaf,b7,data,meta,err,&name,&bound));
    EXPECT_EQ(name,leaf);EXPECT_EQ(bound,b7);
    const auto oldData=data+L"\\A.xml",oldMeta=meta+L"\\baseline_v7\\keep.bin";
    REQUIRE_TRUE(FileIo::EnsureParentDir(oldData));REQUIRE_TRUE(FileIo::WriteAll(oldData,"B7",2));
    REQUIRE_TRUE(FileIo::EnsureParentDir(oldMeta));REQUIRE_TRUE(FileIo::WriteAll(oldMeta,"keep",4));
    std::vector<std::string> names{leaf};
    for(const auto& watch:{b8,b9,b10}) {
        REQUIRE_TRUE(Prepare(root,ip,leaf,watch,data,meta,err,&name));
        REQUIRE_TRUE(server_data_layout::DataRelative(ip,watch,relative));
        EXPECT_EQ(name,SourceBindingName(relative));EXPECT_EQ(name.size(),size_t(68));
        EXPECT_TRUE(name.compare(0,4,"src_")==0);
        for(const auto& prior:names)EXPECT_NE(name,prior);
        names.push_back(name);
        EXPECT_EQ(data,(std::filesystem::path(root)/relative).wstring());
        EXPECT_EQ(meta,(std::filesystem::path(root)/L".fsync_state"/relative).wstring());
        REQUIRE_TRUE(FileIo::EnsureParentDir(data+L"\\A.xml"));
        REQUIRE_TRUE(FileIo::WriteAll(data+L"\\A.xml",name.data(),static_cast<DWORD>(name.size())));
        const auto firstName=name;
        REQUIRE_TRUE(Prepare(root,ip,"different-exe-name",watch+L"\\",data,meta,err,&name));
        EXPECT_EQ(name,firstName);
    }
    auto variant=server_data_layout::NormalizeComparable(b7);for(auto& c:variant)if(c==L'\\')c=L'/';
    REQUIRE_TRUE(Prepare(root,ip,"other-exe",variant,data,meta,err,&name,&bound));
    EXPECT_EQ(name,leaf);EXPECT_EQ(bound,b7);
    EXPECT_FALSE(Prepare(root,ip,leaf,b7+L"\\Data",data,meta,err));
    EXPECT_TRUE(err.find("overlapping")!=std::string::npos);
    EXPECT_FALSE(Prepare(root,ip,leaf,L"D:\\NEWMODEL",data,meta,err));
    REQUIRE_TRUE(Prepare(root,"107.120.26.198",leaf,b7,data,meta,err,&name));
    std::string bytes;
    REQUIRE_TRUE(detail::ReadBytes(oldBinding,bytes));EXPECT_EQ(bytes,oldBytes);
    REQUIRE_TRUE(detail::ReadBytes(oldData,bytes));EXPECT_EQ(bytes,std::string("B7"));
    REQUIRE_TRUE(detail::ReadBytes(oldMeta,bytes));EXPECT_EQ(bytes,std::string("keep"));
    // Legacy corrupt records must still fail closed, not be bypassed by a new hash.
    REQUIRE_TRUE(FileIo::WriteAll(oldBinding,"broken",6));
    EXPECT_FALSE(Prepare(root,ip,leaf,b8,data,meta,err));
    EXPECT_TRUE(err.find("corrupt")!=std::string::npos);
    std::error_code ec;std::filesystem::remove_all(root,ec);
}

TEST(v8630_unicode_aliases_duplicate_record_and_unbound_data) {
    using namespace fsyn::server_layout_binding;
    const auto root=TestRootV8616(L"unicode");REQUIRE_TRUE(!root.empty());
    std::wstring data,meta,relative,bound;std::string err,name,firstName;
    const std::string ip="192.168.0.97";
    const std::wstring a=L"D:\\Model_\u00c9\\Release",alias=L"d:/model_\u00e9/release/";
    REQUIRE_TRUE(Prepare(root,ip,"Release",a,data,meta,err,&firstName));
    REQUIRE_TRUE(Prepare(root,ip,"Release",alias,data,meta,err,&name,&bound));
    EXPECT_EQ(firstName,name);EXPECT_EQ(bound,a);
    REQUIRE_TRUE(server_data_layout::DataRelative(ip,L"E:\\Unbound",relative));
    REQUIRE_TRUE(FileIo::EnsureParentDir((std::filesystem::path(root)/relative/L"A.xml").wstring()));
    EXPECT_FALSE(Prepare(root,ip,"Unbound",L"E:\\Unbound",data,meta,err));
    EXPECT_TRUE(err.find("unbound")!=std::string::npos);
    REQUIRE_TRUE(server_data_layout::DataRelative(ip,a,relative));
    REQUIRE_TRUE(detail::DurableCreate(BindingPath(root,ip,"duplicate"),Serialize(relative,a)));
    EXPECT_FALSE(Prepare(root,ip,"Release",a,data,meta,err));
    EXPECT_TRUE(err.find("duplicate")!=std::string::npos);
    std::error_code ec;std::filesystem::remove_all(root,ec);
}
