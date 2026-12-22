// Standalone Windows test. Link with Common.lib. Uses only its own fixtures.
#include "../Common/framework.h"
#include "../Common/SourceBatchVerification.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace fsyn;
using namespace fsyn::fast_unchanged;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
static void Check(bool value, const char* why) {
    if (!value) throw std::runtime_error(why);
}

int main() {
    try {
        const auto base = fs::current_path()/("source-batch-" + std::to_string(GetCurrentProcessId()) +
            "-" + std::to_string(GetTickCount64()));
        Check(fs::create_directory(base), "fixture folder");
        const auto root = base.wstring();
        const auto old = fs::file_time_type::clock::now() - std::chrono::minutes(5);
        auto write = [&](const fs::path& path, const std::string& content) {
            std::ofstream output(path, std::ios::binary | std::ios::trunc);
            output.write(content.data(), content.size());
            output.close();
            Check(output.good(), "write");
            fs::last_write_time(path, old);
        };
        std::vector<TreeEntry> entries;
        std::vector<HashResult> expected;
        for (size_t i=0; i<kMaxFiles; ++i) {
            const auto name = std::to_string(i) + ".txt";
            const auto file = base/name;
            const auto bytes = i ? std::to_string(i) + std::string(i * 19, char(32 + i%80)) : std::string();
            write(file, bytes);
            ReadLease lease;
            Check(lease.Open(file.wstring(), true), "open");
            entries.push_back({name, lease.Size(), lease.MtimeNs(), lease.Identity()});
            HashResult result;
            result.available = Sha256::HashBuffer(bytes.data(), bytes.size(), result.sha.data());
            Check(result.available, "digest");
            expected.push_back(result);
        }
        std::atomic<bool> stopped{false}, disconnected{false};
        const auto read = [&](unsigned readers, bool expired=false) {
            auto deadline = Clock::now() + std::chrono::seconds(expired ? -1 : 5);
            return SourceBatch(root, entries, stopped, disconnected, deadline).Run(readers);
        };
        for (const auto readers : {1u, 2u, 3u}) {
            const auto start = Clock::now();
            const auto out = read(readers);
            Check(out.size()==expected.size(), "count");
            for (size_t i=0; i<out.size(); ++i)
                Check(SameDigest(out[i], expected[i]), "missing or reordered hash");
            std::cout << "PASS " << readers << " reader(s), 500 hashes, elapsed_ms="
                << std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start).count() << "\n";
        }
        const auto unavailable = [](const auto& results) {
            for (const auto& result : results) Check(!result.available, "false positive");
        };
        stopped = true; unavailable(read(3));
        stopped = false; disconnected = true; unavailable(read(3));
        disconnected = false; unavailable(read(3, true));
        std::thread cancel([&] { Sleep(5); stopped = true; });
        const auto interrupted = read(3);
        cancel.join();
        for (size_t i=0; i<interrupted.size(); ++i)
            Check(!interrupted[i].available || SameDigest(interrupted[i],expected[i]), "partial result");
        stopped = false;
        std::atomic<int> failures{0};
        std::vector<std::thread> workers;
        for (unsigned j=0; j<4; ++j) workers.emplace_back([&] {
            auto out = read(3);
            for (size_t i=0; i<out.size(); ++i)
                if (!SameDigest(out[i], expected[i])) ++failures;
        });
        for (auto& worker : workers) worker.join();
        Check(failures==0, "parallel clients");

        SourceProbe probe;
        probe.Read(root, entries[1], stopped, Clock::now()+std::chrono::seconds(5));
        Check(probe.Confirm(entries[1]), "first pass");
        const auto changed = base/entries[1].relPath;
        // Restore the mtime and length. The earlier proof must be invalidated.
        Sleep(40);
        write(changed, std::string(entries[1].size,'x'));
        Check(!probe.Confirm(entries[1]), "changed during batch");
        const auto changedResult = read(3);
        Check(changedResult[1].available && !SameDigest(changedResult[1],expected[1]),"same mtime edit");
        SourceProbe oldIdentity;
        oldIdentity.Read(root, entries[2], stopped, Clock::now()+std::chrono::seconds(5));
        const auto replaced = base/entries[2].relPath;
        const auto moved = base/"previous.txt";
        fs::rename(replaced, moved);
        Check(!oldIdentity.Confirm(entries[2]), "missing path");
        write(replaced, std::string(entries[2].size,'y'));
        Check(!oldIdentity.Confirm(entries[2]), "replaced path");
        ++entries[3].size;
        ++entries[4].mtimeNs;
        entries[5].mtimeNs = safe_defer::SystemNowNs();
        const auto locked = base/entries[6].relPath;
        HANDLE exclusive = CreateFileW(locked.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                       FILE_ATTRIBUTE_NORMAL, nullptr);
        Check(exclusive!=INVALID_HANDLE_VALUE, "lock");
        const auto partial = read(3);
        CloseHandle(exclusive);
        for (size_t i=2; i<=6; ++i) Check(!partial[i].available, "must fall back");
        for (size_t i=7; i<entries.size(); ++i)
            Check(SameDigest(partial[i], expected[i]), "unrelated file affected");

        for (auto& entry : entries) fs::remove(base/entry.relPath);
        fs::remove(moved);
        fs::remove(base);
        std::cout << "PASS cancellation, deadline, concurrency, same-time edit, replacement, lock and fallback\n";
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << "\n";
        return 1;
    }
}
