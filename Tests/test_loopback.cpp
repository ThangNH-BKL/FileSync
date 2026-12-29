#include "framework.h"
#include "MiniTest.h"
#include "ServerEngine.h"
#include "ClientEngine.h"
#include "Callbacks.h"
#include "Util.h"
#include "ServerDataLayout.h"
#include "PerfDiagnostics.h"
#include "FastUnchangedFile.h"
#include "ExitAuthorization.h"
#include "Logger.h"
#include "FileVersionStore.h"
#include "FrameCodec.h"
#include "LatestOnlyRelayPolicy.h"
#include "ClientHealth.h"
#include "Watcher.h"
#include "ServerFileTimes.h"
#include "SourceRootGuard.h"
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>
#include <mutex>
#include <chrono>
#include <functional>
#include <atomic>

using namespace fsyn;
namespace fs = std::filesystem;

namespace {
class RecordingUi : public IUiCallbacks {
public:
    void OnLog(LogLevel, const std::string& line) override {
        std::lock_guard<std::mutex> lock(mu_);
        if (logs_.size() >= 128) logs_.erase(logs_.begin());
        logs_.push_back(line);
    }
    void OnConnState(ConnStateUi) override {}
    size_t CountMatching(const std::string& a,const std::string& b,const std::string& c) const {
        std::lock_guard<std::mutex> lock(mu_);
        size_t n=0;
        for(const auto& line:logs_) if(line.find(a)!=std::string::npos && line.find(b)!=std::string::npos && line.find(c)!=std::string::npos)++n;
        return n;
    }
    void Clear() {
        std::lock_guard<std::mutex> lock(mu_);
        logs_.clear();
    }
    void DumpLogTail() const {
        std::lock_guard<std::mutex> lock(mu_);
        std::printf("  loopback diagnostics (%zu recent lines):\n", logs_.size());
        for (const auto& item : logs_) std::printf("    %s\n", item.c_str());
    }
private:
    mutable std::mutex mu_;
    std::vector<std::string> logs_;
};

bool WaitFor(const std::function<bool()>& predicate, DWORD timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(timeoutMs);
    do {
        if (predicate()) return true;
        Sleep(100);
    } while (std::chrono::steady_clock::now() < deadline);
    return predicate();
}

// Ask Windows for an unused ephemeral port. A small bind/close race remains,
// but this avoids a frequently occupied hardcoded port (54321).
uint16_t FreeLoopbackPort() {
    SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return 0;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        ::closesocket(s);
        return 0;
    }
    int len = sizeof(addr);
    if (::getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len) == SOCKET_ERROR) {
        ::closesocket(s);
        return 0;
    }
    const uint16_t port = ntohs(addr.sin_port);
    ::closesocket(s);
    return port;
}
}

