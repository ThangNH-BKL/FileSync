// Build as FileClient.exe in an empty scratch install folder. Run once per mode
// with a separate folder because the copy guard lives for the process lifetime.
#include "../FileClient/ClientService.cpp"
#include "../Tests/test_loopback.cpp"

namespace {
using namespace fsyn::client_service;

struct RunningFixture {
    explicit RunningFixture(const ClientEngine::Config& config, const std::wstring& directory)
        : stop(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
          completion(std::async(std::launch::async, [this, config, directory] {
              ServiceContext service;
              service.stop = stop.h;
              return RunClient(service, config, directory);
          })) {}
    ~RunningFixture() { SetEvent(stop.h); }
    exe_copy::Handle stop;
    std::future<DWORD> completion;
};

TEST(controller_allows_running_guard_and_detects_exclusive_copy) {
    wchar_t temp[MAX_PATH]{};
    REQUIRE_TRUE(GetTempPathW(MAX_PATH, temp) > 0);
    const auto root = fs::path(temp) / (L"ui_guard_" + std::to_wstring(GetCurrentProcessId()));
    REQUIRE_TRUE(fs::create_directories(root / L"Logs"));
    const auto guardPath = exe_copy::GuardPath(root.wstring());
    EXPECT_FALSE(CopyBlocksController(root.wstring()));
    auto service = exe_copy::Handle(CreateFileW(guardPath.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    REQUIRE_TRUE(service);
    EXPECT_FALSE(CopyBlocksController(root.wstring()));
    service.reset();
    auto server = exe_copy::OpenRead(guardPath, 0);
    REQUIRE_TRUE(server);
    EXPECT_TRUE(CopyBlocksController(root.wstring()));
    server.reset();
    EXPECT_FALSE(CopyBlocksController(root.wstring()));
    fs::remove(guardPath);
    fs::remove(root / L"Logs");
    fs::remove(root);
}

TEST(service_validates_stop_and_flushes_wal) {
    wchar_t temp[MAX_PATH]{};
    REQUIRE_TRUE(GetTempPathW(MAX_PATH, temp) > 0);
    const auto directory = LocalDirectory(win_instance::ExecutableDirectory());
    REQUIRE_TRUE(!directory.empty());
    const fs::path state = fs::path(temp) / (L"svc_" + std::to_wstring(GetCurrentProcessId()));
    REQUIRE_TRUE(fs::create_directories(state / L"logs"));
    REQUIRE_TRUE(fs::create_directories(state / L"dst"));
    const char* copy = std::getenv("FILESYNC_TEST_COPY");

    RecordingUi ui;
    ServerEngine::Config sc;
    sc.port = FreeLoopbackPort();
    REQUIRE_TRUE(sc.port != 0);
    sc.token = "copy-service-loopback";
    sc.serverRootUtf16 = (state / L"dst").wstring();
    sc.extFilterSpec = "txt";
    sc.sched.mode = SchedMode::Window;
    sc.sched.windowStartMin = sc.sched.windowEndMin = 0;
    ServerEngine server(sc, &ui);
    REQUIRE_TRUE(server.Start());
    {
        std::ofstream file(fs::path(directory) / L"source.txt", std::ios::binary);
        file << "Service fixture content";
        REQUIRE_TRUE(file.good());
    }
    fs::last_write_time(fs::path(directory) / L"source.txt",
        fs::file_time_type::clock::now() - std::chrono::seconds(15));
    ClientEngine::Config config;
    config.serverIp = "127.0.0.1";
    config.port = sc.port;
    config.watchRootUtf16 = directory;
    config.token = sc.token;
    config.queueDirectory = (state / L"wal").wstring();
    config.logDirectory = (state / L"logs").wstring();
    RunningFixture client(config, directory);
    REQUIRE_TRUE(WaitFor([&] {
        const auto hosts = server.ClientListDetails();
        return hosts.size() == 1 && hosts.front().syncState == HostSyncState::Done;
    }, 20000));
    REQUIRE_TRUE(WaitFor([&] {
        for (const auto& entry : fs::recursive_directory_iterator(state / L"dst")) {
            if (entry.path().filename() != L"source.txt") continue;
            std::ifstream file(entry.path(), std::ios::binary);
            if (std::string(std::istreambuf_iterator<char>(file), {}) == "Service fixture content") return true;
        }
        return false;
    }, 8000));

    const auto target = server.ClientListDetails().front();
    auto guard = exe_copy::OpenRead(exe_copy::GuardPath(directory), FILE_SHARE_READ | FILE_SHARE_WRITE);
    exe_copy::Record running;
    REQUIRE_TRUE(guard && exe_copy::ReadRecord(guard.h, running));
    EXPECT_TRUE(running.kind == exe_copy::Kind::Running);
    auto request = running;
    request.kind = exe_copy::Kind::Request;
    REQUIRE_TRUE(exe_copy::Random(request.job));

    const DWORD rejected = SendExit(GetCurrentProcessId(), L"wrong-password-for-test");
    std::printf("Wrong password reply: %lu\n", rejected);
    EXPECT_EQ(rejected, DWORD(ERROR_INVALID_PASSWORD));
    EXPECT_TRUE(client.completion.wait_for(std::chrono::milliseconds(150)) == std::future_status::timeout);

    std::string error;
    if (copy) {
        auto intent = exe_copy::CreateNew(exe_copy::IntentPath(directory, request.job));
        REQUIRE_TRUE(intent && exe_copy::WriteRecord(intent.h, request));
        intent.reset();
        REQUIRE_TRUE(server.RequestClientExitForCopy(target.hostKey, target.ip, target.watchRoot, request, error));
    } else {
        // The Server transmits each job once. Test an authenticated request
        // without a published intent on the separate local-Exit fixture.
        REQUIRE_TRUE(server.RequestClientExitForCopy(target.hostKey, target.ip, target.watchRoot, request, error));
        REQUIRE_TRUE(WaitFor([&] { return ui.CountMatching("EXE_COPY Exit frame sent", "", "") > 0; }, 5000));
        EXPECT_TRUE(client.completion.wait_for(std::chrono::milliseconds(900)) == std::future_status::timeout);
        ExitRequest password;
        const DWORD length = GetEnvironmentVariableW(L"FILESYNC_TEST_EXIT_PASSWORD",
            password.password, _countof(password.password));
        REQUIRE_TRUE(length > 0 && length < _countof(password.password));
        const DWORD accepted = SendExit(GetCurrentProcessId(), {password.password, length});
        SecureZeroMemory(password.password, sizeof(password.password));
        std::printf("Correct password reply: %lu\n", accepted);
        EXPECT_EQ(accepted, DWORD(ERROR_SUCCESS));
        if (accepted != ERROR_SUCCESS) SetEvent(client.stop.h);
    }
    REQUIRE_TRUE(client.completion.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    EXPECT_EQ(client.completion.get(), DWORD(ERROR_SUCCESS));
    exe_copy::Record stopped;
    REQUIRE_TRUE(exe_copy::ReadRecord(guard.h, stopped));
    if (copy) EXPECT_TRUE(exe_copy::MatchingStop(stopped, request));
    else EXPECT_TRUE(stopped.kind == exe_copy::Kind::CleanStopped);
    EXPECT_TRUE(fs::exists(state / L"wal"));
    std::ifstream log(state / L"logs" / L"client_conn.log", std::ios::binary);
    const std::string contents(std::istreambuf_iterator<char>(log), {});
    EXPECT_TRUE(contents.find("WAL_STOP") != std::string::npos);
    EXPECT_TRUE(contents.find("healthy=yes") != std::string::npos);
    EXPECT_TRUE(contents.find(copy ? "Server copy EXE (Windows Service)" :
        "authorized Exit (Windows Service)") != std::string::npos);
    guard.reset();
    server.Stop();
}

struct ManagedFixture {
    explicit ManagedFixture(std::vector<SourceConfig> configs)
        : stop(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
          completion(std::async(std::launch::async, [this, configs = std::move(configs)]() mutable {
              ServiceContext service;
              service.stop = stop.h;
              return RunManaged(service, std::move(configs));
          })) {}
    ~ManagedFixture() { SetEvent(stop.h); }
    exe_copy::Handle stop;
    std::future<DWORD> completion;
};

TEST(shared_service_stops_selected_and_resumes_only_enabled_sources) {
    wchar_t temp[MAX_PATH]{};
    REQUIRE_TRUE(GetTempPathW(MAX_PATH, temp) > 0);
    const auto folder = fs::path(temp) / (L"multi_" + std::to_wstring(GetCurrentProcessId()));
    REQUIRE_TRUE(fs::create_directories(folder / L"dst"));

    ExitRequest password;
    const DWORD passwordLength = GetEnvironmentVariableW(L"FILESYNC_TEST_EXIT_PASSWORD",
        password.password, _countof(password.password));
    REQUIRE_TRUE(passwordLength > 0 && passwordLength < std::size(password.password));
    const std::wstring_view authorized(password.password, passwordLength);
    const DWORD pid = GetCurrentProcessId();

    RecordingUi ui;
    ServerEngine::Config settings;
    settings.port = FreeLoopbackPort();
    REQUIRE_TRUE(settings.port != 0);
    settings.token = "multi-source-test";
    settings.serverRootUtf16 = (folder / L"dst").wstring();
    settings.extFilterSpec = "txt";
    settings.sched.mode = SchedMode::Window;
    settings.sched.windowStartMin = settings.sched.windowEndMin = 0;
    ServerEngine server(settings, &ui);
    REQUIRE_TRUE(server.Start());

    std::vector<SourceConfig> configs;
    for (const auto id : {L"a", L"b"}) {
        const auto root = folder / id;
        REQUIRE_TRUE(fs::create_directories(root));
        SourceConfig config;
        config.id = id;
        config.config.watchRootUtf16 = root.wstring();
        config.config.logDirectory = (folder / (std::wstring(id) + L"-logs")).wstring();
        config.config.queueDirectory = (folder / (std::wstring(id) + L"-wal")).wstring();
        config.config.centralManaged = true;
        config.config.port = settings.port;
        config.config.serverIp = "127.0.0.1";
        config.config.token = settings.token;
        REQUIRE_TRUE(fs::create_directories(config.config.logDirectory));
        {
            std::ofstream output(root / L"test.txt", std::ios::binary);
            output << static_cast<char>(id[0]);
            REQUIRE_TRUE(output.good());
        }
        fs::last_write_time(root / L"test.txt", fs::file_time_type::clock::now() - std::chrono::seconds(15));
        configs.push_back(std::move(config));
    }

    std::vector<SourceStatus> rows;
    const auto state = [&](bool a, bool b) {
        rows.clear();
        return SendSourceCommand(pid, SourceCommand::List, {}, {}, &rows) == ERROR_SUCCESS &&
            rows.size() == 2 && rows[0].id == L"a" && rows[1].id == L"b" &&
            rows[0].enabled == a && rows[0].running == a && rows[0].error == ERROR_SUCCESS &&
            rows[1].enabled == b && rows[1].running == b && rows[1].error == ERROR_SUCCESS;
    };
    const auto stopAndVerify = [&](ManagedFixture& fixture) {
        REQUIRE_TRUE(SendSourceCommand(pid, SourceCommand::Exit, authorized, {}) == ERROR_SUCCESS);
        REQUIRE_TRUE(fixture.completion.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
        EXPECT_EQ(fixture.completion.get(), DWORD(ERROR_SUCCESS));
    };
    const auto markerA = folder / L"a-logs" / L"disabled";
    const auto markerB = folder / L"b-logs" / L"disabled";
    {
        ManagedFixture fixture(configs);
        REQUIRE_TRUE(WaitFor([&] { return state(true, true); }, 10000));
        REQUIRE_TRUE(WaitFor([&] {
            const auto sessions = server.ClientListDetails();
            return sessions.size() == 2 && std::all_of(sessions.begin(), sessions.end(), [](const auto& session) {
                return session.syncState == HostSyncState::Done;
            });
        }, 20000));
        EXPECT_EQ(SendSourceCommand(pid, SourceCommand::StopSelected, L"incorrect", {L"a"}),
            DWORD(ERROR_INVALID_PASSWORD));
        EXPECT_EQ(SendSourceCommand(pid, SourceCommand::StopSelected, authorized, {L"a", L"missing"}),
            DWORD(ERROR_NOT_FOUND));
        EXPECT_TRUE(state(true, true));
        EXPECT_FALSE(fs::exists(markerA));
        REQUIRE_TRUE(SendSourceCommand(pid, SourceCommand::StopSelected, authorized, {L"a"}) == ERROR_SUCCESS);
        REQUIRE_TRUE(WaitFor([&] { return state(false, true); }, 10000));
        EXPECT_TRUE(fs::exists(markerA));
        EXPECT_FALSE(fs::exists(markerB));
        REQUIRE_TRUE(WaitFor([&] { return server.ClientListDetails().size() == 1; }, 10000));
        EXPECT_EQ(server.ClientListDetails().front().watchRoot, WideToUtf8(configs[1].config.watchRootUtf16));
        stopAndVerify(fixture);
    }
    {
        ManagedFixture restarted(configs);
        REQUIRE_TRUE(WaitFor([&] { return state(false, true); }, 10000));
        REQUIRE_TRUE(SendSourceCommand(pid, SourceCommand::StartSelected, authorized, {L"a"}) == ERROR_SUCCESS);
        REQUIRE_TRUE(WaitFor([&] { return state(true, true); }, 10000));
        EXPECT_FALSE(fs::exists(markerA));
        stopAndVerify(restarted);
    }
    server.Stop();
}
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return 2;
    auto& tests = mt::Registry();
    const bool managedOnly = std::getenv("FILESYNC_TEST_MANAGED_ONLY") != nullptr;
    const bool runManaged = std::getenv("FILESYNC_TEST_COPY") == nullptr;
    tests.erase(std::remove_if(tests.begin(), tests.end(), [&](const auto& test) {
        if (std::strcmp(test.name, "shared_service_stops_selected_and_resumes_only_enabled_sources") == 0)
            return !runManaged;
        return managedOnly || (std::strcmp(test.name, "service_validates_stop_and_flushes_wal") != 0 &&
            std::strcmp(test.name, "controller_allows_running_guard_and_detects_exclusive_copy") != 0);
    }), tests.end());
    const int result = mt::RunAll();
    WSACleanup();
    return result;
}
