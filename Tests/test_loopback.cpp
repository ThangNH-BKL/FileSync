#include "framework.h"
#include "MiniTest.h"
#include "ServerEngine.h"
#include "ClientEngine.h"
#include "Callbacks.h"
#include "Util.h"
#include "ServerDataLayout.h"
#include "PerfDiagnostics.h"
#include "FastUnchangedFile.h"
#include "FrameCodec.h"
#include "ClientHealth.h"
#include "Watcher.h"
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
    REQUIRE_TRUE(fs::remove(original));
    REQUIRE_TRUE(put(watch / nested / L"report.bin", "independent second file"));
    REQUIRE_TRUE(WaitFor([&] { return get(destination / nested / L"report.bin") == "independent second file"; }, 30000));
    EXPECT_EQ(get(preserved), std::string("first file, preserved after source deletion"));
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
        const bool ok=WaitFor([&]{const auto p=server.GetProgress();const auto hosts=server.ClientListDetails();
            return p.completed==24&&p.unchanged==unchanged&&p.updated==updated&&hosts.size()==1&&
                hosts.front().syncState==HostSyncState::Done&&hosts.front().files.Label()=="24/24";},60000);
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
    REQUIRE_TRUE(write(watch/name(2),"next")); // same-size source change, fallback to actual sync
    run(21,3);
    EXPECT_TRUE(fs::exists(dest/name(0)));EXPECT_EQ(fs::file_size(dest/name(0)),0u);
    EXPECT_EQ(read(dest/name(1)),std::string("abcd"));EXPECT_EQ(read(dest/name(2)),std::string("next"));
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
