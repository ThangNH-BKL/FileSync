// Runs two real worker processes against one loopback Server. SCM is not used.
#include "../FileClient/ClientService.cpp"
#include "../Tests/test_loopback.cpp"

namespace {
using namespace fsyn::client_service;

int Worker(const std::wstring& root, const std::wstring& id, uint16_t port) {
    const auto state = fs::path(root) / id;
    fs::create_directories(state / L"logs");
    fs::create_directories(state / L"src");
    SourceConfig source;
    source.id = id;
    source.config.watchRootUtf16 = (state / L"src").wstring();
    source.config.queueDirectory = (state / L"wal").wstring();
    source.config.logDirectory = (state / L"logs").wstring();
    source.config.serverIp = "127.0.0.1";
    source.config.port = port;
    source.config.token = "independent-worker-check";
    source.config.centralManaged = true;
    exe_copy::Handle stop(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!stop) return 2;
    ServiceContext service;
    service.stop = stop.h;
    return RunManaged(service, {std::move(source)}, true) == ERROR_SUCCESS ? 0 : 3;
}

struct Process {
    PROCESS_INFORMATION state{};
    ~Process() {
        if (!state.hProcess) return;
        if (WaitForSingleObject(state.hProcess, 0) == WAIT_TIMEOUT) {
            TerminateProcess(state.hProcess, 200);
            WaitForSingleObject(state.hProcess, 5000);
        }
        CloseHandle(state.hThread);
        CloseHandle(state.hProcess);
    }
    bool Start(const std::wstring& root, const wchar_t* id, uint16_t port) {
        wchar_t image[MAX_PATH]{};
        if (!GetModuleFileNameW(nullptr, image, MAX_PATH)) return false;
        auto command = L"\"" + std::wstring(image) + L"\" --worker \"" + root + L"\" " + id + L" " +
            std::to_wstring(port);
        STARTUPINFOW startup{sizeof(startup)};
        return CreateProcessW(image, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
            nullptr, nullptr, &startup, &state) != FALSE;
    }
};

TEST(independent_workers_stop_and_fail_in_isolation) {
    wchar_t temp[MAX_PATH]{}, password[129]{};
    REQUIRE_TRUE(GetTempPathW(MAX_PATH, temp) > 0);
    const DWORD length = GetEnvironmentVariableW(L"FILESYNC_TEST_EXIT_PASSWORD", password, _countof(password));
    REQUIRE_TRUE(length > 0 && length < _countof(password));
    const std::wstring_view secret(password, length);
    const auto base = fs::path(temp) / (L"iw_" + std::to_wstring(GetCurrentProcessId()));
    const auto serverRoot = base / L"dst";
    REQUIRE_TRUE(fs::create_directories(serverRoot));
    RecordingUi ui;
    ServerEngine::Config config;
    config.port = FreeLoopbackPort();
    REQUIRE_TRUE(config.port != 0);
    config.serverRootUtf16 = serverRoot.wstring();
    config.token = "independent-worker-check";
    config.extFilterSpec = "*";
    config.sched.mode = SchedMode::Window;
    config.sched.windowStartMin = config.sched.windowEndMin = 0;
    ServerEngine server(config, &ui);
    REQUIRE_TRUE(server.Start());
    Process first, second;
    REQUIRE_TRUE(first.Start(base.wstring(), L"a", config.port));
    REQUIRE_TRUE(second.Start(base.wstring(), L"b", config.port));
    REQUIRE_TRUE(WaitFor([&] { return server.ClientListDetails().size() == 2; }, 10000));
    EXPECT_EQ(SendSourceCommand(first.state.dwProcessId, SourceCommand::StopSelected, L"wrong",
        {L"a"}, nullptr), DWORD(ERROR_INVALID_PASSWORD));
    EXPECT_EQ(SendSourceCommand(first.state.dwProcessId, SourceCommand::StopSelected, secret,
        {L"b"}, nullptr), DWORD(ERROR_NOT_FOUND));
    REQUIRE_EQ(SendSourceCommand(first.state.dwProcessId, SourceCommand::StopSelected, secret,
        {L"a"}, nullptr), DWORD(ERROR_SUCCESS));
    REQUIRE_EQ(WaitForSingleObject(first.state.hProcess, 10000), DWORD(WAIT_OBJECT_0));
    DWORD code = ERROR_GEN_FAILURE;
    REQUIRE_TRUE(GetExitCodeProcess(first.state.hProcess, &code));
    EXPECT_EQ(code, DWORD(0));
    EXPECT_TRUE(fs::is_regular_file(base / L"a" / L"logs" / L"disabled"));
    REQUIRE_TRUE(WaitFor([&] {
        const auto hosts = server.ClientListDetails();
        return hosts.size() == 1 && hosts.front().watchRoot.find("\\b\\src") != std::string::npos;
    }, 10000));
    Process restarted;
    REQUIRE_TRUE(restarted.Start(base.wstring(), L"a", config.port));
    REQUIRE_TRUE(WaitFor([&] {
        std::vector<SourceStatus> rows;
        return SendSourceCommand(restarted.state.dwProcessId, SourceCommand::List, {}, {}, &rows) == ERROR_SUCCESS &&
            rows.size() == 1 && !rows.front().enabled && !rows.front().running;
    }, 6000));
    REQUIRE_EQ(SendSourceCommand(restarted.state.dwProcessId, SourceCommand::StartSelected, secret,
        {L"a"}, nullptr), DWORD(ERROR_SUCCESS));
    REQUIRE_TRUE(WaitFor([&] { return server.ClientListDetails().size() == 2; }, 10000));
    REQUIRE_TRUE(TerminateProcess(restarted.state.hProcess, 201));
    REQUIRE_EQ(WaitForSingleObject(restarted.state.hProcess, 5000), DWORD(WAIT_OBJECT_0));
    EXPECT_EQ(WaitForSingleObject(second.state.hProcess, 0), DWORD(WAIT_TIMEOUT));
    const auto survivingFile = base / L"b" / L"src" / L"still-running.txt";
    std::ofstream(survivingFile, std::ios::binary) << "source B remains independent";
    REQUIRE_TRUE(WaitFor([&] {
        std::error_code error;
        for (const auto& entry : fs::recursive_directory_iterator(serverRoot, error)) {
            if (entry.path().filename() != survivingFile.filename()) continue;
            std::ifstream file(entry.path(), std::ios::binary);
            if (std::string(std::istreambuf_iterator<char>(file), {}) == "source B remains independent")
                return true;
        }
        return false;
    }, 30000));
    EXPECT_EQ(SendSourceCommand(second.state.dwProcessId, SourceCommand::Exit, secret, {}, nullptr),
        DWORD(ERROR_SUCCESS));
    EXPECT_EQ(WaitForSingleObject(second.state.hProcess, 10000), DWORD(WAIT_OBJECT_0));
    SecureZeroMemory(password, sizeof(password));
    server.Stop();
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc == 5 && wcscmp(argv[1], L"--worker") == 0)
        return Worker(argv[2], argv[3], static_cast<uint16_t>(wcstoul(argv[4], nullptr, 10)));
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return 2;
    auto& tests = mt::Registry();
    tests.erase(std::remove_if(tests.begin(), tests.end(), [](const auto& test) {
        return std::strcmp(test.name, "independent_workers_stop_and_fail_in_isolation") != 0;
    }), tests.end());
    const int result = mt::RunAll();
    WSACleanup();
    return result;
}
