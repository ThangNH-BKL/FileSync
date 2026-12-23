#include "framework.h"
#include "ServerEngine.h"
#include "ClientEngine.h"
#include "SourceRootGuard.h"
#include "Callbacks.h"
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>

using namespace fsyn;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

struct Observe final : IUiCallbacks {
    void OnLog(LogLevel level, const std::string& line) override {
        const auto pos = line.find("PERF_COMPARE ");
        if (pos != std::string::npos) std::printf("%s\n",line.c_str()+pos);
        else if (level == LogLevel::Error) std::printf("ERROR %s\n",line.c_str());
    }
    void OnConnState(ConnStateUi) override {}
};

int main(int argc, char** argv) {
    if (argc != 6) return 1;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    auto root = fs::current_path();
    if (!fs::exists(root/"fixture-only")) return 2;
    const auto until = Clock::now()+std::chrono::minutes(4);
    const auto exiting = [&] { return fs::exists(root/argv[4]) || Clock::now() >= until; };
    const auto port = static_cast<unsigned short>(std::stoi(argv[2]));
    Observe ui;
    if (std::string(argv[1])=="client") {
        ClientEngine::Config c;
        c.serverIp="127.0.0.1"; c.token=argv[3]; c.port=port;
        c.watchRootUtf16=(root/"src").wstring();
        c.queueDirectory=(root/"wal").wstring();
        c.logDirectory=(root/"diag").wstring();
        c.durableQueue=true;
        BY_HANDLE_FILE_INFORMATION fi{};
        auto folder=fs::exists(root/L"moved")?root/L"moved":root/L"src";
        auto h=CreateFileW(folder.c_str(), FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                           nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,nullptr);
        if (h==INVALID_HANDLE_VALUE||!GetFileInformationByHandle(h,&fi))return 8;
        CloseHandle(h);
        c.managedFolderId=source_retry::FolderId(fi);
        c.stableWatchRoot=c.watchRootUtf16;
        c.reportProblem=[](auto& code,auto& detail,auto& action,uint32_t winError,uint32_t count){
            std::printf("ISSUE %s %s %u %u\n",code.c_str(),action.c_str(),winError,count);
        };
        ClientEngine client(c,&ui);
        if (!client.Start()) return 3;
        std::puts("READY");
        while (!exiting()) std::this_thread::sleep_for(std::chrono::milliseconds(8));
        client.Stop();
        return client.LastDurableStopHealthy() ? 0 : 4;
    }
    if (std::string(argv[1])!="server") return 5;
    ServerEngine::Config s;
    s.serverRootUtf16=(root/"dst").wstring();
    s.token=argv[3]; s.port=port; s.extFilterSpec="*.txt,*.csv";
    s.sched.mode=SchedMode::Window;
    s.sched.windowStartMin=s.sched.windowEndMin=0;
    s.fastUnchangedEnabled=std::string(argv[5])!="baseline";
    s.verificationOptionsFromDialog=true; s.comparisonLogEnabled=true;
    s.limitsFromDialog=true; s.maxActiveTransfers=12;
    if (std::string(argv[5])=="relay") {
        s.latestOnlyRelayPolicy=std::make_shared<LatestOnlyRelayPolicy>();
        if (!s.latestOnlyRelayPolicy->SetEnabled("127.0.0.1",true)) return 6;
    }
    ServerEngine server(s,&ui);
    if (!server.Start()) return 7;
    std::puts("READY");
    std::string prev;
    while (!exiting()) {
        auto list=server.ClientListDetails();
        auto p=server.GetProgress();
        const std::string state = list.empty() ? "OFF" :
            list.front().syncState==HostSyncState::Error ? "FAIL" :
            list.front().syncState==HostSyncState::Done ? "DONE" : "WORK";
        const std::string key=state+" "+std::to_string(p.completed)+" "+std::to_string(p.updated)+
            " "+std::to_string(p.pending)+" "+std::to_string(p.active)+" "+
            std::to_string(p.failed)+" "+std::to_string(p.skipped);
        if (prev!=key) { std::printf("STATE %s\n",key.c_str()); prev=key; }
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
    server.Stop();
}