TEST(loopback_staging_name_preserves_committed_data) {
    wchar_t tmp[MAX_PATH]{}, longTmp[MAX_PATH]{};
    REQUIRE_TRUE(GetTempPathW(MAX_PATH, tmp) > 0);
    REQUIRE_TRUE(GetLongPathNameW(tmp, longTmp, MAX_PATH) > 0);
    const auto base = fs::path(longTmp) / (L"fs_stage_" + std::to_wstring(GetCurrentProcessId()) +
        L"_" + std::to_wstring(GetTickCount64()));
    struct Cleanup {
        fs::path directory;
        ~Cleanup() { std::error_code ignored; fs::remove_all(directory, ignored); }
    } cleanup{base};
    const auto watch = base / L"watch", storage = base / L"server";
    REQUIRE_TRUE(fs::create_directories(watch));
    REQUIRE_TRUE(fs::create_directories(storage));
    auto put = [](const fs::path& path, const char* bytes) {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << bytes;
        out.close();
        std::error_code error;
        fs::last_write_time(path, fs::file_time_type::clock::now() - std::chrono::seconds(30), error);
        return out.good() && !error;
    };
    auto get = [](const fs::path& path) {
        std::ifstream in(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    };
    const auto nested = fs::path(L"reports") / L"camera";
    REQUIRE_TRUE(fs::create_directories(watch / nested));
    const auto original = watch / nested / L"report.bin.fsync.v5.tmp";
    REQUIRE_TRUE(put(original, "first file, preserved after source deletion"));

    ServerEngine::Config scfg;
    scfg.port = FreeLoopbackPort();
    REQUIRE_TRUE(scfg.port != 0);
    scfg.token = "staging-name-fixture";
    scfg.noResyncDeleted = false;
    scfg.serverRootUtf16 = storage.wstring();
    scfg.extFilterSpec = "*";
    scfg.sched.mode = SchedMode::Window;
    scfg.sched.windowStartMin = scfg.sched.windowEndMin = 0;
    RecordingUi ui;
    ServerEngine server(scfg, &ui);
    REQUIRE_TRUE(server.Start());
    ClientEngine::Config ccfg;
    ccfg.serverIp = "127.0.0.1";
    ccfg.port = scfg.port;
    ccfg.token = scfg.token;
    ccfg.watchRootUtf16 = watch.wstring();
    ccfg.durableQueue = false;
    ClientEngine client(ccfg, &ui);
    REQUIRE_TRUE(client.Start());
    std::wstring relative;
    REQUIRE_TRUE(server_data_layout::DataRelative(ccfg.serverIp, watch.wstring(), relative));
    const auto destination = storage / relative;
    const auto preserved = destination / nested / original.filename();
    REQUIRE_TRUE(WaitFor([&] { return get(preserved) == "first file, preserved after source deletion"; }, 30000));
    // Seeing the destination on disk can precede the metadata commit and
    // watcher reconciliation. Exercise deletion of a committed generation.
    REQUIRE_TRUE(WaitFor([&] {
        const auto rows=server.ClientListDetails();
        return rows.size()==1 && rows[0].syncState==HostSyncState::Done;
    },30000));
    REQUIRE_TRUE(fs::remove(original));
    REQUIRE_TRUE(put(watch / nested / L"report.bin", "independent second file"));
    REQUIRE_TRUE(WaitFor([&] { return get(destination / nested / L"report.bin") == "independent second file"; }, 30000));
    const auto archived=destination / nested / L"report.bin.fsync.v5 (Client_DL(1)).tmp";
    REQUIRE_TRUE(WaitFor([&] { return get(archived) == "first file, preserved after source deletion"; },30000));
    EXPECT_FALSE(fs::exists(preserved));
    EXPECT_EQ(get(destination / nested / L"report.bin"), std::string("independent second file"));
    EXPECT_FALSE(fs::exists(original));
}

TEST(watcher_recovers_when_root_becomes_available) {
    wchar_t tmp[MAX_PATH]{};
    REQUIRE_TRUE(GetTempPathW(MAX_PATH, tmp) > 0);
    const auto base = fs::path(tmp) / (L"fs_watch_" + std::to_wstring(GetCurrentProcessId()) +
        L"_" + std::to_wstring(GetTickCount64()));
    struct Cleanup {
        fs::path directory;
        ~Cleanup() { std::error_code ignored; fs::remove_all(directory, ignored); }
    } cleanup{base};
    REQUIRE_TRUE(fs::create_directories(base));
    const auto root = base / L"watch";
    std::atomic<bool> foundAfterRecovery{false}, reconcileRequested{false}, failureObserved{false};
    Logger log;
    log.SetSink([](void* context, LogLevel level, const std::string&) {
        if (level != LogLevel::Info) static_cast<std::atomic<bool>*>(context)->store(true);
    }, &failureObserved);
    Watcher watcher(root.wstring(), [&](const FileEventMsg& event) {
        if (event.relPath == "after.txt") foundAfterRecovery.store(true);
    }, &log, [&] { reconcileRequested.store(true); });

    REQUIRE_TRUE(watcher.Start());
    REQUIRE_TRUE(WaitFor([&] { return failureObserved.load(); }, 10000));
    EXPECT_FALSE(watcher.IsMonitoring());
    REQUIRE_TRUE(fs::create_directory(root));
    REQUIRE_TRUE(WaitFor([&] { return watcher.IsMonitoring() && reconcileRequested.load(); }, 10000));
    {
        std::ofstream out(root / L"after.txt", std::ios::binary);
        out << "detected after recovery";
        out.close();
        REQUIRE_TRUE(out.good());
    }
    EXPECT_TRUE(WaitFor([&] { return foundAfterRecovery.load(); }, 10000));
    watcher.Stop();
    EXPECT_FALSE(watcher.IsMonitoring());
}

TEST(loopback_full_sync) {
    wchar_t tmp[MAX_PATH]{};
    REQUIRE_TRUE(GetTempPathW(MAX_PATH,tmp)>0);
    const auto base = fs::path(tmp) / (L"filesync_loopback_" +
        std::to_wstring(GetCurrentProcessId()) + L"_" +
        std::to_wstring(GetTickCount64()));
    const auto watchDir = base / L"watch";
    const auto serverDir = base / L"server";
    std::error_code ec;
    REQUIRE_TRUE(fs::create_directories(watchDir, ec) && !ec);
    ec.clear();
    REQUIRE_TRUE(fs::create_directories(serverDir, ec) && !ec);
    // Inventory must prune Log recursively, including initial files that
    // existed before the watcher started. Non-Log control data must sync.
    auto writeFile=[](const fs::path& path,const std::string& text) {
        std::error_code error;
        fs::create_directories(path.parent_path(),error);
        if(error) return false;
        std::ofstream out(path,std::ios::binary|std::ios::trunc);
        out<<text;out.close();return out.good();
    };
    REQUIRE_TRUE(writeFile(watchDir/L"CAMERA_1"/L"Log"/L"2026"/L"initial.txt","excluded"));
    REQUIRE_TRUE(writeFile(watchDir/L"NG_log"/L"initial.txt","included"));
    const uint16_t port = FreeLoopbackPort();
    REQUIRE_TRUE(port != 0);

    ServerEngine::Config scfg;
    scfg.port=port;
    scfg.token="test";
    scfg.serverRootUtf16=serverDir.wstring();
    scfg.extFilterSpec="*";
    scfg.sched.mode=SchedMode::Window;
    scfg.sched.windowStartMin=0;
    scfg.sched.windowEndMin=0;

    RecordingUi ui;
    ServerEngine srv(scfg,&ui);
    REQUIRE_TRUE(srv.Start());

    ClientEngine::Config ccfg;
    ccfg.serverIp="127.0.0.1";
    ccfg.port=port;
    ccfg.watchRootUtf16=watchDir.wstring();
    ccfg.token="test";
    ccfg.hostname="testhost";
    ClientEngine cli(ccfg,&ui);
    REQUIRE_TRUE(cli.Start());

    // V8.6.14+ stores data by the complete WatchRoot, including drive.
    // HostKey is still IP/EXE folder, not the physical data directory.
    std::string hostKey;
    const bool connected=WaitFor([&] {
        for (const auto& client : srv.ClientList()) {
            if (client.second=="127.0.0.1" && !client.first.empty() &&
                client.first.find('\\')!=std::string::npos) {
                hostKey=client.first;return true;
            }
        }
        return false;
    }, 10000);
    if (!connected) ui.DumpLogTail();
    REQUIRE_TRUE(connected);

    const auto fpath=watchDir/L"hello.txt";
    {
        std::ofstream out(fpath,std::ios::binary|std::ios::trunc);
        REQUIRE_TRUE(out.good());
        out << "Hello, sync!";
        out.close();
        REQUIRE_TRUE(out.good());
    }
    std::wstring dataRel;
    REQUIRE_TRUE(server_data_layout::DataRelative("127.0.0.1",watchDir.wstring(),dataRel));
    const auto dataRoot=serverDir/fs::path(dataRel);
    const auto expected=dataRoot/L"hello.txt";
    // The first retry for a freshly written file starts after 15 seconds.
    // Allow the scheduler, WAL replay and verified commit to complete.
    const bool received=WaitFor([&] {
        std::error_code err;
        return fs::exists(expected,err) && fs::is_regular_file(expected,err) &&
               fs::file_size(expected,err)==uintmax_t(12);
    }, 35000);
    if (!received) {
        std::printf("  expected committed file: %ls\n",expected.c_str());
        ui.DumpLogTail();
    }
    EXPECT_TRUE(received);
    if (received) {
        std::ifstream in(expected, std::ios::binary);
        const std::string content((std::istreambuf_iterator<char>(in)),
                                  std::istreambuf_iterator<char>());
        EXPECT_EQ(content,std::string("Hello, sync!"));
    }
    const auto allDone=[&]{
        const auto hosts=srv.ClientListDetails();
        return hosts.size()==1 && hosts.front().hostKey==hostKey &&
               hosts.front().syncState==HostSyncState::Done;
    };
    const auto included=dataRoot/L"NG_log"/L"initial.txt";
    EXPECT_TRUE(WaitFor([&]{return fs::exists(included);},15000));
    EXPECT_TRUE(WaitFor(allDone,15000));
    if(!perf::QuietSuccess()) {
        EXPECT_TRUE(WaitFor([&]{return ui.CountMatching("ip=127.0.0.1", "root=", "START \"hello.txt\"")>=2;},5000));
        EXPECT_TRUE(WaitFor([&]{return ui.CountMatching("ip=127.0.0.1", "DONE \"hello.txt\"", "SHA256=PASS")>=2;},5000));
    }
    EXPECT_FALSE(fs::exists(dataRoot/L"CAMERA_1"/L"Log"));
    // Live watcher: ignore edits in Log even when All (*) is enabled.
    REQUIRE_TRUE(writeFile(watchDir/L"CAMERA_1"/L"Log"/L"live.txt","changing"));
    REQUIRE_TRUE(writeFile(watchDir/L"LogBackup"/L"live.txt","control"));
    EXPECT_TRUE(WaitFor([&]{return fs::exists(dataRoot/L"LogBackup"/L"live.txt");},20000));
    EXPECT_FALSE(fs::exists(dataRoot/L"CAMERA_1"/L"Log"));
    // Rename a file OUT of Log: it is now eligible under its final path.
    fs::rename(watchDir/L"CAMERA_1"/L"Log"/L"live.txt",watchDir/L"NG_log"/L"moved.txt",ec);
    REQUIRE_TRUE(!ec);
    EXPECT_TRUE(WaitFor([&]{return fs::exists(dataRoot/L"NG_log"/L"moved.txt");},20000));
    // A historical server file in Log must not be deleted or overwritten.
    const auto historical=dataRoot/L"CAMERA_1"/L"Log"/L"initial.txt";
    REQUIRE_TRUE(writeFile(historical,"old-server-content"));
    cli.Stop();
    REQUIRE_TRUE(cli.Start());
    REQUIRE_TRUE(writeFile(watchDir/L"CAMERA_1"/L"Log"/L"initial.txt","new-client-content"));
    REQUIRE_TRUE(writeFile(watchDir/L"NG_log"/L"after_reconnect.txt","normal"));
    EXPECT_TRUE(WaitFor([&]{return fs::exists(dataRoot/L"NG_log"/L"after_reconnect.txt");},20000));
    EXPECT_TRUE(WaitFor(allDone,20000));
    cli.Stop();
    srv.Stop();
    {
        std::ifstream in(historical,std::ios::binary);
        const std::string content((std::istreambuf_iterator<char>(in)),std::istreambuf_iterator<char>());
        EXPECT_EQ(content,std::string("old-server-content"));
    }
    fs::remove_all(base,ec);
}

// TCP end-to-end acceptance. Run on Windows, not the portable compiler.
TEST(v8620_loopback_skip_deleted_then_allow_restore) {
    wchar_t tmp[MAX_PATH]{};REQUIRE_TRUE(GetTempPathW(MAX_PATH,tmp)>0);
    const auto base=fs::path(tmp)/(L"fsync_v8620_"+std::to_wstring(GetCurrentProcessId())+L"_"+std::to_wstring(GetTickCount64()));
    const auto watch=base/L"watch",root=base/L"server";
    std::error_code ec;REQUIRE_TRUE(fs::create_directories(watch,ec)&&!ec);
    REQUIRE_TRUE(fs::create_directories(root,ec)&&!ec);
    const auto source=watch/L"keep.txt";
    {std::ofstream out(source);out<<"payload";REQUIRE_TRUE(out.good());}
    const auto port=FreeLoopbackPort();REQUIRE_TRUE(port!=0);
    ServerEngine::Config cfg;cfg.port=port;cfg.token="test8620";cfg.serverRootUtf16=root.wstring();
    cfg.extFilterSpec="*";cfg.sched.mode=SchedMode::Window;cfg.sched.windowStartMin=0;cfg.sched.windowEndMin=0;
    cfg.noResyncDeleted=true;
    ClientEngine::Config cc;cc.port=port;cc.serverIp="127.0.0.1";cc.token=cfg.token;cc.watchRootUtf16=watch.wstring();cc.hostname="v8620";
    std::wstring relative;REQUIRE_TRUE(server_data_layout::DataRelative("127.0.0.1",watch.wstring(),relative));
    const auto dest=root/fs::path(relative)/L"keep.txt";
    RecordingUi ui;
    {
        ServerEngine server(cfg,&ui);REQUIRE_TRUE(server.Start());
        ClientEngine client(cc,&ui);REQUIRE_TRUE(client.Start());
        REQUIRE_TRUE(WaitFor([&]{return fs::exists(dest)&&server.GetProgress().completed>0;},30000));
        EXPECT_TRUE(WaitFor([&]{const auto hosts=server.ClientListDetails();
            return hosts.size()==1 && hosts.front().syncState==HostSyncState::Done &&
                hosts.front().files.Label()=="1/1";},30000));
        client.Stop();server.Stop();
    }
    REQUIRE_TRUE(fs::remove(dest,ec)&&!ec);
    {
        ServerEngine server(cfg,&ui);REQUIRE_TRUE(server.Start());
        ClientEngine client(cc,&ui);REQUIRE_TRUE(client.Start());
        REQUIRE_TRUE(WaitFor([&]{return server.GetProgress().skipped>0;},30000));
        EXPECT_TRUE(WaitFor([&]{const auto hosts=server.ClientListDetails();
            return hosts.size()==1 && hosts.front().syncState==HostSyncState::Done &&
                hosts.front().files.Label()=="1/0";},30000));
        EXPECT_FALSE(fs::exists(dest));EXPECT_TRUE(fs::exists(source));
        {std::ofstream out(watch/L"new.txt");out<<"new";REQUIRE_TRUE(out.good());}
        REQUIRE_TRUE(WaitFor([&]{return fs::exists(dest.parent_path()/L"new.txt");},30000));
        EXPECT_FALSE(fs::exists(dest));
        client.Stop();server.Stop();
    }
    cfg.noResyncDeleted=false;
    {ServerEngine server(cfg,&ui);REQUIRE_TRUE(server.Start());
     ClientEngine client(cc,&ui);REQUIRE_TRUE(client.Start());
     EXPECT_TRUE(WaitFor([&]{return fs::exists(dest);},30000));client.Stop();server.Stop();}
    fs::remove_all(base,ec);
}

// Windows-only: exercise real source/destination share modes and the exact SHA
// reader used by V8624. No USN privilege is required for strict verification.
TEST(v8624_read_lease) {
    wchar_t tmp[MAX_PATH]{},longTmp[MAX_PATH]{};REQUIRE_TRUE(GetTempPathW(MAX_PATH,tmp)>0);
    REQUIRE_TRUE(GetLongPathNameW(tmp,longTmp,MAX_PATH)>0);
    const auto base=fs::path(longTmp)/(L"fsync_v8624_lease_"+std::to_wstring(GetCurrentProcessId())+L"_"+std::to_wstring(GetTickCount64()));
    std::error_code ec;REQUIRE_TRUE(fs::create_directories(base,ec)&&!ec);
    const auto path=base/L"source.txt";
    {std::ofstream out(path,std::ios::binary);out<<"abc";REQUIRE_TRUE(out.good());}
    std::atomic<bool> stop{false};
    const auto deadline=[](){return std::chrono::steady_clock::now()+std::chrono::seconds(5);};
    using namespace fsyn::fast_unchanged;
    {
        ReadLease missing;EXPECT_FALSE(missing.Open((base/L"missing.txt").wstring()));
        EXPECT_FALSE(missing.Hash(stop,deadline()).available);
        ReadLease source;REQUIRE_TRUE(source.Open(path.wstring(),true));
        EXPECT_EQ(source.Size(),3u);
        auto first=source.Hash(stop,deadline());auto second=source.Hash(stop,deadline());
        EXPECT_TRUE(SameDigest(first,second));
        EXPECT_EQ(Sha256ToHex(first.sha.data()),std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
        HANDLE writer=CreateFileW(path.c_str(),GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
        REQUIRE_TRUE(writer!=INVALID_HANDLE_VALUE);CloseHandle(writer);
    }
    {
        ReadLease destination;REQUIRE_TRUE(destination.Open(path.wstring()));
        HANDLE writer=CreateFileW(path.c_str(),GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
        EXPECT_TRUE(writer==INVALID_HANDLE_VALUE);if(writer!=INVALID_HANDLE_VALUE)CloseHandle(writer);
        std::string token; // Optional: no false cache hit if USN is unavailable.
        if(destination.Token(token)){
            auto hash=destination.Hash(stop,deadline());std::string after;
            EXPECT_TRUE(hash.available&&destination.Token(after)&&after==token);
        }
    }
    fs::remove_all(base,ec);
}

TEST(v8624_loopback_fast_unchanged_and_repair) {
    // Strict mode is the default. Run this test without the two experimental env overrides.
    wchar_t tmp[MAX_PATH]{},longTmp[MAX_PATH]{};REQUIRE_TRUE(GetTempPathW(MAX_PATH,tmp)>0);
    REQUIRE_TRUE(GetLongPathNameW(tmp,longTmp,MAX_PATH)>0);
    const auto base=fs::path(longTmp)/(L"fsync_v8624_batch_"+std::to_wstring(GetCurrentProcessId())+L"_"+std::to_wstring(GetTickCount64()));
    const auto watch=base/L"watch",root=base/L"server";
    std::error_code ec;REQUIRE_TRUE(fs::create_directories(watch,ec)&&!ec);REQUIRE_TRUE(fs::create_directories(root,ec)&&!ec);
    const auto write=[](const fs::path& p,const std::string& content){std::ofstream f(p,std::ios::binary|std::ios::trunc);f<<content;f.close();return f.good();};
    const auto read=[](const fs::path& p){std::ifstream f(p,std::ios::binary);return std::string(std::istreambuf_iterator<char>(f),std::istreambuf_iterator<char>());};
    const auto name=[](unsigned i){return L"file_"+std::to_wstring(i)+L".txt";};
    for(unsigned i=0;i<24;++i)REQUIRE_TRUE(write(watch/name(i),i?"abcd":""));
    const auto port=FreeLoopbackPort();REQUIRE_TRUE(port!=0);
    ServerEngine::Config cfg;cfg.port=port;cfg.token="test8624";cfg.serverRootUtf16=root.wstring();cfg.extFilterSpec="*";
    cfg.sched.mode=SchedMode::Window;cfg.sched.windowStartMin=0;cfg.sched.windowEndMin=0;
    cfg.verificationOptionsFromDialog=true;cfg.fastUnchangedEnabled=true;cfg.comparisonLogEnabled=true;
    ClientEngine::Config cc;cc.port=port;cc.serverIp="127.0.0.1";cc.token=cfg.token;cc.watchRootUtf16=watch.wstring();cc.hostname="v8624";
    std::wstring relative;REQUIRE_TRUE(server_data_layout::DataRelative("127.0.0.1",watch.wstring(),relative));
    const auto dest=root/fs::path(relative);
    RecordingUi ui;
    const auto run=[&](uint64_t unchanged,uint64_t updated){
        ui.Clear();
        ServerEngine server(cfg,&ui);REQUIRE_TRUE(server.Start());
        ClientEngine client(cc,&ui);REQUIRE_TRUE(client.Start());
        const auto total = unchanged + updated;
        const auto label = std::to_string(total) + "/" + std::to_string(total);
        const bool ok=WaitFor([&]{const auto p=server.GetProgress();const auto hosts=server.ClientListDetails();
            return p.completed==total&&p.unchanged==unchanged&&p.updated==updated&&hosts.size()==1&&
                hosts.front().syncState==HostSyncState::Done&&hosts.front().files.Label()==label;},60000);
        if(!ok)ui.DumpLogTail();
        EXPECT_TRUE(ok);client.Stop();server.Stop();
        // No duplicate report on Stop, including when the host already reached DONE.
        EXPECT_EQ(ui.CountMatching("PERF_COMPARE mode=","result=","elapsed_ms="),
                  cfg.comparisonLogEnabled?size_t{1}:size_t{0});
    };
    run(0,24); // cold inventory: actual commits
    run(24,0); // warm inventory: no transfer or per-file delta signatures for eligible files
    EXPECT_TRUE(ui.CountMatching("PERF_COMPARE mode=FAST result=DONE","fast_unchanged=24","fallback=0")>0);
    cfg.fastUnchangedEnabled=false;
    run(24,0);
    EXPECT_TRUE(ui.CountMatching("PERF_COMPARE mode=BASELINE result=DONE","unchanged=24","batches=0")>0);
    cfg.comparisonLogEnabled=false;
    run(24,0);
    EXPECT_EQ(ui.CountMatching("PERF_COMPARE mode=","result=","elapsed_ms="),size_t{0});
    cfg.fastUnchangedEnabled=true;cfg.comparisonLogEnabled=true;
    REQUIRE_TRUE(write(dest/name(1),"BAD!")); // same length corruption, must repair
    REQUIRE_TRUE(fs::remove(dest/name(0),ec)&&!ec); // missing empty file must not be falsely verified
    const auto oldTime = fs::last_write_time(watch/name(2));
    REQUIRE_TRUE(write(watch/name(2),"next"));
    fs::last_write_time(watch/name(2), oldTime); // same-size, same-mtime edit
    REQUIRE_TRUE(fs::remove(dest/name(3),ec)&&!ec); // missing nonempty destination
    REQUIRE_TRUE(write(watch/name(24),"offline addition"));
    run(20,5);
    EXPECT_TRUE(fs::exists(dest/name(0)));EXPECT_EQ(fs::file_size(dest/name(0)),0u);
    EXPECT_EQ(read(dest/name(1)),std::string("abcd"));EXPECT_EQ(read(dest/name(2)),std::string("next"));
    EXPECT_EQ(read(dest/name(3)), std::string("abcd"));
    EXPECT_EQ(read(dest/name(24)), std::string("offline addition"));
    fs::remove_all(base,ec);
}

// Real Windows TCP acceptance. Diagnostic file is not a normal inventory item.
TEST(v8628_loopback_completed_client_report) {
    wchar_t tmp[MAX_PATH]{},longTmp[MAX_PATH]{};REQUIRE_TRUE(GetTempPathW(MAX_PATH,tmp)>0);
    REQUIRE_TRUE(GetLongPathNameW(tmp,longTmp,MAX_PATH)>0);
    const auto base=fs::path(longTmp)/(L"fsync_v8628_"+std::to_wstring(GetCurrentProcessId())+L"_"+std::to_wstring(GetTickCount64()));
    const auto watch=base/L"watch",root=base/L"server";
    std::error_code ec;REQUIRE_TRUE(fs::create_directories(watch/L"Logs",ec)&&!ec);
    REQUIRE_TRUE(fs::create_directories(watch/L"Log",ec)&&!ec);
    REQUIRE_TRUE(fs::create_directories(root,ec)&&!ec);
    auto write=[](const fs::path& p,const std::string& text){std::ofstream f(p,std::ios::binary|std::ios::trunc);f<<text;f.close();return f.good();};
    REQUIRE_TRUE(write(watch/L"Data.txt","normal data"));
    REQUIRE_TRUE(write(watch/L"Logs"/L"atm.log","excluded plural"));
    REQUIRE_TRUE(write(watch/L"Log"/L"old.txt","excluded singular"));
    REQUIRE_TRUE(write(watch/L"client_conn.log","not normal data"));
    REQUIRE_TRUE(write(watch/L"client_conn.log.old","not normal data either"));
    const auto port=FreeLoopbackPort();REQUIRE_TRUE(port!=0);
    ServerEngine::Config cfg;cfg.port=port;cfg.token="test8628";cfg.serverRootUtf16=root.wstring();cfg.extFilterSpec="*";
    cfg.sched.mode=SchedMode::Window;cfg.sched.windowStartMin=0;cfg.sched.windowEndMin=0;
    ClientEngine::Config cc;cc.port=port;cc.serverIp="127.0.0.1";cc.token=cfg.token;cc.watchRootUtf16=watch.wstring();
    std::wstring relative;REQUIRE_TRUE(server_data_layout::DataRelative("127.0.0.1",watch.wstring(),relative));
    const auto data=root/fs::path(relative), report=root/L".fsync_state"/fs::path(relative)/L"client_conn.completed.log";
    RecordingUi ui;ServerEngine server(cfg,&ui);REQUIRE_TRUE(server.Start());
    ClientEngine client(cc,&ui);REQUIRE_TRUE(client.Start());
    const bool saved=WaitFor([&]{std::error_code e;return fs::is_regular_file(report,e)&&!e;},60000);
    if(!saved)ui.DumpLogTail();
    EXPECT_TRUE(saved);
    EXPECT_TRUE(fs::exists(data/L"Data.txt"));
    EXPECT_FALSE(fs::exists(data/L"Log"));EXPECT_FALSE(fs::exists(data/L"Logs"));
    EXPECT_FALSE(fs::exists(data/L"client_conn.log"));EXPECT_FALSE(fs::exists(data/L"client_conn.log.old"));
    if(saved){std::ifstream f(report,std::ios::binary);const std::string content((std::istreambuf_iterator<char>(f)),std::istreambuf_iterator<char>());
        EXPECT_TRUE(content.find("ClientEngine: starting")!=std::string::npos);}
    // Repeated writes to excluded paths must not create data requests or a new report.
    for(int i=0;i<10;++i){EXPECT_TRUE(write(watch/L"Logs"/L"atm.log",std::to_string(i)));Sleep(100);}
    EXPECT_TRUE(WaitFor([&]{const auto hosts=server.ClientListDetails();return hosts.size()==1&&hosts[0].syncState==HostSyncState::Done&&hosts[0].files.Label()=="1/1";},10000));
    EXPECT_EQ(ui.CountMatching("CLIENT_REPORT saved bytes=","digest=SHA256_OK",""),saved?size_t{1}:size_t{0});
    client.Stop();server.Stop();fs::remove_all(base,ec);
}

TEST(v8629_loopback_skip_log_toggle) {
    wchar_t tmp[MAX_PATH]{},longTmp[MAX_PATH]{}; REQUIRE_TRUE(GetTempPathW(MAX_PATH,tmp)>0);
    REQUIRE_TRUE(GetLongPathNameW(tmp,longTmp,MAX_PATH)>0);
    const auto base=fs::path(longTmp)/(L"fsync_v8629_"+std::to_wstring(GetCurrentProcessId())+L"_"+std::to_wstring(GetTickCount64()));
    const auto watch=base/L"watch",root=base/L"server";
    std::error_code ec;
    REQUIRE_TRUE(fs::create_directories(watch/L"Folder.log",ec)&&!ec);
    REQUIRE_TRUE(fs::create_directories(watch/L"Logs",ec)&&!ec);
    REQUIRE_TRUE(fs::create_directories(root,ec)&&!ec);
    auto write=[](const fs::path& p,const std::string& text){std::ofstream f(p,std::ios::binary|std::ios::trunc);f<<text;f.close();return f.good();};
    REQUIRE_TRUE(write(watch/L"Folder.log"/L"Data.txt","normal"));
    REQUIRE_TRUE(write(watch/L"active.LOG","initial"));
    REQUIRE_TRUE(write(watch/L"Logs"/L"always.txt","excluded"));
    const auto port=FreeLoopbackPort(); REQUIRE_TRUE(port!=0);
    ServerEngine::Config cfg;cfg.port=port;cfg.token="test8629";cfg.serverRootUtf16=root.wstring();cfg.extFilterSpec="*";cfg.skipLogFiles=true;
    cfg.sched.mode=SchedMode::Window;cfg.sched.windowStartMin=0;cfg.sched.windowEndMin=0;
    ClientEngine::Config cc;cc.port=port;cc.serverIp="127.0.0.1";cc.token=cfg.token;cc.watchRootUtf16=watch.wstring();
    std::wstring relative; REQUIRE_TRUE(server_data_layout::DataRelative("127.0.0.1",watch.wstring(),relative));
    const auto data=root/fs::path(relative),report=root/L".fsync_state"/fs::path(relative)/L"client_conn.completed.log";
    RecordingUi ui;
    {
        ServerEngine server(cfg,&ui);REQUIRE_TRUE(server.Start());
        ClientEngine client(cc,&ui);REQUIRE_TRUE(client.Start());
        const bool done=WaitFor([&]{auto hosts=server.ClientListDetails();return hosts.size()==1&&hosts[0].syncState==HostSyncState::Done&&hosts[0].files.Label()=="1/1"&&fs::exists(report);},60000);
        if(!done)ui.DumpLogTail();EXPECT_TRUE(done);
        EXPECT_TRUE(fs::exists(data/L"Folder.log"/L"Data.txt"));EXPECT_FALSE(fs::exists(data/L"active.LOG"));
        for(int i=0;i<12;++i){EXPECT_TRUE(write(watch/L"active.LOG",std::to_string(i)));Sleep(600);}
        EXPECT_EQ(ui.CountMatching("WAITING_STABLE","active.LOG",""),size_t(0));
        EXPECT_FALSE(fs::exists(data/L"active.LOG"));
        client.Stop();server.Stop();
    }
    cfg.skipLogFiles=false;
    {
        ServerEngine server(cfg,&ui);REQUIRE_TRUE(server.Start());
        ClientEngine client(cc,&ui);REQUIRE_TRUE(client.Start());
        EXPECT_TRUE(WaitFor([&]{return fs::is_regular_file(data/L"active.LOG");},60000));
        EXPECT_FALSE(fs::exists(data/L"Logs"/L"always.txt"));
        client.Stop();server.Stop();
    }
    fs::remove_all(base,ec);
}

TEST(v8630_loopback_four_sources_same_pc_pause_and_reconnect) {
    wchar_t tmp[MAX_PATH]{},longTmp[MAX_PATH]{};
    REQUIRE_TRUE(GetTempPathW(MAX_PATH,tmp)>0);
    REQUIRE_TRUE(GetLongPathNameW(tmp,longTmp,MAX_PATH)>0);
    const auto base=fs::path(longTmp)/(L"fs8630_"+std::to_wstring(GetCurrentProcessId())+L"_"+std::to_wstring(GetTickCount64()));
    const auto root=base/L"server";
    std::error_code ec;REQUIRE_TRUE(fs::create_directories(root,ec)&&!ec);
    const auto port=FreeLoopbackPort(); REQUIRE_TRUE(port!=0);
    ServerEngine::Config cfg;cfg.port=port;cfg.token="test8630";cfg.serverRootUtf16=root.wstring();cfg.extFilterSpec="*";
    cfg.sched.mode=SchedMode::Window;cfg.sched.windowStartMin=0;cfg.sched.windowEndMin=0;
    cfg.hostKeyPolicy=std::make_shared<HostKeyPolicy>();
    RecordingUi ui;ServerEngine server(cfg,&ui);REQUIRE_TRUE(server.Start());
    std::vector<std::unique_ptr<ClientEngine>> clients;
    std::vector<fs::path> destinations;
    std::vector<std::wstring> sources;
    std::vector<ClientEngine::Config> settings;
    for(unsigned i=0;i<4;++i){
        const auto source=base/(L"B"+std::to_wstring(i+7))/L"Release";
        REQUIRE_TRUE(fs::create_directories(source,ec)&&!ec);
        std::ofstream f(source/L"A.xml",std::ios::binary);f<<"source-"<<i;f.close();REQUIRE_TRUE(f.good());
        ClientEngine::Config c;c.port=port;c.serverIp="127.0.0.1";c.token=cfg.token;c.watchRootUtf16=source.wstring();
        std::wstring relative;REQUIRE_TRUE(server_data_layout::DataRelative(c.serverIp,c.watchRootUtf16,relative));
        destinations.push_back(root/fs::path(relative)/L"A.xml");sources.push_back(c.watchRootUtf16);settings.push_back(c);
        clients.push_back(std::make_unique<ClientEngine>(c,&ui));REQUIRE_TRUE(clients.back()->Start());
    }
    const auto allDone=[&]{const auto hosts=server.ClientListDetails();if(hosts.size()!=4)return false;
        for(const auto& h:hosts)if(h.syncState!=HostSyncState::Done)return false;
        for(size_t i=0;i<destinations.size();++i){std::ifstream f(destinations[i],std::ios::binary);std::string s;f>>s;
            if(s!="source-"+std::to_string(i))return false;}
        return true;};
    const bool done=WaitFor(allDone,90000);if(!done)ui.DumpLogTail();REQUIRE_TRUE(done);
    std::string key;
    for(const auto& h:server.ClientListDetails())if(Utf8ToWide(h.watchRoot)==sources[1])key=h.hostKey;
    REQUIRE_TRUE(!key.empty());REQUIRE_TRUE(cfg.hostKeyPolicy->SetPaused(key,true));
    REQUIRE_TRUE(WaitFor([&]{const auto hosts=server.ClientListDetails();if(hosts.size()!=3)return false;
        for(const auto& h:hosts)if(h.hostKey==key)return false;return true;},30000));
    REQUIRE_TRUE(cfg.hostKeyPolicy->SetPaused(key,false));
    REQUIRE_TRUE(WaitFor(allDone,90000));
    // Duplicate exact source must not become a fifth live session.
    {auto duplicateCfg=settings[1];duplicateCfg.durableQueue=false;ClientEngine duplicate(duplicateCfg,&ui);REQUIRE_TRUE(duplicate.Start());
     REQUIRE_TRUE(WaitFor([&]{return ui.CountMatching("HostKey already has an active session","Handshake failed","")>0;},30000));
     EXPECT_EQ(server.ClientListDetails().size(),size_t(4));duplicate.Stop();}
    for(auto& c:clients)c->Stop();server.Stop();fs::remove_all(base,ec);
}

// Native Windows acceptance: a locked source waits beyond heartbeat timeout,
// while another file completes on the same TCP session. Optional because it
// deliberately holds the source for 75 real seconds. Run with env below.
TEST(v8632_loopback_locked_source_long_wait_keeps_connection) {
    char flag[8]{};if(GetEnvironmentVariableA("FILESYNC_V8632_LONG_TEST",flag,sizeof(flag))!=1||flag[0]!='1')return;
    wchar_t tmp[MAX_PATH]{},longTmp[MAX_PATH]{};REQUIRE_TRUE(GetTempPathW(MAX_PATH,tmp)>0);
    REQUIRE_TRUE(GetLongPathNameW(tmp,longTmp,MAX_PATH)>0);
    const auto base=fs::path(longTmp)/(L"fs8632_"+std::to_wstring(GetCurrentProcessId())+L"_"+std::to_wstring(GetTickCount64()));
    const auto watch=base/L"watch",root=base/L"server";std::error_code ec;
    REQUIRE_TRUE(fs::create_directories(watch,ec)&&!ec);REQUIRE_TRUE(fs::create_directories(root,ec)&&!ec);
    const auto locked=watch/L"locked.raw";
    struct ScopedHandle {HANDLE h=INVALID_HANDLE_VALUE;~ScopedHandle(){if(h!=INVALID_HANDLE_VALUE)CloseHandle(h);}} lease;
    lease.h=CreateFileW(locked.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    REQUIRE_TRUE(lease.h!=INVALID_HANDLE_VALUE);const std::string bytes(4096,'x');DWORD n=0;
    REQUIRE_TRUE(WriteFile(lease.h,bytes.data(),static_cast<DWORD>(bytes.size()),&n,nullptr)&&n==bytes.size());
    REQUIRE_TRUE(FlushFileBuffers(lease.h));
    {std::ofstream out(watch/L"ready.xml",std::ios::binary);out<<"ready";}
    auto port=FreeLoopbackPort();REQUIRE_TRUE(port!=0);ServerEngine::Config sc;sc.port=port;sc.token="v8632test";sc.serverRootUtf16=root.wstring();sc.extFilterSpec="*";
    sc.sched.mode=SchedMode::Window;sc.sched.windowStartMin=0;sc.sched.windowEndMin=0;
    ClientEngine::Config cc;cc.serverIp="127.0.0.1";cc.port=port;cc.token=sc.token;cc.watchRootUtf16=watch.wstring();
    std::wstring relative;REQUIRE_TRUE(server_data_layout::DataRelative(cc.serverIp,cc.watchRootUtf16,relative));const auto dest=root/fs::path(relative);
    RecordingUi ui;ServerEngine server(sc,&ui);REQUIRE_TRUE(server.Start());ClientEngine client(cc,&ui);REQUIRE_TRUE(client.Start());
    REQUIRE_TRUE(WaitFor([&]{return fs::exists(dest/L"ready.xml")&&server.ClientListDetails().size()==1;},60000));
    const auto start=std::chrono::steady_clock::now();
    while(std::chrono::steady_clock::now()-start<std::chrono::seconds(75)){
        REQUIRE_TRUE(client.IsRunning()&&server.ClientListDetails().size()==1);
        REQUIRE_TRUE(!fs::exists(dest/L"locked.raw"));
        REQUIRE_TRUE(ui.CountMatching("Heartbeat timeout","","")==0&&ui.CountMatching("heartbeat timeout","","")==0&&ui.CountMatching("RECONNECT:","","")==0);
        Sleep(500);
    }
    CloseHandle(lease.h);lease.h=INVALID_HANDLE_VALUE;
    REQUIRE_TRUE(WaitFor([&]{std::ifstream in(dest/L"locked.raw",std::ios::binary);std::string got((std::istreambuf_iterator<char>(in)),std::istreambuf_iterator<char>());return got==bytes;},360000));
    REQUIRE_TRUE(WaitFor([&]{return client.GetQueueStatus().wal==0;},30000));
    EXPECT_TRUE(ui.CountMatching("RECONNECT:","","")==0);client.Stop();server.Stop();fs::remove_all(base,ec);
}

// Native end-to-end acceptance (Windows only). The normal Server socket and
// binding lease are used; no mocked health snapshots.
TEST(v8633_loopback_health_reconnect_two_sources) {
    using namespace fsyn::client_health;
    wchar_t tmp[MAX_PATH]{},longTmp[MAX_PATH]{};REQUIRE_TRUE(GetTempPathW(MAX_PATH,tmp)>0);
    REQUIRE_TRUE(GetLongPathNameW(tmp,longTmp,MAX_PATH)>0);
    const auto base=fs::path(longTmp)/(L"fs8633_"+std::to_wstring(GetCurrentProcessId())+L"_"+std::to_wstring(GetTickCount64()));
    const auto a=base/L"A"/L"Release",b=base/L"B"/L"Release",root=base/L"server";
    std::error_code ec;REQUIRE_TRUE(fs::create_directories(a,ec)&&!ec);REQUIRE_TRUE(fs::create_directories(b,ec)&&!ec);REQUIRE_TRUE(fs::create_directories(root,ec)&&!ec);
    {std::ofstream f(a/L"one.xml");f<<"one";}{std::ofstream f(b/L"two.xml");f<<"two";}
    auto port=FreeLoopbackPort();REQUIRE_TRUE(port!=0);
    ServerEngine::Config sc;sc.port=port;sc.token="v8633test";sc.serverRootUtf16=root.wstring();sc.extFilterSpec="*";
    sc.sched.mode=SchedMode::Window;sc.sched.windowStartMin=0;sc.sched.windowEndMin=0;
    ClientEngine::Config cc;cc.serverIp="127.0.0.1";cc.port=port;cc.token=sc.token;cc.watchRootUtf16=a.wstring();
    auto cc2=cc;cc2.watchRootUtf16=b.wstring();cc2.durableQueue=false;
    RecordingUi ui;auto server=std::make_unique<ServerEngine>(sc,&ui);REQUIRE_TRUE(server->Start());
    ClientEngine c1(cc,&ui),c2(cc2,&ui);REQUIRE_TRUE(c1.Start());REQUIRE_TRUE(c2.Start());
    const auto reports=[&](bool afterReconnect){
        const auto hosts=server->ClientListDetails();if(hosts.size()!=2)return false;
        bool first=false,second=false;
        for(const auto& h:hosts){
            const auto& health=h.health;if(!health.known||!health.connected||!health.heartbeatWallSeconds)return false;
            if(afterReconnect&&(health.report.reconnectAttempts==0||health.report.reason==ReconnectReason::None))return false;
            if(Utf8ToWide(h.watchRoot)==a.wstring())first=(health.report.flags&kWalEnabled)&&health.report.walLimit==1024ull*1024*1024&&health.report.pendingLimit==1000000&&(health.report.flags&kDiskKnown);
            if(Utf8ToWide(h.watchRoot)==b.wstring())second=!(health.report.flags&kWalEnabled)&&health.Status(true,NowMs())==Level::Disabled;
        }
        return first&&second;
    };
    REQUIRE_TRUE(WaitFor([&]{return reports(false);},30000));
    std::wstring ra,rb;REQUIRE_TRUE(server_data_layout::DataRelative(cc.serverIp,a.wstring(),ra));REQUIRE_TRUE(server_data_layout::DataRelative(cc.serverIp,b.wstring(),rb));
    REQUIRE_TRUE(WaitFor([&]{return fs::exists(root/fs::path(ra)/L"one.xml")&&fs::exists(root/fs::path(rb)/L"two.xml");},30000));
    server->Stop();server.reset();Sleep(2500);REQUIRE_TRUE(c1.IsRunning()&&c2.IsRunning());
    server=std::make_unique<ServerEngine>(sc,&ui);REQUIRE_TRUE(server->Start());
    REQUIRE_TRUE(WaitFor([&]{return reports(true);},60000));
    c1.Stop();c2.Stop();server->Stop();server.reset();fs::remove_all(base,ec);
}

TEST(v8633_loopback_legacy_empty_heartbeat_and_invalid_optional_payload) {
    using namespace fsyn::client_health;
    wchar_t tmp[MAX_PATH]{},longTmp[MAX_PATH]{};REQUIRE_TRUE(GetTempPathW(MAX_PATH,tmp)>0);REQUIRE_TRUE(GetLongPathNameW(tmp,longTmp,MAX_PATH)>0);
    const auto base=fs::path(longTmp)/(L"fs8633legacy_"+std::to_wstring(GetCurrentProcessId())+L"_"+std::to_wstring(GetTickCount64()));
    const auto watch=base/L"watch",root=base/L"server";std::error_code ec;
    REQUIRE_TRUE(fs::create_directories(watch,ec)&&!ec);REQUIRE_TRUE(fs::create_directories(root,ec)&&!ec);
    ServerEngine::Config sc;sc.port=FreeLoopbackPort();REQUIRE_TRUE(sc.port!=0);sc.token="legacy";sc.serverRootUtf16=root.wstring();sc.extFilterSpec="*";sc.sched.mode=SchedMode::Window;sc.sched.windowStartMin=0;sc.sched.windowEndMin=0;
    RecordingUi ui;ServerEngine server(sc,&ui);REQUIRE_TRUE(server.Start());
    struct SocketGuard {SOCKET s=INVALID_SOCKET;~SocketGuard(){if(s!=INVALID_SOCKET){shutdown(s,SD_BOTH);closesocket(s);}}} sock;
    sock.s=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);REQUIRE_TRUE(sock.s!=INVALID_SOCKET);sockaddr_in address{};address.sin_family=AF_INET;address.sin_port=htons(sc.port);address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    REQUIRE_TRUE(connect(sock.s,reinterpret_cast<sockaddr*>(&address),sizeof(address))==0);REQUIRE_TRUE(SetSocketNonBlocking(sock.s,true));
    FrameCodec fc(sock.s);std::atomic<bool> stop{false};std::string err;std::vector<uint8_t> payload;MsgType type;
    HelloMsg hello;hello.hostname="legacy-test";hello.ip="127.0.0.1";hello.watchRoot=WideToUtf8(watch.wstring());hello.token=sc.token;hello.exeFolder="legacy";
    REQUIRE_TRUE(Marshal(hello,payload));REQUIRE_TRUE(fc.SendFrame(MsgType::HELLO,payload.data(),static_cast<uint32_t>(payload.size()),5000,stop,err));
    REQUIRE_TRUE(fc.RecvFrame(type,payload,10000,stop,err)&&type==MsgType::HELLO_ACK);
    REQUIRE_TRUE(fc.SendFrame(MsgType::HEARTBEAT,nullptr,0,5000,stop,err));REQUIRE_TRUE(fc.RecvFrame(type,payload,10000,stop,err)&&type==MsgType::HEARTBEAT_ACK&&payload.empty());
    REQUIRE_TRUE(WaitFor([&]{const auto hosts=server.ClientListDetails();return hosts.size()==1&&hosts[0].health.connected&&hosts[0].health.heartbeatWallSeconds&&!hosts[0].health.known;},10000));
    Report r;r.flags=kWalEnabled|kWalHealthy|kDiskKnown;r.walLimit=1024;r.walBytes=950;r.pendingLimit=1000000;r.diskFree=1000;r.diskReserve=10;Wire wire;REQUIRE_TRUE(Encode(r,wire));
    REQUIRE_TRUE(fc.SendFrame(MsgType::HEARTBEAT,wire.data(),static_cast<uint32_t>(wire.size()),5000,stop,err));REQUIRE_TRUE(fc.RecvFrame(type,payload,10000,stop,err)&&type==MsgType::HEARTBEAT_ACK);
    REQUIRE_TRUE(WaitFor([&]{const auto hosts=server.ClientListDetails();return hosts.size()==1&&hosts[0].health.known&&hosts[0].health.Status(true,NowMs())==Level::Critical;},10000));
    wire[0]='X';REQUIRE_TRUE(fc.SendFrame(MsgType::HEARTBEAT,wire.data(),static_cast<uint32_t>(wire.size()),5000,stop,err));REQUIRE_TRUE(fc.RecvFrame(type,payload,10000,stop,err)&&type==MsgType::HEARTBEAT_ACK);
    const auto hosts=server.ClientListDetails();REQUIRE_TRUE(hosts.size()==1&&hosts[0].health.report.walBytes==950);
    shutdown(sock.s,SD_BOTH);closesocket(sock.s);sock.s=INVALID_SOCKET;server.Stop();fs::remove_all(base,ec);
}

TEST(folder_filter_loopback_initial_live_rename_and_off) {
    wchar_t temp[MAX_PATH]{}, longTemp[MAX_PATH]{};
    REQUIRE_TRUE(GetTempPathW(MAX_PATH, temp) > 0);
    REQUIRE_TRUE(GetLongPathNameW(temp, longTemp, MAX_PATH) > 0);
    const auto base = fs::path(longTemp) /
        (L"ff_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64()));
    const auto watch = base / L"src";
    const auto root = base / L"dst";
    std::error_code ec;
    REQUIRE_TRUE(fs::create_directories(root, ec) && !ec);
    const auto write = [&](const wchar_t* rel, const char* bytes) {
        const auto file = watch / rel;
        fs::create_directories(file.parent_path());
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << bytes;
        out.close();
        return out.good();
    };
    REQUIRE_TRUE(write(L"top\\Data\\existing.xml", "initial"));
    REQUIRE_TRUE(write(L"top\\Data\\wrong.json", "no"));
    REQUIRE_TRUE(write(L"DataBackup\\outside.xml", "outside"));
    REQUIRE_TRUE(write(L"root.xml", "root"));
    REQUIRE_TRUE(write(L"Other\\rename.xml", "renamed"));
    REQUIRE_TRUE(write(L"top\\Data\\CaChe\\initial.xml", "blocked folder"));
    REQUIRE_TRUE(write(L"top\\Data\\Ignore.XML", "blocked name"));
    const auto port = FreeLoopbackPort();
    REQUIRE_TRUE(port != 0);
    ServerEngine::Config sc;
    sc.port = port;
    sc.token = "folder-filter-test";
    sc.serverRootUtf16 = root.wstring();
    sc.extFilterSpec = "*.xml";
    sc.folderFilterSpec = "data";
    sc.excludedFolders = "cache";
    sc.excludedFiles = "ignore.xml";
    sc.sched.mode = SchedMode::Window;
    sc.sched.windowStartMin = sc.sched.windowEndMin = 0;
    ClientEngine::Config cc;
    cc.port = port;
    cc.serverIp = "127.0.0.1";
    cc.token = sc.token;
    cc.watchRootUtf16 = watch.wstring();
    std::wstring relative;
    REQUIRE_TRUE(server_data_layout::DataRelative(cc.serverIp, cc.watchRootUtf16, relative));
    const auto dest = root / relative;
    const auto read = [&](const wchar_t* rel) {
        std::ifstream input(dest / rel, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    };
    RecordingUi ui;
    {
        ServerEngine server(sc, &ui);
        REQUIRE_TRUE(server.Start());
        ClientEngine client(cc, &ui);
        REQUIRE_TRUE(client.Start());
        const bool initial = WaitFor([&] {
            return read(L"top\\Data\\existing.xml") == "initial" && server.GetProgress().completed == 1;
        }, 30000);
        if (!initial) ui.DumpLogTail();
        REQUIRE_TRUE(initial);
        REQUIRE_TRUE(write(L"DataBackup\\live.xml", "excluded"));
        REQUIRE_TRUE(write(L"top\\Data\\Cache\\live.xml", "live folder exclusion"));
        REQUIRE_TRUE(write(L"top\\Data\\nested\\ignore.xml", "live name exclusion"));
        REQUIRE_TRUE(write(L"top\\Data\\existing.xml", "updated"));
        fs::rename(watch / L"Other\\rename.xml", watch / L"top\\Data\\rename.xml", ec);
        REQUIRE_TRUE(!ec);
        const bool live = WaitFor([&] {
            return read(L"top\\Data\\existing.xml") == "updated" && read(L"top\\Data\\rename.xml") == "renamed"
                && client.GetQueueStatus().wal == 0;
        }, 30000);
        if (!live) ui.DumpLogTail();
        REQUIRE_TRUE(live);
        EXPECT_FALSE(fs::exists(dest / L"top\\Data\\wrong.json"));
        EXPECT_FALSE(fs::exists(dest / L"DataBackup\\outside.xml"));
        EXPECT_FALSE(fs::exists(dest / L"DataBackup\\live.xml"));
        EXPECT_FALSE(fs::exists(dest / L"root.xml"));
        EXPECT_FALSE(fs::exists(dest / L"Other\\rename.xml"));
        EXPECT_FALSE(fs::exists(dest / L"top\\Data\\Cache\\initial.xml"));
        EXPECT_FALSE(fs::exists(dest / L"top\\Data\\Cache\\live.xml"));
        EXPECT_FALSE(fs::exists(dest / L"top\\Data\\Ignore.XML"));
        EXPECT_FALSE(fs::exists(dest / L"top\\Data\\nested\\ignore.xml"));
        client.Stop();
        server.Stop();
    }
    sc.folderFilterSpec.clear();
    sc.excludedFolders.clear();
    sc.excludedFiles.clear();
    {
        ServerEngine server(sc, &ui);
        REQUIRE_TRUE(server.Start());
        ClientEngine client(cc, &ui);
        REQUIRE_TRUE(client.Start());
        const bool off = WaitFor([&] {
            return read(L"DataBackup\\outside.xml") == "outside" &&
                read(L"DataBackup\\live.xml") == "excluded" && read(L"root.xml") == "root" &&
                read(L"top\\Data\\Cache\\live.xml") == "live folder exclusion" &&
                read(L"top\\Data\\nested\\ignore.xml") == "live name exclusion";
        }, 30000);
        if (!off) ui.DumpLogTail();
        EXPECT_TRUE(off);
        EXPECT_FALSE(fs::exists(dest / L"top\\Data\\wrong.json"));
        client.Stop();
        server.Stop();
    }
    fs::remove_all(base, ec);
}

TEST(fast_source_status_waits_for_client_inventory) {
    wchar_t temp[MAX_PATH]{};
    REQUIRE_TRUE(GetTempPathW(MAX_PATH, temp) > 0);
    const auto base = fs::path(temp) / (L"status_" + std::to_wstring(GetCurrentProcessId()) +
        L"_" + std::to_wstring(GetTickCount64()));
    const auto watch = base / L"src";
    const auto root = base / L"dst";
    std::error_code ec;
    REQUIRE_TRUE(fs::create_directories(watch, ec) && !ec);
    REQUIRE_TRUE(fs::create_directories(root, ec) && !ec);
    ServerEngine::Config sc;
    sc.port = FreeLoopbackPort();
    REQUIRE_TRUE(sc.port != 0);
    sc.token = "source-status";
    sc.serverRootUtf16 = root.wstring();
    sc.extFilterSpec = "*";
    sc.verificationOptionsFromDialog = true;
    sc.fastUnchangedEnabled = true;
    sc.sched.mode = SchedMode::Window;
    sc.sched.windowStartMin = sc.sched.windowEndMin = 0;
    RecordingUi ui;
    ServerEngine server(sc, &ui);
    REQUIRE_TRUE(server.Start());
    struct SocketGuard {
        SOCKET value = INVALID_SOCKET;
        ~SocketGuard() { if (value != INVALID_SOCKET) closesocket(value); }
    } peer;
    peer.value = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    REQUIRE_TRUE(peer.value != INVALID_SOCKET);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(sc.port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    REQUIRE_TRUE(connect(peer.value, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
    REQUIRE_TRUE(SetSocketNonBlocking(peer.value, true));
    FrameCodec codec(peer.value);
    std::atomic<bool> stop{false};
    std::string error;
    std::vector<uint8_t> payload;
    MsgType type{};
    HelloMsg hello;
    hello.hostname = "source-status-test";
    hello.ip = "127.0.0.1";
    hello.watchRoot = WideToUtf8(watch.wstring());
    hello.token = sc.token;
    hello.exeFolder = "source-status-test";
    REQUIRE_TRUE(Marshal(hello, payload));
    REQUIRE_TRUE(codec.SendFrame(MsgType::HELLO, payload.data(), static_cast<uint32_t>(payload.size()), 5000, stop, error));
    REQUIRE_TRUE(codec.RecvFrame(type, payload, 10000, stop, error) && type == MsgType::HELLO_ACK);
    const uint8_t supported = 1;
    REQUIRE_TRUE(codec.SendFrame(MsgType::TREE_END, &supported, 1, 5000, stop, error));
    const auto sendStatus = [&](uint8_t ready, HostSyncState state, bool partial) {
        REQUIRE_TRUE(codec.SendFrame(MsgType::SOURCE_STATUS, &ready, 1, 5000, stop, error));
        REQUIRE_TRUE(WaitFor([&] {
            const auto hosts = server.ClientListDetails();
            return hosts.size() == 1 && hosts.front().syncState == state && hosts.front().files.partial == partial;
        }, 5000));
    };
    sendStatus(0, HostSyncState::Syncing, true);
    sendStatus(1, HostSyncState::Done, false);
    sendStatus(0, HostSyncState::Syncing, true);
    closesocket(peer.value);
    peer.value = INVALID_SOCKET;
    server.Stop();
    fs::remove_all(base, ec);
}

TEST(client_dl_loopback_delete_recreate_restart_and_collision) {
    wchar_t temp[MAX_PATH]{};
    REQUIRE_TRUE(GetTempPathW(MAX_PATH, temp) > 0);
    const auto base = fs::path(temp) / (L"cdl_" + std::to_wstring(GetCurrentProcessId()) +
        L"_" + std::to_wstring(GetTickCount64()));
    const auto watch = base / L"src";
    const auto root = base / L"dst";
    std::error_code ec;
    REQUIRE_TRUE(fs::create_directories(watch, ec) && !ec);
    REQUIRE_TRUE(fs::create_directories(root, ec) && !ec);
    const auto write = [](const fs::path& path, const std::string& content) {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file << content;
        file.close();
        REQUIRE_TRUE(file.good());
    };
    const auto read = [](const fs::path& path) {
        std::ifstream file(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), {});
    };
    const auto name = L"report.xml";
    const auto source = watch / name;
    const auto createSource = [&](const std::string& content) {
        write(source, content);
        fs::last_write_time(source, fs::file_time_type::clock::now() - std::chrono::minutes(1));
        const auto identity = GetFileInstanceId(source.wstring());
        REQUIRE_TRUE(IsValidFileInstanceId(identity));
        return identity;
    };
    const auto eraseSource = [&] {
        REQUIRE_TRUE(fs::remove(source, ec) && !ec);
    };
    const auto firstId = createSource("generation A");
    ServerEngine::Config sc;
    sc.port = FreeLoopbackPort();
    REQUIRE_TRUE(sc.port != 0);
    sc.token = "client-dl-test";
    sc.serverRootUtf16 = root.wstring();
    sc.extFilterSpec = "*.xml";
    sc.verificationOptionsFromDialog = true;
    sc.fastUnchangedEnabled = true;
    sc.sched.mode = SchedMode::Window;
    sc.sched.windowStartMin = sc.sched.windowEndMin = 0;
    ClientEngine::Config cc;
    cc.port = sc.port;
    cc.serverIp = "127.0.0.1";
    cc.token = sc.token;
    cc.watchRootUtf16 = watch.wstring();
    std::wstring relative;
    REQUIRE_TRUE(server_data_layout::DataRelative(cc.serverIp, cc.watchRootUtf16, relative));
    const auto dest = root / relative;
    const auto file = dest / name;
    const auto currentArchive = [&](unsigned number) {
        return fs::path(ClientDeletedFilePath(file.wstring(), number));
    };
    RecordingUi ui;
    const auto settled = [&](const ServerEngine& server, const ClientEngine& client) {
        const auto hosts = server.ClientListDetails();
        return hosts.size() == 1 && hosts.front().syncState == HostSyncState::Done &&
            client.GetQueueStatus().wal == 0;
    };
    const auto expectState = [&](const std::function<bool()>& predicate) {
        const bool ok = WaitFor(predicate, 40000);
        if (!ok) ui.DumpLogTail();
        REQUIRE_TRUE(ok);
    };
    {
        ServerEngine server(sc, &ui); REQUIRE_TRUE(server.Start());
        ClientEngine client(cc, &ui); REQUIRE_TRUE(client.Start());
        expectState([&]{return read(file) == "generation A" && settled(server, client);});
        eraseSource();
        expectState([&]{return read(currentArchive(1)) == "generation A" && !fs::exists(file)
            && settled(server, client);});
        REQUIRE_TRUE(createSource("generation A") != firstId);
        expectState([&]{return read(file) == "generation A" && settled(server, client);});
        eraseSource();
        expectState([&]{return read(currentArchive(2)) == "generation A" && !fs::exists(file)
            && settled(server, client);});
        REQUIRE_TRUE(createSource("generation C") != firstId);
        expectState([&]{return read(file) == "generation C" && settled(server, client);});
        client.Stop();
        server.Stop();
    }
    {
        // Replayed delete after a restart cannot touch the current generation.
        std::wstring archived;
        REQUIRE_TRUE(FileVersionStore::ArchiveDeletedGeneration(root.wstring(), dest.wstring(), file.wstring(),
            firstId, (root / L".fsync_state" / relative).wstring(), archived));
        EXPECT_TRUE(archived.empty());
        EXPECT_EQ(read(file), std::string("generation C"));
        EXPECT_EQ(read(currentArchive(1)), std::string("generation A"));
        write(currentArchive(3), "reserved by operator");
        ServerEngine server(sc, &ui); REQUIRE_TRUE(server.Start());
        ClientEngine client(cc, &ui); REQUIRE_TRUE(client.Start());
        expectState([&]{return read(file) == "generation C" && settled(server, client);});
        // Delete/recreate in the same watcher window while the old ID is known.
        eraseSource();
        createSource("generation D");
        expectState([&]{return read(currentArchive(4)) == "generation C" && read(file) == "generation D"
            && settled(server, client);});
        EXPECT_EQ(read(currentArchive(3)), std::string("reserved by operator"));
        server.Stop();
        eraseSource();
        expectState([&]{return client.GetQueueStatus().wal > 0;});
        REQUIRE_TRUE(server.Start());
        expectState([&]{return read(currentArchive(5)) == "generation D" && !fs::exists(file)
            && settled(server, client);});
        createSource("generation E");
        expectState([&]{return read(file) == "generation E" && settled(server, client);});
        client.Stop();
        server.Stop();
    }
    sc.noResyncDeleted = true;
    {
        ServerEngine server(sc, &ui); REQUIRE_TRUE(server.Start());
        ClientEngine client(cc, &ui); REQUIRE_TRUE(client.Start());
        expectState([&]{return read(file) == "generation E" && settled(server, client);});
        eraseSource();
        // Wait for the watcher and the client deletion ACK to traverse the normal path.
        Sleep(1200);
        expectState([&]{return settled(server, client);});
        EXPECT_EQ(read(file), std::string("generation E"));
        EXPECT_FALSE(fs::exists(currentArchive(6)));
        client.Stop();
        server.Stop();
    }
    fs::remove_all(base, ec);
}

TEST(source_deleted_skips_pending_and_partial_transfer_on_same_session) {
    wchar_t temp[MAX_PATH]{}, longTemp[MAX_PATH]{};
    REQUIRE_TRUE(GetTempPathW(MAX_PATH, temp) > 0);
    REQUIRE_TRUE(GetLongPathNameW(temp, longTemp, MAX_PATH) > 0);
    const auto base = fs::path(longTemp) / (L"fs_gone_" + std::to_wstring(GetCurrentProcessId()) +
        L"_" + std::to_wstring(GetTickCount64()));
    struct Cleanup {
        fs::path directory;
        ~Cleanup() { std::error_code ignored; fs::remove_all(directory, ignored); }
    } cleanup{base};
    const auto source = base / L"src", storage = base / L"dst";
    REQUIRE_TRUE(fs::create_directories(source / L"folder"));
    REQUIRE_TRUE(fs::create_directories(storage));

    const std::string data[] = {"first", "partial file", "next queued file"};
    const std::string names[] = {"folder\\before.txt", "partial.txt", "next.txt"};
    std::vector<TreeEntry> entries;
    for (size_t index = 0; index < std::size(data); ++index) {
        const auto path = source / Utf8ToWide(names[index]);
        std::ofstream file(path, std::ios::binary);
        file << data[index];
        file.close();
        REQUIRE_TRUE(file.good());
        const auto id = GetFileInstanceId(path.wstring());
        REQUIRE_TRUE(IsValidFileInstanceId(id));
        entries.push_back({names[index], data[index].size(), 0, id});
    }

    ServerEngine::Config config;
    config.port = FreeLoopbackPort();
    REQUIRE_TRUE(config.port != 0);
    config.token = "source-deleted-loopback";
    config.serverRootUtf16 = storage.wstring();
    config.extFilterSpec = "*.txt";
    config.sched.mode = SchedMode::Window;
    config.sched.windowStartMin = config.sched.windowEndMin = 0;
    config.verificationOptionsFromDialog = true;
    config.fastUnchangedEnabled = false;
    RecordingUi ui;
    ServerEngine server(config, &ui);
    REQUIRE_TRUE(server.Start());

    struct SocketGuard {
        SOCKET value = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        ~SocketGuard() { if (value != INVALID_SOCKET) closesocket(value); }
    } peer;
    REQUIRE_TRUE(peer.value != INVALID_SOCKET);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(config.port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    REQUIRE_TRUE(connect(peer.value, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
    REQUIRE_TRUE(SetSocketNonBlocking(peer.value, true));
    FrameCodec codec(peer.value);
    std::atomic<bool> stop{false};
    std::string error;
    std::vector<uint8_t> payload;
    const auto send = [&](MsgType type) {
        REQUIRE_TRUE(codec.SendFrame(type, payload.data(), static_cast<uint32_t>(payload.size()), 5000, stop, error));
    };
    std::vector<FileEventMsg> deletes;
    const auto receive = [&](MsgType expected) {
        for (unsigned control = 0; control < 12; ++control) {
            MsgType type{};
            const bool received = codec.RecvFrame(type, payload, 10000, stop, error);
            if (!received) ui.DumpLogTail();
            REQUIRE_TRUE(received);
            if (type == expected) return;
            if (type == MsgType::HEARTBEAT) {
                payload.clear();
                send(MsgType::HEARTBEAT_ACK);
            } else if (type == MsgType::CLIENT_DELETE_ACK) {
                FileEventMsg ack{};
                REQUIRE_TRUE(Unmarshal(payload.data(), static_cast<uint32_t>(payload.size()), ack));
                deletes.push_back(std::move(ack));
            } else {
                REQUIRE_TRUE(type == MsgType::HEARTBEAT_ACK);
            }
        }
        REQUIRE_TRUE(false);
    };
    HelloMsg hello;
    hello.hostname = "source-deleted-test";
    hello.ip = "127.0.0.1";
    hello.watchRoot = WideToUtf8(source.wstring());
    hello.token = config.token;
    hello.exeFolder = "source-deleted-test";
    REQUIRE_TRUE(Marshal(hello, payload));
    send(MsgType::HELLO);
    receive(MsgType::HELLO_ACK);
    REQUIRE_TRUE(Marshal(entries, payload));
    send(MsgType::TREE_SNAPSHOT);
    REQUIRE_TRUE(WaitFor([&]{
        const auto list=server.ClientListDetails();
        return list.size()==1 && list[0].files.loading && !list[0].files.known && !list[0].files.total;
    },5000));
    payload = {1};
    send(MsgType::TREE_END);

    REQUIRE_TRUE(Marshal(ResyncMsg{names[2]},payload));
    send(MsgType::SOURCE_MISSING_NOTICE);
    const auto expectRequest = [&](size_t index) {
        receive(MsgType::V5_SIGNATURE_PAGE);
        V5SignaturePage page;
        REQUIRE_TRUE(Unpack(payload.data(), static_cast<uint32_t>(payload.size()), page));
        REQUIRE_EQ(page.path, names[index]);
        REQUIRE_EQ(page.expectedInstanceId, entries[index].instanceId);
        REQUIRE_TRUE(page.last);
        return page;
    };
    const auto deleteActive = [&](size_t index) {
        FileEventMsg deleted{};
        deleted.action = FileAction::Deleted;
        deleted.relPath = names[index];
        deleted.instanceId = entries[index].instanceId;
        REQUIRE_TRUE(Marshal(deleted, payload));
        send(MsgType::FILE_EVENT);
        REQUIRE_TRUE(Marshal(ResyncMsg{names[index]}, payload));
        send(MsgType::FILE_DEFERRED);
    };

    const auto writeLiteral = [&](size_t index, const V5SignaturePage& page, uint32_t count) {
        V5Begin begin;
        begin.path = names[index];
        begin.size = data[index].size();
        begin.baseSha = page.baseSha;
        REQUIRE_TRUE(Sha256::HashBuffer(data[index].data(), data[index].size(), begin.targetSha.data()));
        REQUIRE_TRUE(Pack(begin, payload));
        send(MsgType::V5_BEGIN);
        V5Check check;
        check.path = names[index];
        check.length = count;
        REQUIRE_TRUE(Sha256::HashBuffer(data[index].data(), count, check.sha.data()));
        REQUIRE_TRUE(Pack(check, payload));
        send(MsgType::V5_CHECK);
        receive(MsgType::V5_NEED);
        V5Need answer;
        REQUIRE_TRUE(Unpack(payload.data(), static_cast<uint32_t>(payload.size()), answer));
        REQUIRE_TRUE(answer.need && answer.path == names[index] && answer.dest == 0);
        V5Bytes bytes;
        bytes.path = names[index];
        bytes.data.assign(data[index].begin(), data[index].begin() + count);
        REQUIRE_TRUE(Pack(bytes, payload));
        send(MsgType::V5_BYTES);
        return begin.targetSha;
    };

    expectRequest(0);
    REQUIRE_TRUE(fs::remove(source / Utf8ToWide(names[0])));
    REQUIRE_TRUE(fs::remove(source / L"folder"));
    deleteActive(0);

    const auto partial = expectRequest(1);
    constexpr uint32_t partialBytes = 3;
    writeLiteral(1, partial, partialBytes);
    const auto stageRoot = storage / L".fsync_state" / L"transfer_stage";
    fs::path partialStage;
    REQUIRE_TRUE(WaitFor([&] {
        if (!fs::is_directory(stageRoot)) return false;
        for (const auto& entry : fs::recursive_directory_iterator(stageRoot)) {
            std::error_code error;
            if (entry.path().extension() == L".tmp" && entry.file_size(error) == partialBytes && !error) {
                partialStage = entry.path();
                return true;
            }
        }
        return false;
    }, 5000));
    REQUIRE_TRUE(fs::remove(source / Utf8ToWide(names[1])));
    deleteActive(1);

    const auto next = expectRequest(2);
    EXPECT_FALSE(fs::exists(partialStage));
    const auto sha = writeLiteral(2, next, static_cast<uint32_t>(data[2].size()));
    FileDoneMsg done{};
    done.relPath = names[2];
    done.finalSize = data[2].size();
    std::copy(sha.begin(), sha.end(), done.sha256);
    REQUIRE_TRUE(Marshal(done, payload));
    send(MsgType::V5_FINISH);
    receive(MsgType::FILE_COMMITTED);
    REQUIRE_EQ(deletes.size(), size_t(2));
    for (size_t index = 0; index < deletes.size(); ++index) {
        EXPECT_TRUE(deletes[index].action == FileAction::Deleted);
        EXPECT_EQ(deletes[index].relPath, names[index]);
        EXPECT_EQ(deletes[index].instanceId, entries[index].instanceId);
    }
    std::wstring relative;
    REQUIRE_TRUE(server_data_layout::DataRelative("127.0.0.1", source.wstring(), relative));
    const auto destination = storage / relative;
    EXPECT_FALSE(fs::exists(destination / Utf8ToWide(names[0])));
    EXPECT_FALSE(fs::exists(destination / Utf8ToWide(names[1])));
    std::ifstream committed(destination / Utf8ToWide(names[2]), std::ios::binary);
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(committed), {}), data[2]);
    EXPECT_EQ(ui.CountMatching("SOURCE_DELETED_SKIP", "", "phase=before_offer"), size_t(0));
    EXPECT_EQ(ui.CountMatching("SOURCE_DELETE_OBSERVED", "", ""), size_t(0));
    EXPECT_EQ(ui.CountMatching("SOURCE_DELETE_SKIP", "", ""), size_t(0));
    EXPECT_EQ(ui.CountMatching("SOURCE_DELETED_SKIP", "before.txt", "phase=before_transfer"), size_t(0));
    EXPECT_EQ(ui.CountMatching("SOURCE_DELETED_SKIP", names[1], "phase=partial_transfer"), size_t(0));
    EXPECT_EQ(ui.CountMatching("WAITING_STABLE", "", ""), size_t(0));
    REQUIRE_TRUE(WaitFor([&] {
        const auto progress = server.GetProgress();
        return progress.skipped == 2 && progress.updated == 1 && progress.failed == 0 && progress.pending == 0;
    }, 5000));
    EXPECT_EQ(server.ClientListDetails().size(), size_t(1));
}

TEST(latest_only_relay_is_opt_in_for_each_peer_ip) {
    LatestOnlyRelayPolicy policy;
    EXPECT_FALSE(policy.IsEnabled("127.0.0.1"));
    EXPECT_FALSE(policy.SetEnabled("127.0.0.*", true));
    REQUIRE_TRUE(policy.SetEnabled("127.0.0.1", true));
    EXPECT_TRUE(policy.IsEnabled("127.0.0.1"));
    EXPECT_FALSE(policy.IsEnabled("127.0.0.10"));
    LatestOnlyRelayPolicy restored;
    restored.Load(policy.Serialize());
    EXPECT_TRUE(restored.IsEnabled("127.0.0.1"));
    EXPECT_FALSE(restored.IsEnabled("127.0.0.10"));
    REQUIRE_TRUE(restored.SetEnabled("127.0.0.1", false));
    EXPECT_FALSE(restored.IsEnabled("127.0.0.1"));
}

TEST(latest_only_relay_keeps_one_verified_copy_per_path) {
    wchar_t temp[MAX_PATH]{}, longTemp[MAX_PATH]{};
    REQUIRE_TRUE(GetTempPathW(MAX_PATH, temp) > 0);
    REQUIRE_TRUE(GetLongPathNameW(temp, longTemp, MAX_PATH) > 0);
    const auto base = fs::path(longTemp) / (L"fs_relay_" + std::to_wstring(GetCurrentProcessId()) +
        L"_" + std::to_wstring(GetTickCount64()));
    struct Cleanup {
        fs::path directory;
        ~Cleanup() { std::error_code ignored; fs::remove_all(directory, ignored); }
    } cleanup{base};
    const auto source = base / L"relay", storage = base / L"server";
    REQUIRE_TRUE(fs::create_directories(source));
    REQUIRE_TRUE(fs::create_directories(storage));

    std::wstring relative;
    REQUIRE_TRUE(server_data_layout::DataRelative("127.0.0.1", source.wstring(), relative));
    const auto destination = storage / relative;
    const auto report = destination / L"report.txt";
    const auto read = [](const fs::path& path) {
        std::ifstream file(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), {});
    };
    const std::string first = "AAAA", second = "BBBB", third = "CCCC";
    const std::string firstId(40, 'a'), secondId(40, 'b'), thirdId(40, 'c'), fourthId(40, 'd');
    const std::string name = "report.txt";
    const auto sha = [](const std::string& bytes) {
        std::array<uint8_t, 32> digest{};
        REQUIRE_TRUE(Sha256::HashBuffer(bytes.data(), bytes.size(), digest.data()));
        return digest;
    };

    ServerEngine::Config config;
    config.port = FreeLoopbackPort();
    REQUIRE_TRUE(config.port != 0);
    config.token = "latest-only-relay-test";
    config.serverRootUtf16 = storage.wstring();
    config.extFilterSpec = "*.txt";
    config.sched.mode = SchedMode::Window;
    config.sched.windowStartMin = config.sched.windowEndMin = 0;
    config.verificationOptionsFromDialog = true;
    config.fastUnchangedEnabled = true;
    config.latestOnlyRelayPolicy = std::make_shared<LatestOnlyRelayPolicy>();
    REQUIRE_TRUE(config.latestOnlyRelayPolicy->SetEnabled("127.0.0.1", true));
    RecordingUi ui;
    ServerEngine server(config, &ui);
    REQUIRE_TRUE(server.Start());

    // Use a raw peer to control physical file identities across replacements.
    const auto withPeer = [&](const std::vector<TreeEntry>& inventory, const auto& exercise) {
        struct SocketGuard {
            SOCKET value = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            ~SocketGuard() { if (value != INVALID_SOCKET) closesocket(value); }
        } peer;
        REQUIRE_TRUE(peer.value != INVALID_SOCKET);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(config.port);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        REQUIRE_TRUE(connect(peer.value, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
        REQUIRE_TRUE(SetSocketNonBlocking(peer.value, true));
        FrameCodec codec(peer.value);
        std::atomic<bool> stop{false};
        std::string error;
        std::vector<uint8_t> payload;
        const auto send = [&](MsgType type) {
            REQUIRE_TRUE(codec.SendFrame(type, payload.data(), static_cast<uint32_t>(payload.size()), 5000, stop, error));
        };
        const auto receive = [&](MsgType expected) {
            for (unsigned control = 0; control < 12; ++control) {
                MsgType type{};
                const bool received = codec.RecvFrame(type, payload, 10000, stop, error);
                if (!received || (type != expected && type != MsgType::HEARTBEAT &&
                                  type != MsgType::HEARTBEAT_ACK)) ui.DumpLogTail();
                REQUIRE_TRUE(received);
                if (type == expected) return;
                if (type == MsgType::HEARTBEAT) {
                    payload.clear();
                    send(MsgType::HEARTBEAT_ACK);
                } else {
                    REQUIRE_TRUE(type == MsgType::HEARTBEAT_ACK);
                }
            }
            REQUIRE_TRUE(false);
        };
        HelloMsg hello;
        hello.hostname = "latest-only-relay";
        hello.ip = kNamedExclusionsCapability;
        hello.watchRoot = WideToUtf8(source.wstring());
        hello.token = config.token;
        hello.exeFolder = "relay";
        REQUIRE_TRUE(Marshal(hello, payload));
        send(MsgType::HELLO);
        receive(MsgType::HELLO_ACK);
        if (!inventory.empty()) {
            REQUIRE_TRUE(Marshal(inventory, payload));
            send(MsgType::TREE_SNAPSHOT);
        }
        payload = {1};
        send(MsgType::TREE_END);
        exercise(payload, send, receive);
    };
    std::string committedId;
    withPeer({}, [&](auto& payload, const auto& send, const auto& receive) {
        const auto sendEvent = [&](FileAction action, const std::string& path, const std::string& id, size_t size) {
            FileEventMsg event{};
            event.action = action;
            event.relPath = path;
            event.size = size;
            event.instanceId = id;
            REQUIRE_TRUE(Marshal(event, payload));
            send(MsgType::FILE_EVENT);
        };
        const auto transfer = [&](const std::string& path, const std::string& id, const std::string& bytes,
                                  const std::array<uint8_t, 32>& baseSha) {
            sendEvent(FileAction::Modified, path, id, bytes.size());
            receive(MsgType::V5_SIGNATURE_PAGE);
            V5SignaturePage page;
            REQUIRE_TRUE(Unpack(payload.data(), static_cast<uint32_t>(payload.size()), page));
            REQUIRE_EQ(page.path, path);
            REQUIRE_EQ(page.expectedInstanceId, id);
            REQUIRE_EQ(page.baseSha, baseSha);
            REQUIRE_TRUE(page.last);
            const auto digest = sha(bytes);
            FileDoneMsg done{};
            done.relPath = path;
            done.finalSize = bytes.size();
            std::copy(digest.begin(), digest.end(), done.sha256);
            if (digest == baseSha) {
                REQUIRE_TRUE(Marshal(done, payload));
                send(MsgType::V5_UNCHANGED);
            } else {
                V5Begin begin{path, bytes.size(), digest, baseSha};
                REQUIRE_TRUE(Pack(begin, payload));
                send(MsgType::V5_BEGIN);
                V5Check check{path, 0, static_cast<uint32_t>(bytes.size()), digest};
                REQUIRE_TRUE(Pack(check, payload));
                send(MsgType::V5_CHECK);
                receive(MsgType::V5_NEED);
                V5Need need;
                REQUIRE_TRUE(Unpack(payload.data(), static_cast<uint32_t>(payload.size()), need));
                REQUIRE_TRUE(need.need && need.path == path && need.dest == 0);
                V5Bytes literal;
                literal.path = path;
                literal.data.assign(bytes.begin(), bytes.end());
                REQUIRE_TRUE(Pack(literal, payload));
                send(MsgType::V5_BYTES);
                REQUIRE_TRUE(Marshal(done, payload));
                send(MsgType::V5_FINISH);
            }
            receive(MsgType::FILE_COMMITTED);
            FileDoneMsg ack{};
            REQUIRE_TRUE(Unmarshal(payload.data(), static_cast<uint32_t>(payload.size()), ack));
            REQUIRE_EQ(ack.relPath, path);
            REQUIRE_EQ(ack.finalSize, bytes.size());
            EXPECT_TRUE(std::equal(digest.begin(), digest.end(), ack.sha256));
        };
        transfer(name, firstId, first, {});
        REQUIRE_EQ(read(report), first);
        transfer(name, secondId, second, sha(first));
        REQUIRE_EQ(read(report), second);
        const auto beforeUnchanged = GetFileInstanceId(report.wstring());
        REQUIRE_TRUE(IsValidFileInstanceId(beforeUnchanged));
        transfer(name, thirdId, second, sha(second));
        EXPECT_EQ(GetFileInstanceId(report.wstring()), beforeUnchanged);
        EXPECT_EQ(read(report), second);
        EXPECT_FALSE(fs::exists(destination / L"report (1).txt"));
        EXPECT_FALSE(fs::exists(destination / L"report (2).txt"));

        sendEvent(FileAction::Deleted, name, thirdId, 0);
        receive(MsgType::CLIENT_DELETE_ACK);
        FileEventMsg deleted{};
        REQUIRE_TRUE(Unmarshal(payload.data(), static_cast<uint32_t>(payload.size()), deleted));
        EXPECT_EQ(deleted.relPath, name);
        EXPECT_EQ(deleted.instanceId, thirdId);
        EXPECT_EQ(read(report), second);
        EXPECT_FALSE(fs::exists(destination / L"report (Client_DL(1)).txt"));

        transfer(name, fourthId, third, sha(second));
        REQUIRE_EQ(read(report), third);
        transfer("literal (1).txt", firstId, first, {});
        EXPECT_EQ(read(destination / L"literal (1).txt"), first);
        EXPECT_FALSE(fs::exists(destination / L"literal.txt"));
        committedId = GetFileInstanceId(report.wstring());
        REQUIRE_TRUE(IsValidFileInstanceId(committedId));
    });

    REQUIRE_TRUE(WaitFor([&] { return server.ClientListDetails().empty(); }, 10000));
    const auto expectedHash = sha(third);
    withPeer({TreeEntry{name, third.size(), 0, firstId}}, [&](auto& payload, const auto& send, const auto& receive) {
        receive(MsgType::VERIFY_BATCH_REQUEST);
        std::vector<TreeEntry> batch;
        REQUIRE_TRUE(Unmarshal(payload.data(), static_cast<uint32_t>(payload.size()), batch));
        REQUIRE_EQ(batch.size(), size_t(1));
        REQUIRE_EQ(batch.front().relPath, name);
        REQUIRE_EQ(batch.front().instanceId, firstId);
        payload = fast_unchanged::Encode({{true, expectedHash}});
        send(MsgType::VERIFY_BATCH_HASHES);
        receive(MsgType::VERIFY_BATCH_ACK);
        REQUIRE_EQ(payload, std::vector<uint8_t>{1});
    });
    EXPECT_EQ(read(report), third);
    EXPECT_EQ(GetFileInstanceId(report.wstring()), committedId);
    EXPECT_FALSE(fs::exists(destination / L"report (1).txt"));
    EXPECT_FALSE(fs::exists(destination / L"report (2).txt"));
}

TEST(source_deleted_live_client_continues_after_delete_pending) {
    wchar_t temp[MAX_PATH]{}, longTemp[MAX_PATH]{};
    REQUIRE_TRUE(GetTempPathW(MAX_PATH, temp) > 0);
    REQUIRE_TRUE(GetLongPathNameW(temp, longTemp, MAX_PATH) > 0);
    const auto base = fs::path(longTemp) / (L"fs_rm_" + std::to_wstring(GetCurrentProcessId()) +
        L"_" + std::to_wstring(GetTickCount64()));
    struct Cleanup {
        fs::path directory;
        ~Cleanup() { std::error_code ignored; fs::remove_all(directory, ignored); }
    } cleanup{base};
    const auto source = base / L"src", storage = base / L"dst";
    REQUIRE_TRUE(fs::create_directories(source));
    REQUIRE_TRUE(fs::create_directories(storage));
    REQUIRE_TRUE(fs::create_directories(base / L"logs"));

    constexpr uint64_t size = 8 * 1024 * 1024;
    const auto removed = source / L"remove-while-sending.txt";
    {
        std::ofstream file(removed, std::ios::binary);
        file << "confirmed deleted during transfer";
        file.seekp(size - 1);
        file.put('!');
        file.close();
        REQUIRE_TRUE(file.good());
        fs::last_write_time(removed, fs::file_time_type::clock::now() - std::chrono::minutes(1));
    }

    ServerEngine::Config config;
    config.port = FreeLoopbackPort();
    REQUIRE_TRUE(config.port != 0);
    config.token = "source-deleted-live";
    config.serverRootUtf16 = storage.wstring();
    config.extFilterSpec = "*.txt";
    config.maxActiveTransfers = 1;
    config.inboundBytesPerSecond = 1024 * 1024;
    config.adaptiveServerFlow = false;
    config.sched.mode = SchedMode::Window;
    config.sched.windowStartMin = config.sched.windowEndMin = 0;
    config.verificationOptionsFromDialog = true;
    config.fastUnchangedEnabled = false;
    RecordingUi ui;
    ServerEngine server(config, &ui);
    REQUIRE_TRUE(server.Start());
    ClientEngine::Config clientConfig;
    clientConfig.port = config.port;
    clientConfig.token = config.token;
    clientConfig.serverIp = "127.0.0.1";
    clientConfig.watchRootUtf16 = source.wstring();
    clientConfig.queueDirectory = (base / L"wal").wstring();
    clientConfig.logDirectory = (base / L"logs").wstring();
    ClientEngine client(clientConfig, &ui);
    REQUIRE_TRUE(client.Start());
    const auto stageRoot = storage / L".fsync_state" / L"transfer_stage";
    fs::path removedStage;
    const bool partial = WaitFor([&] {
        if (!fs::is_directory(stageRoot)) return false;
        for (const auto& entry : fs::recursive_directory_iterator(stageRoot)) {
            std::error_code error;
            if (entry.path().extension() != L".tmp") continue;
            const auto written = entry.file_size(error);
            if (!error && written > 0 && written < size) {
                removedStage = entry.path();
                return true;
            }
        }
        return false;
    }, 10000);
    if (!partial) ui.DumpLogTail();
    REQUIRE_TRUE(partial);
    REQUIRE_TRUE(DeleteFileW(removed.c_str()));
    const auto following = source / L"continue.txt";
    {
        std::ofstream file(following, std::ios::binary);
        file << "continue after deletion";
        file.close();
        REQUIRE_TRUE(file.good());
        fs::last_write_time(following, fs::file_time_type::clock::now() - std::chrono::minutes(1));
    }
    std::wstring relative;
    REQUIRE_TRUE(server_data_layout::DataRelative(clientConfig.serverIp, source.wstring(), relative));
    const auto destination = storage / relative;
    const bool finished = WaitFor([&] {
        const auto progress = server.GetProgress();
        return progress.skipped == 1 && progress.updated == 1 && progress.failed == 0 &&
            progress.pending == 0 && client.GetQueueStatus().wal == 0;
    }, 15000);
    if (!finished) ui.DumpLogTail();
    REQUIRE_TRUE(finished);
    EXPECT_FALSE(fs::exists(removed));
    EXPECT_FALSE(fs::exists(removedStage));
    EXPECT_FALSE(fs::exists(destination / removed.filename()));
    std::ifstream committed(destination / following.filename(), std::ios::binary);
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(committed), {}), std::string("continue after deletion"));
    EXPECT_EQ(ui.CountMatching("SOURCE_DELETED_SKIP", "remove-while-sending.txt", "phase=partial_transfer"), size_t(0));
    EXPECT_EQ(ui.CountMatching("WAITING_STABLE", "remove-while-sending.txt", ""), size_t(0));
    EXPECT_EQ(ui.CountMatching("RECONNECT:", "", ""), size_t(0));
    EXPECT_EQ(server.ClientListDetails().size(), size_t(1));
}

TEST(copy_exit_rejects_missing_invalid_and_mismatched_authorization) {
    exe_copy::Digest referenceMac{};
    REQUIRE_TRUE(exit_authorization::RequestMac(exe_copy::Wire{}, "sync-token", referenceMac));
    EXPECT_EQ(Sha256ToHex(referenceMac.data()),
        std::string("dbcd0bc02913597c8ceb199921641319659b7583892b4c20bc1b1b6fce89abe2"));

    exe_copy::Record request;
    request.kind = exe_copy::Kind::Request;
    request.boot.front() = 1;
    request.job.front() = 2;
    request.root.front() = 3;
    exit_authorization::AuthorizedRequest payload{};
    REQUIRE_TRUE(exit_authorization::Encode(request, "sync-token", payload));
    exe_copy::Record decoded;
    REQUIRE_TRUE(exit_authorization::Decode(payload.data(), payload.size(), "sync-token", decoded));
    EXPECT_TRUE(exe_copy::SameRecord(request, decoded));
    EXPECT_FALSE(exit_authorization::Decode(payload.data(), payload.size(), "wrong-token", decoded));
    EXPECT_FALSE(exit_authorization::Decode(payload.data(), exe_copy::Wire{}.size(), "sync-token", decoded));
    for (const auto index : {size_t(16), size_t(48), size_t(64), payload.size()-1}) {
        auto altered = payload;
        altered[index] ^= 0x01;
        EXPECT_FALSE(exit_authorization::Decode(altered.data(), altered.size(), "sync-token", decoded));
    }
    EXPECT_FALSE(exit_authorization::CheckPassword(L""));
    EXPECT_FALSE(exit_authorization::CheckPassword(L"incorrect"));
}

TEST(log_file_has_one_windows_line_per_dialog_record) {
    wchar_t temp[MAX_PATH]{};
    REQUIRE_TRUE(GetTempPathW(MAX_PATH, temp) > 0);
    const auto path = fs::path(temp) /
        (L"log-display-" + std::to_wstring(GetCurrentProcessId()) +
         L"-" + std::to_wstring(GetTickCount64()) + L".log");
    Logger logger;
    REQUIRE_TRUE(logger.Open(path.wstring(), true));
    std::vector<std::string> dialog;
    logger.SetSink([](void* captured, LogLevel, const std::string& line) {
        static_cast<std::vector<std::string>*>(captured)->push_back(line);
    }, &dialog);
    logger.Log(LogLevel::Info, u8"\u0110\u1ed3ng b\u1ed9\r\nđã xong");
    logger.Log(LogLevel::Warn, "Path\tunavailable\n");
    std::vector<uint8_t> bytes;
    REQUIRE_TRUE(logger.Snapshot(bytes));
    REQUIRE_EQ(dialog.size(), size_t(2));
    EXPECT_TRUE(dialog[0].find(u8"\u0110\u1ed3ng b\u1ed9 đã xong") != std::string::npos);
    EXPECT_TRUE(dialog[1].find("Path unavailable") != std::string::npos);
    EXPECT_TRUE(dialog[0].find_first_of("\r\n\t") == std::string::npos);
    EXPECT_TRUE(dialog[1].find_first_of("\r\n\t") == std::string::npos);
    EXPECT_EQ(std::string(bytes.begin(), bytes.end()),
        std::string("\xef\xbb\xbf") + dialog[0] + "\r\n" + dialog[1] + "\r\n");
    logger.Close();
    std::error_code ignored;
    fs::remove(path, ignored);
}

TEST(copy_exit_authorization_reaches_only_the_requested_client) {
    wchar_t temp[MAX_PATH]{};
    REQUIRE_TRUE(GetTempPathW(MAX_PATH, temp) > 0);
    const auto base = fs::path(temp) /
        (L"exit_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64()));
    const auto watch = base / L"src";
    const auto root = base / L"dst";
    std::error_code ec;
    REQUIRE_TRUE(fs::create_directories(watch, ec) && !ec);
    REQUIRE_TRUE(fs::create_directories(root, ec) && !ec);
    ServerEngine::Config sc;
    sc.port = FreeLoopbackPort();
    REQUIRE_TRUE(sc.port != 0);
    sc.token = "copy-exit-loopback";
    sc.serverRootUtf16 = root.wstring();
    sc.extFilterSpec = "*";
    sc.sched.mode = SchedMode::Window;
    sc.sched.windowStartMin = sc.sched.windowEndMin = 0;
    ClientEngine::Config cc;
    cc.port = sc.port;
    cc.serverIp = "127.0.0.1";
    cc.token = sc.token;
    cc.watchRootUtf16 = watch.wstring();
    exe_copy::Record request;
    request.kind = exe_copy::Kind::Request;
    request.root[0] = 1;
    request.boot[0] = 2;
    request.job[0] = 3;
    class ExitUi final : public RecordingUi {
    public:
        exe_copy::Record expected;
        std::atomic<bool> authorized{false};
        void OnClientExitForCopy(const exe_copy::Record& observed) override {
            authorized.store(exe_copy::SameRecord(expected, observed));
        }
    } ui;
    ui.expected = request;
    ServerEngine server(sc, &ui);
    REQUIRE_TRUE(server.Start());
    ClientEngine client(cc, &ui);
    REQUIRE_TRUE(client.Start());
    REQUIRE_TRUE(WaitFor([&] {
        const auto hosts = server.ClientListDetails();
        return hosts.size() == 1 && hosts.front().syncState == HostSyncState::Done;
    }, 20000));
    const auto target = server.ClientListDetails().front();
    std::string error;
    EXPECT_FALSE(server.RequestClientExitForCopy(target.hostKey, target.ip, "different-watch-root", request, error));
    REQUIRE_TRUE(server.RequestClientExitForCopy(target.hostKey, target.ip, target.watchRoot, request, error));
    EXPECT_TRUE(WaitFor([&] { return ui.authorized.load(); }, 5000));
    client.Stop();
    server.Stop();
    fs::remove_all(base, ec);
}

TEST(copy_exit_refuses_managed_source_without_interrupting_its_session) {
    wchar_t temp[MAX_PATH]{};
    REQUIRE_TRUE(GetTempPathW(MAX_PATH, temp) > 0);
    const auto base = fs::path(temp) / (L"managed_" + std::to_wstring(GetCurrentProcessId()) +
        L"_" + std::to_wstring(GetTickCount64()));
    const auto watch = base / L"watch";
    const auto root = base / L"dst";
    std::error_code ec;
    REQUIRE_TRUE(fs::create_directories(watch, ec) && !ec);
    REQUIRE_TRUE(fs::create_directories(root, ec) && !ec);
    ServerEngine::Config sc;
    sc.port = FreeLoopbackPort();
    REQUIRE_TRUE(sc.port != 0);
    sc.token = "managed-source-loopback";
    sc.serverRootUtf16 = root.wstring();
    sc.extFilterSpec = "*";
    sc.sched.mode = SchedMode::Window;
    sc.sched.windowStartMin = sc.sched.windowEndMin = 0;
    ClientEngine::Config cc;
    cc.port = sc.port;
    cc.serverIp = "127.0.0.1";
    cc.token = sc.token;
    cc.watchRootUtf16 = watch.wstring();
    cc.centralManaged = true;
    RecordingUi ui;
    ServerEngine server(sc, &ui);
    REQUIRE_TRUE(server.Start());
    ClientEngine client(cc, &ui);
    REQUIRE_TRUE(client.Start());
    REQUIRE_TRUE(WaitFor([&] {
        const auto hosts = server.ClientListDetails();
        return hosts.size() == 1 && hosts.front().syncState == HostSyncState::Done;
    }, 20000));
    const auto target = server.ClientListDetails().front();
    EXPECT_TRUE(target.centralManaged);
    exe_copy::Record request;
    request.kind = exe_copy::Kind::Request;
    request.root[0] = 1;
    request.boot[0] = 2;
    request.job[0] = 3;
    std::string error;
    EXPECT_FALSE(server.RequestClientExitForCopy(target.hostKey, target.ip, target.watchRoot, request, error));
    EXPECT_TRUE(error.find("CENTRAL_SERVICE_UPDATE_REQUIRED") != std::string::npos);
    EXPECT_TRUE(client.IsRunning());
    EXPECT_EQ(server.ClientListDetails().size(), size_t(1));
    client.Stop();
    server.Stop();
    fs::remove_all(base, ec);
}

TEST(loopback_exact_tree_and_original_times_after_restart) {
    wchar_t tmp[MAX_PATH]{}, expanded[MAX_PATH]{};
    REQUIRE_TRUE(GetTempPathW(MAX_PATH,tmp)>0 && GetLongPathNameW(tmp,expanded,MAX_PATH)>0);
    auto base=fs::path(expanded)/(L"fst_"+std::to_wstring(GetCurrentProcessId())+L"_"+std::to_wstring(GetTickCount64()));
    struct Cleanup {
        fs::path base;
        ~Cleanup(){std::error_code ec;fs::remove_all(base,ec);}
    } cleanup{base};
    const auto source=base/L"Root", storage=base/L"Dest";
    const fs::path report=L"Ab\\C\u1ea5p 2\\Level3\\DATA";
    const fs::path empty=report/L"Empty"/L"Leaf";
    const fs::path file=report/L"A.csv";
    const fs::path live=L"Live\\Nested\\Empty";
    REQUIRE_TRUE(fs::create_directories(source/empty));
    REQUIRE_TRUE(fs::create_directories(storage));
    auto put=[](const fs::path& path,const char* bytes) {
        std::ofstream out(path,std::ios::binary|std::ios::trunc);
        out<<bytes;out.close();return out.good();
    };
    auto content=[](const fs::path& path) {
        std::ifstream in(path,std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in),std::istreambuf_iterator<char>());
    };
    auto stamp=[](const fs::path& path,uint64_t n){
        auto c=retention::AsFileTime(132000000000000001ULL+n);
        auto w=retention::AsFileTime(133000000000000003ULL+n);
        UniqueHandle h(CreateFileW(path.c_str(),FILE_WRITE_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
            nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        return h && h.get()!=INVALID_HANDLE_VALUE && SetFileTime(h.get(),&c,nullptr,&w);
    };
    REQUIRE_TRUE(put(source/file,"generation one"));
    REQUIRE_TRUE(put(source/report/L"Zero.bin",""));
    auto stampTree=[&]{
        uint64_t n=0;
        for(const auto& item:fs::recursive_directory_iterator(source))
            if(!stamp(item.path(),++n))return false;
        return stamp(source,++n);
    };
    REQUIRE_TRUE(stampTree());
    ServerEngine::Config sc;
    sc.serverRootUtf16=storage.wstring();sc.port=FreeLoopbackPort();sc.token="directory-times";
    REQUIRE_TRUE(sc.port!=0);
    sc.extFilterSpec="*";sc.noResyncDeleted=false;sc.sched.mode=SchedMode::Window;
    sc.sched.windowStartMin=sc.sched.windowEndMin=0;
    RecordingUi ui;
    ServerEngine server(sc,&ui);
    REQUIRE_TRUE(server.Start());
    ClientEngine::Config cc;
    cc.serverIp="127.0.0.1";cc.port=sc.port;cc.token=sc.token;cc.watchRootUtf16=source.wstring();
    cc.queueDirectory=(base/L"queue").wstring();cc.logDirectory=(base/L"diagnostics").wstring();
    REQUIRE_TRUE(fs::create_directories(cc.logDirectory));
    std::wstring relative;
    REQUIRE_TRUE(server_data_layout::DataRelative(cc.serverIp,source.wstring(),relative));
    auto destination=storage/relative;
    auto equal=[&](const fs::path& a,const fs::path& b) {
        WIN32_FILE_ATTRIBUTE_DATA x{},y{};
        if(!GetFileAttributesExW(a.c_str(),GetFileExInfoStandard,&x) ||
           !GetFileAttributesExW(b.c_str(),GetFileExInfoStandard,&y) ||
           ((x.dwFileAttributes^y.dwFileAttributes)&FILE_ATTRIBUTE_DIRECTORY) ||
           CompareFileTime(&x.ftCreationTime,&y.ftCreationTime)!=0 ||
           CompareFileTime(&x.ftLastWriteTime,&y.ftLastWriteTime)!=0)return false;
        return (x.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) || content(a)==content(b);
    };
    auto matches=[&]{
        const auto clients=server.ClientListDetails();
        if(clients.size()!=1 || clients[0].syncState!=HostSyncState::Done || !equal(source,destination))return false;
        for(const auto& item:fs::recursive_directory_iterator(source)){
            auto path=destination/item.path().lexically_relative(source);
            if(!equal(item.path(),path))return false;
            WIN32_FIND_DATAW name{};
            auto h=FindFirstFileW(path.c_str(),&name);
            if(h==INVALID_HANDLE_VALUE)return false;
            FindClose(h);
            if(path.filename().wstring()!=name.cFileName)return false;
        }
        return true;
    };
    auto wait=[&]{bool ok=WaitFor(matches,60000);if(!ok)ui.DumpLogTail();return ok;};
    {
        ClientEngine client(cc,&ui);REQUIRE_TRUE(client.Start());
        REQUIRE_TRUE(wait());
        REQUIRE_TRUE(fs::create_directories(source/live));
        REQUIRE_TRUE(stamp(source/live,200));
        REQUIRE_TRUE(stamp(source,201));
        REQUIRE_TRUE(wait()); // only directories changed
        const auto renamed=source/report/L"B.csv";
        fs::rename(source/file,renamed);
        REQUIRE_TRUE(put(source/file,"generation two") && stamp(source/file,301));
        REQUIRE_TRUE(wait());
        REQUIRE_TRUE(stamp(source/file,302)); // equal content, different times
        REQUIRE_TRUE(wait());
        REQUIRE_TRUE(stamp(source/report,450));
        REQUIRE_TRUE(wait());
        client.Stop();
    }
    // Keep the old physical file alive outside Watch to prevent ID reuse.
    fs::rename(source/file,base/L"kept.csv");
    REQUIRE_TRUE(put(source/file,"offline recreation") && stamp(source/file,501));
    {
        ClientEngine client(cc,&ui);REQUIRE_TRUE(client.Start());REQUIRE_TRUE(wait());
        bool preserved=false;
        for(const auto& item:fs::directory_iterator(destination/report))
            if(item.is_regular_file() && item.path()!=destination/file &&
               content(item.path())=="generation two")preserved=true;
        EXPECT_TRUE(preserved);
        client.Stop();
    }
    // Verify that the manifest still resolves to the intended current path.
    {ClientEngine client(cc,&ui);REQUIRE_TRUE(client.Start());REQUIRE_TRUE(wait());client.Stop();}
    server.Stop();
}

TEST(root_time_change_requires_pin_or_enrolled_identity) {
    wchar_t tmp[MAX_PATH]{};
    REQUIRE_TRUE(GetTempPathW(MAX_PATH,tmp)>0);
    const auto base=fs::path(tmp)/(L"fs_pin_"+std::to_wstring(GetCurrentProcessId())+L"_"+std::to_wstring(GetTickCount64()));
    struct Cleanup {fs::path base;~Cleanup(){std::error_code ec;fs::remove_all(base,ec);}} cleanup{base};
    const auto root=base/L"relay";
    REQUIRE_TRUE(fs::create_directories(root));
    const std::string marker(64,'a');
    {std::ofstream out(root/L".FileSyncIdentity",std::ios::binary);out<<marker;}
    std::shared_ptr<void> pinned;
    const auto id=source_retry::SessionFolderId(root.wstring(),&pinned);
    REQUIRE_TRUE(id.size()==40 && pinned);
    REQUIRE_TRUE(retention::SetDirectoryTimes(root.wstring(),{132000000000000001ULL,133000000000000003ULL}));
    EXPECT_TRUE(source_retry::ProbeDirectory(root.wstring(),id)!=ERROR_SUCCESS);
    EXPECT_TRUE(source_retry::ProbeDirectory(root.wstring(),id,{},pinned.get())==ERROR_SUCCESS);
    EXPECT_TRUE(source_retry::ProbeDirectory(root.wstring(),id,marker)==ERROR_SUCCESS);
    EXPECT_TRUE(source_retry::ProbeDirectory(root.wstring(),id,std::string(64,'b'))!=ERROR_SUCCESS);
    fs::rename(root,base/L"old");REQUIRE_TRUE(fs::create_directory(root));
    {std::ofstream out(root/L".FileSyncIdentity",std::ios::binary);out<<marker;}
    EXPECT_TRUE(source_retry::ProbeDirectory(root.wstring(),id,marker)!=ERROR_SUCCESS);
    EXPECT_TRUE(source_retry::ProbeDirectory(root.wstring(),id,{},pinned.get())!=ERROR_SUCCESS);
}
