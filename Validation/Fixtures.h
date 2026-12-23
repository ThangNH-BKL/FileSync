#include "framework.h"
#include "ServerEngine.h"
#include "ClientEngine.h"
#include "Callbacks.h"
#include "ServerDataLayout.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace fsyn;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
constexpr size_t FileCount = 600;
constexpr size_t FileSize = 16 * 1024;
constexpr size_t ChangedCount = 30;

void Require(bool condition, const char* error) {
    if (!condition) throw std::runtime_error(error);
}

class BenchUi final : public IUiCallbacks {
public:
    std::string Summary() {
        std::lock_guard<std::mutex> guard(mutex_);
        return summary_;
    }
    void OnLog(LogLevel, const std::string& line) override {
        if (line.find("PERF_COMPARE mode=") == std::string::npos) return;
        std::lock_guard<std::mutex> guard(mutex_);
        summary_ = line;
    }
    void OnConnState(ConnStateUi) override {}
private:
    std::mutex mutex_;
    std::string summary_;
};

uint16_t FreePort() {
    const SOCKET socketHandle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    Require(socketHandle != INVALID_SOCKET, "socket");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int length = sizeof(address);
    const bool bound = bind(socketHandle, reinterpret_cast<const sockaddr*>(&address), length) == 0;
    const bool named = bound && getsockname(socketHandle, reinterpret_cast<sockaddr*>(&address), &length) == 0;
    closesocket(socketHandle);
    Require(named, "ephemeral port");
    return ntohs(address.sin_port);
}

void Write(const fs::path& path, const std::string& value) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(value.data(), static_cast<std::streamsize>(value.size()));
    out.close();
    Require(out.good(), "fixture write");
}

void Verify(const fs::path& path, const std::string& value) {
    std::ifstream input(path, std::ios::binary);
    Require(bool(input), "destination missing");
    const std::string read((std::istreambuf_iterator<char>(input)), {});
    Require(read == value, "destination content mismatch");
}

