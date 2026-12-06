#include "MiniTest.h"
#include "ServerLayoutBinding.h"
#include "ServerDataLayout.h"
#include "FileVersionStore.h"
#include "FileIo.h"
#include "VersionedFileNames.h"
#include "LsmClientKey.h"
#include <windows.h>
#include <filesystem>
#include <vector>
using namespace fsyn;
namespace {
std::wstring NewRoot(const wchar_t* suffix) {
    wchar_t temp[MAX_PATH]{};
    GetTempPathW(MAX_PATH,temp);
    const auto path=std::filesystem::path(temp) /
        (std::wstring(L"FS_V8614_")+suffix+L"_"+std::to_wstring(GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::remove_all(path,ec);
    std::filesystem::create_directories(path,ec);
    return path.wstring();
}
const std::string kIdA="0000000100000000000000010000000000000001";
const std::string kIdB="0000000100000000000000020000000000000002";
}
TEST(v8614_drive_roots_and_metadata_are_identical_subtrees) {
    const auto root=NewRoot(L"drives");
    std::wstring dataD,metaD,dataE,metaE;
    std::string err,nameD;
    REQUIRE_TRUE(server_layout_binding::Prepare(root,"192.168.0.97","ReleaseD",
        L"D:\\Project_Codex\\x64\\Release",dataD,metaD,err,&nameD));
    REQUIRE_TRUE(server_layout_binding::Prepare(root,"192.168.0.97","ReleaseE",
        L"E:\\Project_Codex\\x64\\Release",dataE,metaE,err));
    EXPECT_EQ(dataD,root+L"\\192.168.0.97\\D\\Project_Codex\\x64\\Release");
    EXPECT_EQ(metaD,root+L"\\.fsync_state\\192.168.0.97\\D\\Project_Codex\\x64\\Release");
    EXPECT_EQ(dataE,root+L"\\192.168.0.97\\E\\Project_Codex\\x64\\Release");
    EXPECT_EQ(metaE,root+L"\\.fsync_state\\192.168.0.97\\E\\Project_Codex\\x64\\Release");
    const auto fileD=dataD+L"\\Data\\A.xml";
    const auto fileE=dataE+L"\\Data\\A.xml";
    REQUIRE_TRUE(FileIo::EnsureParentDir(fileD));
    REQUIRE_TRUE(FileIo::EnsureParentDir(fileE));
    VersionPlan d1,d2,e1;
    REQUIRE_TRUE(FileVersionStore::Resolve(root,dataD,fileD,kIdA,d1,metaD));
    EXPECT_EQ(d1.destination,fileD);
    REQUIRE_TRUE(FileIo::WriteAll(fileD,"oldD",4));
    REQUIRE_TRUE(FileVersionStore::Resolve(root,dataD,fileD,kIdB,d2,metaD));
    EXPECT_EQ(d2.destination,NumberedFilePath(fileD,1));
    REQUIRE_TRUE(FileVersionStore::Resolve(root,dataE,fileE,kIdA,e1,metaE));
    EXPECT_EQ(e1.destination,fileE);
    const auto dState=std::filesystem::path(metaD);
    const auto eState=std::filesystem::path(metaE);
    EXPECT_TRUE(std::filesystem::exists(dState));
    EXPECT_TRUE(std::filesystem::exists(eState));
    EXPECT_TRUE(!lsm_client_key::Build(root,dState,L"Data/A.xml").empty());
    EXPECT_NE(lsm_client_key::Build(root,dState,L"Data/A.xml"),
              lsm_client_key::Build(root,eState,L"Data/A.xml"));
    std::wstring bindingRel,bindingSource;
    EXPECT_TRUE(server_layout_binding::Read(server_layout_binding::BindingPath(root,"192.168.0.97",nameD),
          bindingRel,bindingSource));
    EXPECT_EQ(bindingSource,std::wstring(L"D:\\Project_Codex\\x64\\Release"));
    EXPECT_EQ(bindingRel,std::wstring(L"192.168.0.97\\D\\Project_Codex\\x64\\Release"));
}
TEST(v8614_refuse_legacy_metadata_and_corrupted_binding) {
    const auto oldRoot=NewRoot(L"legacy");
    REQUIRE_TRUE(FileIo::EnsureParentDir(oldRoot+L"\\.fsync_state\\layout_v8613\\marker"));
    REQUIRE_TRUE(FileIo::WriteAll(oldRoot+L"\\.fsync_state\\layout_v8613\\marker","old",3));
    std::wstring data,meta;std::string err;
    EXPECT_FALSE(server_layout_binding::Prepare(oldRoot,"192.168.0.97","Release",
        L"D:\\Project_Codex\\x64\\Release",data,meta,err));
    EXPECT_FALSE(std::filesystem::exists(server_layout_binding::BindingPath(oldRoot,"192.168.0.97","Release")));
    const auto newRoot=NewRoot(L"corruption");
    std::string name;
    REQUIRE_TRUE(server_layout_binding::Prepare(newRoot,"192.168.0.97","Release",
        L"D:\\Project_Codex\\x64\\Release",data,meta,err,&name));
    const auto binding=server_layout_binding::BindingPath(newRoot,"192.168.0.97",name);
    REQUIRE_TRUE(FileIo::WriteAll(binding,"invalid",7));
    EXPECT_FALSE(server_layout_binding::Prepare(newRoot,"192.168.0.97","Release",
        L"D:\\Project_Codex\\x64\\Release",data,meta,err));
}
TEST(v8614_refuse_overlapping_data_and_allow_distinct_drives) {
    const auto root=NewRoot(L"collisions");
    std::wstring data,meta;std::string err;
    REQUIRE_TRUE(server_layout_binding::Prepare(root,"192.168.0.97","One",
        L"D:\\Project",data,meta,err));
    EXPECT_FALSE(server_layout_binding::Prepare(root,"192.168.0.97","Two",
        L"D:\\Project\\Release",data,meta,err));
    EXPECT_TRUE(server_layout_binding::Prepare(root,"192.168.0.97","Three",
        L"E:\\Project\\Release",data,meta,err));
    EXPECT_TRUE(server_layout_binding::Prepare(root,"192.168.0.97","One",
        L"F:\\Project",data,meta,err)); // same EXE hint no longer collides
}

TEST(v8614_global_wal_keys_are_distinct_by_drive_and_full_source_path) {
    const auto root=NewRoot(L"lsm_full_key");
    const auto base=std::filesystem::path(root)/L".fsync_state"/L"192.168.0.97";
    const auto d=base/L"D"/L"Project_Codex"/L"x64"/L"Release";
    const auto e=base/L"E"/L"Project_Codex"/L"x64"/L"Release";
    const auto other=base/L"D"/L"NewModel"/L"x64"/L"Release";
    {
        ServerLsmBaselineIndex store(root);
        REQUIRE_TRUE(store.Reserve(d,L"Data\\A.xml",kIdA));
        REQUIRE_TRUE(store.Reserve(e,L"Data\\A.xml",kIdB));
        REQUIRE_TRUE(store.Reserve(other,L"Data\\A.xml",kIdB));
        EXPECT_FALSE(store.Reserve(e,L"Data\\A.xml",kIdA));
        REQUIRE_TRUE(store.CheckpointForTest());
    }
    {
        ServerLsmBaselineIndex store(root);
        std::string result;
        REQUIRE_TRUE(store.Find(d,L"Data\\A.xml",result)); EXPECT_EQ(result,kIdA);
        REQUIRE_TRUE(store.Find(e,L"Data\\A.xml",result)); EXPECT_EQ(result,kIdB);
        REQUIRE_TRUE(store.Find(other,L"Data\\A.xml",result)); EXPECT_EQ(result,kIdB);
    }
}

TEST(v8614_metadata_when_real_client_path_contains_fsync_state_folder) {
    const auto root=NewRoot(L"inner_state_folder");
    std::wstring data,meta;std::string err;
    REQUIRE_TRUE(server_layout_binding::Prepare(root,"192.168.0.98","Inner",
        L"F:\\Project\\.fsync_state\\Release",data,meta,err));
    REQUIRE_TRUE(FileIo::EnsureParentDir(data+L"\\Data\\B.json"));
    VersionPlan plan;
    REQUIRE_TRUE(FileVersionStore::Resolve(root,data,data+L"\\Data\\B.json",kIdA,plan,meta));
    EXPECT_EQ(plan.destination,data+L"\\Data\\B.json");
    // Index is under the OUTER ServerRoot/.fsync_state, not the folder whose
    // name is also .fsync_state in the middle of the Client WatchRoot.
    const auto expected=std::filesystem::path(meta)/L"baseline_v7";
    EXPECT_TRUE(std::filesystem::is_directory(expected));
    const auto wrong=std::filesystem::path(root)/L".fsync_state"/L"192.168.0.98"/
                     L"F"/L"Project"/L".fsync_state"/L".fsync_state";
    EXPECT_FALSE(std::filesystem::exists(wrong));
}
