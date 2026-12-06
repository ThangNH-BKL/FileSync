#include "../../Common/ExeCopyPolicy.h"

#include <cstdlib>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace copy_policy = fsyn::exe_copy;

namespace {
size_t checks = 0;

void Check(bool condition, const char* message) {
    ++checks;
    if (!condition) throw std::runtime_error(message);
}

copy_policy::Record Record(copy_policy::Kind kind) {
    copy_policy::Record result{};
    result.kind = kind;
    for (size_t i = 0; i < result.root.size(); ++i)
        result.root[i] = static_cast<uint8_t>(i + 1);
    for (size_t i = 0; i < result.boot.size(); ++i)
        result.boot[i] = static_cast<uint8_t>(i + 65);
    if (kind == copy_policy::Kind::Request || kind == copy_policy::Kind::Stopped)
        for (size_t i = 0; i < result.job.size(); ++i)
            result.job[i] = static_cast<uint8_t>(i + 129);
    return result;
}

void DecodeFails(const copy_policy::Wire& wire) {
    auto output = Record(copy_policy::Kind::CleanStopped);
    output.root[0] = 211;
    const auto before = output;
    Check(!copy_policy::Decode(wire, output), "invalid fixed wire accepted");
    Check(copy_policy::SameRecord(output, before), "failed fixed Decode changed output");
    Check(!copy_policy::Decode(wire.data(), wire.size(), output), "invalid pointer wire accepted");
    Check(copy_policy::SameRecord(output, before), "failed pointer Decode changed output");
}

void WireCases() {
    using namespace copy_policy;
    const Kind kinds[] = {Kind::Running, Kind::CleanStopped, Kind::Request, Kind::Stopped};
    for (const auto kind : kinds) {
        const auto record = Record(kind);
        Check(ValidRecord(record), "valid record rejected");
        const auto wire = Encode(record);
        Check(wire.size() == 80, "wire size changed");
        Check(wire[8] == static_cast<uint8_t>(kind), "kind wire offset changed");
        for (size_t i = 9; i != 16; ++i) Check(wire[i] == 0, "reserved output is nonzero");
        Check(std::equal(record.root.begin(), record.root.end(), wire.begin() + 16), "root offset changed");
        Check(std::equal(record.boot.begin(), record.boot.end(), wire.begin() + 48), "boot offset changed");
        Check(std::equal(record.job.begin(), record.job.end(), wire.begin() + 64), "job offset changed");
        copy_policy::Record decoded{};
        Check(Decode(wire, decoded) && SameRecord(decoded, record), "record roundtrip failed");
        Check(Decode(wire.data(), wire.size(), decoded) && SameRecord(decoded, record), "pointer roundtrip failed");
        Check(Encode(decoded) == wire, "roundtrip changed bytes");
        for (size_t index = 9; index != 16; ++index) {
            for (unsigned value = 1; value != 256; ++value) {
                auto bad = wire;
                bad[index] = static_cast<uint8_t>(value);
                DecodeFails(bad);
            }
        }
        for (size_t index = 0; index != 8; ++index) {
            for (unsigned value = 0; value != 256; ++value) {
                if (wire[index] == value) continue;
                auto bad = wire;
                bad[index] = static_cast<uint8_t>(value);
                DecodeFails(bad);
            }
        }
        auto bad = record;
        bad.root.fill(0);
        Check(!ValidRecord(bad), "zero root accepted");
        DecodeFails(Encode(bad));
        bad = record;
        bad.boot.fill(0);
        Check(!ValidRecord(bad), "zero boot accepted");
        DecodeFails(Encode(bad));
        bad = record;
        if (kind == Kind::Running || kind == Kind::CleanStopped) bad.job[0] = 1;
        else bad.job.fill(0);
        Check(!ValidRecord(bad), "wrong job presence accepted");
        DecodeFails(Encode(bad));
    }
    const auto wire = Encode(Record(Kind::Request));
    for (unsigned value = 0; value != 256; ++value) {
        if (value >= 1 && value <= 4) continue;
        auto bad = wire;
        bad[8] = static_cast<uint8_t>(value);
        DecodeFails(bad);
    }
    // Nonzero identifiers have no special first-byte requirement.
    for (size_t rootByte = 0; rootByte != Digest{}.size(); ++rootByte) {
        for (size_t bootByte = 0; bootByte != Id{}.size(); ++bootByte) {
            auto sparse = Record(Kind::Request);
            sparse.root.fill(0); sparse.root[rootByte] = 1;
            sparse.boot.fill(0); sparse.boot[bootByte] = 128;
            sparse.job.fill(0); sparse.job[bootByte] = 255;
            copy_policy::Record output{};
            Check(Decode(Encode(sparse), output) && SameRecord(sparse, output), "sparse identifiers rejected");
        }
    }
}

void SizedDecodeCases() {
    using namespace copy_policy;
    const auto wire = Encode(Record(Kind::Request));
    const auto initial = Record(Kind::Running);
    auto output = initial;
    for (size_t size = 0; size != wire.size(); ++size) {
        Check(!Decode(wire.data(), size, output), "truncated wire accepted");
        Check(SameRecord(output, initial), "truncated Decode changed output");
    }
    const std::vector<uint8_t> shortWire(wire.begin(), wire.begin() + 13);
    Check(!Decode(shortWire.data(), shortWire.size(), output), "short physical buffer accepted");
    Check(SameRecord(output, initial), "short physical buffer Decode changed output");
    for (size_t size = wire.size() + 1; size != 257; ++size) {
        Check(!Decode(wire.data(), size, output), "oversized wire accepted");
        Check(SameRecord(output, initial), "oversized Decode changed output");
    }
    Check(!Decode(wire.data(), std::numeric_limits<size_t>::max(), output), "SIZE_MAX payload accepted");
    Check(SameRecord(output, initial), "SIZE_MAX Decode changed output");
    const size_t nullSizes[] = {0, 1, 79, 80, 81, std::numeric_limits<size_t>::max()};
    for (const auto size : nullSizes) {
        Check(!Decode(nullptr, size, output), "null wire accepted");
        Check(SameRecord(output, initial), "null Decode changed output");
    }
    Check(Decode(wire.data(), wire.size(), output), "full transport wire rejected");
    Check(SameRecord(output, Record(Kind::Request)), "full transport Decode differed");
}

void CorrelationCases() {
    using namespace copy_policy;
    const auto running = Record(Kind::Running);
    const auto request = Record(Kind::Request);
    const auto stopped = Record(Kind::Stopped);
    const Kind kinds[] = {Kind::Running, Kind::CleanStopped, Kind::Request, Kind::Stopped};
    for (const auto leftKind : kinds) {
        for (const auto rightKind : kinds) {
            const auto left = Record(leftKind), right = Record(rightKind);
            Check(SameInstance(left, right), "instance comparison incorrectly includes kind/job");
            Check(AcceptRequest(left, right) == (leftKind == Kind::Request && rightKind == Kind::Running), "wrong request state accepted");
            Check(MatchingStop(left, right) == (leftKind == Kind::Stopped && rightKind == Kind::Request), "wrong stop state accepted");
        }
        const auto record = Record(leftKind);
        Check(IsStoppedRecord(record) == (leftKind == Kind::CleanStopped || leftKind == Kind::Stopped), "stopped classification wrong");
    }
    for (size_t index = 0; index != Digest{}.size(); ++index) {
        auto otherRequest = request, otherStop = stopped;
        otherRequest.root[index] ^= 0xff;
        otherStop.root[index] ^= 0xff;
        Check(!AcceptRequest(otherRequest, running), "wrong root request accepted");
        Check(!MatchingStop(otherStop, request), "wrong root stop accepted");
        Check(!SameInstance(otherStop, request), "wrong root classified same instance");
    }
    for (size_t index = 0; index != Id{}.size(); ++index) {
        auto otherRequest = request, otherStop = stopped;
        otherRequest.boot[index] ^= 0xff;
        otherStop.boot[index] ^= 0xff;
        Check(!AcceptRequest(otherRequest, running), "wrong boot request accepted");
        Check(!MatchingStop(otherStop, request), "wrong boot stop accepted");
        otherStop = stopped;
        otherStop.job[index] ^= 0xff;
        Check(!MatchingStop(otherStop, request), "wrong job stop accepted");
        Check(!SameRecord(otherStop, stopped), "wrong job classified same record");
    }
    auto invalid = request;
    invalid.root.fill(0);
    Check(!AcceptRequest(invalid, running), "invalid request accepted");
    Check(!MatchingStop(stopped, invalid), "invalid request matched stop");
    invalid = stopped;
    invalid.job.fill(0);
    Check(!MatchingStop(invalid, request), "invalid stop accepted");
    Check(!IsStoppedRecord(invalid), "invalid stop classified stopped");
}

void ReplacementCases() {
    using namespace copy_policy;
    const auto request = Record(Kind::Request), stopped = Record(Kind::Stopped);
    const auto clean = Record(Kind::CleanStopped), running = Record(Kind::Running);
    const uint64_t ages[] = {0, 1, 4999, 5000, 5001, std::numeric_limits<uint64_t>::max()};
    for (unsigned flags = 0; flags != 8; ++flags) {
        const bool exclusive = (flags & 1) != 0, oldUnchanged = (flags & 2) != 0, staged = (flags & 4) != 0;
        for (const auto age : ages) {
            const bool allowed = flags == 7 && age >= MinStoppedDelayMs;
            Check(CanReplace(stopped, request, exclusive, oldUnchanged, staged, age) == allowed, "request replacement gate wrong");
            Check(CanReplace(clean, clean, exclusive, oldUnchanged, staged, age) == allowed, "clean-stopped replacement gate wrong");
            Check(CanReplace(stopped, stopped, exclusive, oldUnchanged, staged, age) == allowed, "already-stopped replacement gate wrong");
            Check(!CanReplace(running, request, exclusive, oldUnchanged, staged, age), "running process allowed replacement");
            Check(!CanReplace(clean, request, exclusive, oldUnchanged, staged, age), "unrelated clean stop allowed replacement");
            Check(!CanReplace(stopped, running, exclusive, oldUnchanged, staged, age), "running expectation allowed replacement");
        }
    }
    auto changed = stopped;
    changed.root[0] ^= 0xff;
    Check(!CanReplace(changed, request, true, true, true, 5000), "wrong root allowed replacement");
    changed = stopped; changed.boot[0] ^= 0xff;
    Check(!CanReplace(changed, request, true, true, true, 5000), "new boot allowed replacement");
    changed = stopped; changed.job[0] ^= 0xff;
    Check(!CanReplace(changed, request, true, true, true, 5000), "wrong job allowed replacement");
    Check(!CanReplace(changed, stopped, true, true, true, 5000), "changed stopped state allowed replacement");
    // No restart is needed between two later copies of the same stopped process.
    for (unsigned copy = 0; copy != 3; ++copy) {
        Check(CanReplace(stopped, stopped, true, true, true, 5000), "repeat copy of stopped instance blocked");
        Check(CanReplace(clean, clean, true, true, true, 5000), "repeat copy of local clean exit blocked");
    }
}

void LifetimeCases() {
    using namespace copy_policy;
    const uint64_t starts[] = {0, 1, 1234567, std::numeric_limits<uint64_t>::max() - RequestLifetimeMs - 1};
    for (const auto start : starts) {
        Check(LocalRequestFresh(start, start), "fresh request rejected");
        Check(LocalRequestFresh(start, start + RequestLifetimeMs - 1), "request before deadline rejected");
        Check(LocalRequestFresh(start, start + RequestLifetimeMs), "exact deadline rejected");
        Check(!LocalRequestFresh(start, start + RequestLifetimeMs + 1), "expired request accepted");
        if (start) Check(!LocalRequestFresh(start, start - 1), "clock rollback accepted");
    }
    const auto max = std::numeric_limits<uint64_t>::max();
    Check(LocalRequestFresh(max, max), "max tick equality rejected");
    Check(!LocalRequestFresh(max, 0), "tick wrap accepted");
    Check(!LocalRequestFresh(0, max), "huge elapsed time accepted");
    Check(!LocalRequestFresh(30001, 30000), "unsigned subtraction rollback accepted");
}

void PathCases() {
    using namespace copy_policy;
    Check(UncRoot("192.168.1.10", L"D:\\Project\\Client") == L"\\\\192.168.1.10\\D\\Project\\Client", "ordinary D share mapping wrong");
    Check(UncRoot("192.168.1.10", L"d:/Project/Client///") == L"\\\\192.168.1.10\\D\\Project\\Client", "forward slash normalization wrong");
    Check(UncRoot("192.168.1.10", L"D:\\Project").find(L"D$") == std::wstring::npos, "administrative share chosen");
    Check(NormalizeRoot(L"D:/Folder With Spaces/Client/") == L"D:\\Folder With Spaces\\Client", "spaces in directory rejected");
    Check(UncRoot("10.0.0.7", L"D:\\Ngu\u1ED3n\\M\u00E1y kh\u00E1ch") == L"\\\\10.0.0.7\\D\\Ngu\u1ED3n\\M\u00E1y kh\u00E1ch", "Unicode path changed");
    const auto a = UncRoot("10.0.0.7", L"D:\\Project\\A");
    const auto b = UncRoot("10.0.0.7", L"D:\\Project\\B");
    const auto c = UncRoot("10.0.0.8", L"D:\\Project\\A");
    Check(!a.empty() && !b.empty() && a != b, "multiple roots on one host collapsed");
    Check(!c.empty() && a != c, "different hosts collapsed");
    const std::vector<std::wstring> rejected = {
        L"", L"D:", L"D:\\", L"D:/", L"D:relative", L"1:\\Folder", L"\\\\host\\D\\Folder",
        L"\\\\?\\D:\\Folder", L"\\\\.\\D:\\Folder", L"D:\\..\\Folder", L"D:\\.\\Folder",
        L"D:\\Folder\\..\\Client", L"D:/Folder/../Client", L"D:\\Folder\\.\\Client",
        L"D:\\Folder:stream", L"D:\\Folder\\FileClient.exe:evil", L"D:\\Folder\\\\Child",
        L"D:\\ Folder", L"D:\\Folder ", L"D:\\Folder.\\Child", L"D:\\Folder.",
        L"D:\\Folder\\ Child", L"D:\\Folder\\Child ", L"D:\\bad?name", L"D:\\bad*name",
        L"D:\\bad\"name", L"D:\\bad<name", L"D:\\bad>name", L"D:\\bad|name",
        std::wstring(L"D:\\Folder") + wchar_t(0) + L"Child", L"D:\\bad\nname"
    };
    for (const auto& root : rejected) {
        Check(NormalizeRoot(root).empty(), "unsafe local path accepted");
        Check(UncRoot("10.0.0.7", root).empty(), "unsafe path mapped to UNC");
    }
    const std::vector<std::string> badHosts = {
        "", "PC-NAME", "10.0.0", "10.0.0.7.", ".10.0.0.7", "10..0.7", "10.0.0.256",
        "-1.0.0.7", "10.0.0.7:445", "10.0.0.7/path", "10.0.0.7\\evil", "10.0.0.7 ",
        " 10.0.0.7", "10.0.0.7.8", "::1", std::string("10.0.0.7\0evil", 13)
    };
    for (const auto& host : badHosts) Check(UncRoot(host, L"D:\\Project").empty(), "invalid peer address accepted");
    const std::wstring longest = L"D:\\" + std::wstring(29997, L'a');
    Check(SafeRoot(longest), "documented root length boundary rejected");
    Check(!SafeRoot(longest + L'a'), "oversized root accepted");
    Check(!SafeRoot(L"D:\\Folder\\"), "raw trailing slash accepted without normalization");
}

void Run(const char* name, void (*test)()) {
    const auto before = checks;
    test();
    std::cout << "PASS " << name << " (" << checks - before << " checks)\n";
}
} // namespace

int main() {
    try {
        Run("wire kinds, offsets, roundtrip, reserved bytes, magic, identifiers", WireCases);
        Run("actual sized Decode: null, truncated, oversized, output unchanged", SizedDecodeCases);
        Run("root, boot, job and legal-state correlation", CorrelationCases);
        Run("replacement gates, five-second boundary, repeated stopped copies", ReplacementCases);
        Run("local monotonic request lifetime, deadline, rollback and wrap", LifetimeCases);
        Run("ordinary UNC shares, Unicode, separate roots and rejected paths", PathCases);
        std::cout << "PASS all " << checks << " production-policy checks\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "FAIL after " << checks << " checks: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
