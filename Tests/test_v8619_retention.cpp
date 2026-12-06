#include "MiniTest.h"
#include "ServerRetention.h"
#include <thread>
#include <filesystem>
using namespace fsyn;
namespace {
struct RetentionFixture {
    std::filesystem::path root;
    RetentionFixture() {
        wchar_t temp[MAX_PATH]{};
        if(!GetTempPathW(MAX_PATH,temp))return;
        root=std::filesystem::path(temp)/(L"FS_RETENTION_V8619_"+
            std::to_wstring(GetCurrentProcessId())+L"_"+std::to_wstring(GetTickCount64()));
        std::error_code ec;std::filesystem::create_directory(root,ec);
        if(ec)root.clear();
    }
    ~RetentionFixture(){if(!root.empty()){std::error_code ec;std::filesystem::remove_all(root,ec);}}
};
FILETIME Ft(std::uint64_t t){FILETIME v{};v.dwLowDateTime=static_cast<DWORD>(t);v.dwHighDateTime=static_cast<DWORD>(t>>32);return v;}
void WriteAged(const std::filesystem::path& p,std::uint64_t age) {
    REQUIRE_TRUE(FileIo::EnsureParentDir(p.wstring()));
    REQUIRE_TRUE(FileIo::WriteAll(p.wstring(),"test",4));
    UniqueHandle h(CreateFileW(p.wstring().c_str(),FILE_WRITE_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,
        nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
    REQUIRE_TRUE(h && h.get()!=INVALID_HANDLE_VALUE);
    const auto t=Ft(retention::Now()-age);
    REQUIRE_TRUE(SetFileTime(h.get(),&t,nullptr,&t)!=FALSE);
}
}
TEST(v8619_retention_sweep_only_bound_data_preserves_active_files_and_metadata) {
    RetentionFixture f;REQUIRE_TRUE(!f.root.empty());
    const auto root=f.root.wstring();
    std::wstring physical,meta;std::string err,name;
    REQUIRE_TRUE(server_layout_binding::Prepare(root,"192.168.0.97","Release",
        L"D:\\Project\\Release",physical,meta,err,&name));
    const std::filesystem::path data(physical);
    auto old=data/L"Data"/L"A.rtf", fresh=data/L"Data"/L"B.rtf";
    auto oldVersion=data/L"Data"/L"A (1).rtf", stage=data/L"Data"/L"A.rtf.fsync.v5.tmp";
    auto oldLog=data/L"Log"/L"old.txt";
    auto metadata=std::filesystem::path(meta)/L"baseline_v7"/L"fake.bin";
    auto unrelated=f.root/L"FileServer.exe", unbound=f.root/L"192.168.0.98"/L"D"/L"Other"/L"old.rtf";
    constexpr auto days=retention::kSevenDays;
    for(const auto& x:{old,oldVersion,stage,oldLog,metadata,unrelated,unbound}) WriteAged(x,days+days/7);
    WriteAged(fresh,days-days/7);
    // Shared lock represents a session actively using a base on this IP.
    std::atomic<bool> stop{false};retention::SweepStats held{};
    std::shared_lock<std::shared_mutex> lease(retention::TransferGates::ForIp("192.168.0.97"));
    std::thread worker([&]{retention::Sweeper s(root,stop,nullptr);held=s.Run();});
    worker.join();
    EXPECT_EQ(held.deleted,0ull);EXPECT_EQ(held.busy,3ull);
    EXPECT_TRUE(std::filesystem::exists(old));lease.unlock();
    // File with an external write handle cannot be removed; no forced unlock.
    UniqueHandle writer(CreateFileW(old.wstring().c_str(),GENERIC_WRITE,FILE_SHARE_READ,
        nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
    REQUIRE_TRUE(writer && writer.get()!=INVALID_HANDLE_VALUE);
    retention::Sweeper sweep(root,stop,nullptr);const auto s=sweep.Run();
    EXPECT_EQ(s.deleted,2ull);EXPECT_EQ(s.bytes,8ull);EXPECT_TRUE(s.failed>=1);
    EXPECT_TRUE(std::filesystem::exists(old));EXPECT_FALSE(std::filesystem::exists(oldVersion));
    EXPECT_FALSE(std::filesystem::exists(oldLog));
    EXPECT_TRUE(std::filesystem::exists(fresh));EXPECT_TRUE(std::filesystem::exists(stage));
    EXPECT_TRUE(std::filesystem::exists(metadata));EXPECT_TRUE(std::filesystem::exists(unrelated));
    EXPECT_TRUE(std::filesystem::exists(unbound));
    writer.reset();
    const auto retry=sweep.Run();EXPECT_EQ(retry.deleted,1ull);
    EXPECT_FALSE(std::filesystem::exists(old));
    EXPECT_TRUE(std::filesystem::exists(server_layout_binding::BindingPath(root,"192.168.0.97",name)));
}
TEST(v8619_retention_stamp_and_stop) {
    RetentionFixture f;REQUIRE_TRUE(!f.root.empty());
    std::wstring data,meta;std::string err;
    REQUIRE_TRUE(server_layout_binding::Prepare(f.root.wstring(),"192.168.0.98","Main",
        L"E:\\Project\\Main",data,meta,err));
    const auto path=std::filesystem::path(data)/L"saved.rtf";
    WriteAged(path,retention::kSevenDays+10000000ull);
    REQUIRE_TRUE(retention::StampStage(path.wstring()));
    std::atomic<bool> stop{false};retention::Sweeper s(f.root.wstring(),stop,nullptr);
    EXPECT_EQ(s.Run().deleted,0ull);EXPECT_TRUE(std::filesystem::exists(path));
    WriteAged(path,retention::kSevenDays+10000000ull);
    stop=true;EXPECT_EQ(s.Run().deleted,0ull);EXPECT_TRUE(std::filesystem::exists(path));
}
TEST(v8619_retention_bad_binding_fails_closed) {
    RetentionFixture f;REQUIRE_TRUE(!f.root.empty());
    std::wstring data,meta;std::string err,name;
    REQUIRE_TRUE(server_layout_binding::Prepare(f.root.wstring(),"192.168.0.99","Main",
        L"F:\\Project\\Main",data,meta,err,&name));
    const auto path=std::filesystem::path(data)/L"saved.rtf";
    WriteAged(path,retention::kSevenDays+10000000ull);
    const auto binding=server_layout_binding::BindingPath(f.root.wstring(),"192.168.0.99",name);
    REQUIRE_TRUE(FileIo::WriteAll(binding,"broken",6));
    std::atomic<bool> stop{false};retention::Sweeper s(f.root.wstring(),stop,nullptr);
    const auto r=s.Run();EXPECT_TRUE(r.failed>=1);EXPECT_EQ(r.deleted,0ull);
    EXPECT_TRUE(std::filesystem::exists(path));
}

TEST(v8619_retention_multiple_drives_readonly_and_hardlinks) {
    RetentionFixture f;REQUIRE_TRUE(!f.root.empty());
    std::wstring d,e,meta;std::string err;
    REQUIRE_TRUE(server_layout_binding::Prepare(f.root.wstring(),"192.168.0.100","D_App",
        L"D:\\Project\\Main",d,meta,err));
    REQUIRE_TRUE(server_layout_binding::Prepare(f.root.wstring(),"192.168.0.100","E_App",
        L"E:\\Project\\Main",e,meta,err));
    const auto oldD=std::filesystem::path(d)/L"A.rtf",oldE=std::filesystem::path(e)/L"A.rtf";
    const auto readOnly=std::filesystem::path(d)/L"ReadOnly.rtf";
    const auto linked=std::filesystem::path(d)/L"Link.rtf", external=f.root/L"outside.rtf";
    for(const auto& p:{oldD,oldE,readOnly,external}) WriteAged(p,retention::kSevenDays+10000000ull);
    REQUIRE_TRUE(SetFileAttributesW(readOnly.wstring().c_str(),FILE_ATTRIBUTE_READONLY)!=FALSE);
    const bool hasLink=CreateHardLinkW(linked.wstring().c_str(),external.wstring().c_str(),nullptr)!=FALSE;
    std::atomic<bool> stop{false};retention::Sweeper s(f.root.wstring(),stop,nullptr);
    EXPECT_EQ(s.Run().deleted,2ull);
    EXPECT_FALSE(std::filesystem::exists(oldD));EXPECT_FALSE(std::filesystem::exists(oldE));
    EXPECT_TRUE(std::filesystem::exists(readOnly));EXPECT_TRUE(std::filesystem::exists(external));
    if(hasLink)EXPECT_TRUE(std::filesystem::exists(linked));
    SetFileAttributesW(readOnly.wstring().c_str(),FILE_ATTRIBUTE_NORMAL);
}

// Actual FileVersionStore and retention history interaction on Windows.
#include "FileVersionStore.h"
#include "RetentionHistory.h"
TEST(v8620_durable_history_for_aged_committed_generation) {
    RetentionFixture f;REQUIRE_TRUE(!f.root.empty());
    const auto root=f.root.wstring();
    std::wstring data,meta;std::string err;
    REQUIRE_TRUE(server_layout_binding::Prepare(root,"192.168.0.97","App",
        L"D:\\Project\\App",data,meta,err));
    const auto logical=data+L"\\Data\\A.txt";
    const std::string old(40,'a'),fresh(40,'b'),never(40,'c');
    VersionPlan first,second,pending;
    REQUIRE_TRUE(FileVersionStore::Resolve(root,data,logical,old,first,meta));
    WriteAged(first.destination,retention::kSevenDays+10000000ull);
    REQUIRE_TRUE(FileVersionStore::Resolve(root,data,logical,fresh,second,meta));
    WriteAged(second.destination,retention::kSevenDays+10000000ull);
    REQUIRE_TRUE(FileVersionStore::Resolve(root,data,data+L"\\Data\\never.txt",never,pending,meta));
    std::string resolved;
    REQUIRE_TRUE(FileVersionStore::ExistingPhysicalIdentity(root,data,first.destination,resolved));
    EXPECT_EQ(resolved,old);
    REQUIRE_TRUE(FileVersionStore::ExistingPhysicalIdentity(root,data,second.destination,resolved));
    EXPECT_EQ(resolved,fresh);
    std::atomic<bool> stop{false};bool known=false;
    {
        retention_history::History history(f.root);REQUIRE_TRUE(history.Ready());
        retention::Sweeper s(root,stop,nullptr,[&](const std::wstring& source,const std::wstring& physical){
            std::string id;return FileVersionStore::ExistingPhysicalIdentity(root,source,physical,id)&&history.Remember(physical,id);
        });
        EXPECT_EQ(s.Run().deleted,2ull);
        EXPECT_FALSE(std::filesystem::exists(first.destination));
        EXPECT_FALSE(std::filesystem::exists(second.destination));
        REQUIRE_TRUE(history.Known(first.destination,old,known));EXPECT_TRUE(known);
        REQUIRE_TRUE(history.Known(second.destination,fresh,known));EXPECT_TRUE(known);
        REQUIRE_TRUE(history.Known(pending.destination,never,known));EXPECT_FALSE(known);
    }
    {retention_history::History history(f.root);REQUIRE_TRUE(history.Ready());
     REQUIRE_TRUE(history.Known(first.destination,old,known));EXPECT_TRUE(known);}
    VersionPlan recreated;
    REQUIRE_TRUE(FileVersionStore::Resolve(root,data,logical,never,recreated,meta));
    EXPECT_NE(recreated.destination,first.destination);EXPECT_NE(recreated.destination,second.destination);
}
