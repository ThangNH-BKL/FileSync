#include "../../Common/AdaptiveVerification.h"
#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>

using Policy = fsyn::AdaptiveVerification;
using Drive = Policy::Drive;
constexpr Policy::Sample idle{.25, .1, .1, .0003};
static void Check(bool ok, int line) {
    if (!ok) { std::cerr << "FAILED line " << line << '\n'; std::abort(); }
}
#define CHECK_LIMIT(cond) Check((cond), __LINE__)

static void Step(Policy& p, const Policy::Sample& sample = idle) {
    p.Observe(20000, 1024 * 1024, 120);
    p.Tick(sample);
}

static void Limits(Drive drive, unsigned low, unsigned initial, unsigned high) {
    Policy p(drive);
    CHECK_LIMIT(p.Limit() == initial);
    for (int i = 0; i < 10; ++i) p.Tick(idle);
    CHECK_LIMIT(p.Limit() == initial); // no work never increases the limit
    for (int i = 0; i < 10; ++i) Step(p, {});
    CHECK_LIMIT(p.Limit() == initial); // no counters available
    Step(p);
    CHECK_LIMIT(p.Limit() == initial);
    Step(p);
    CHECK_LIMIT(p.Limit() == (std::min)(initial + 1, high));
    for (int i = 0; i < 40; ++i) Step(p);
    CHECK_LIMIT(p.Limit() == high);
    for (int i = 0; i < 5; ++i) Step(p, {.2});
    CHECK_LIMIT(p.Limit() == initial);
    for (int i = 0; i < 40; ++i) Step(p);
    for (int i = 0; i < 5; ++i) p.Tick(idle);
    CHECK_LIMIT(p.Limit() == initial);
    for (int i = 0; i < 40; ++i) Step(p);
    for (int i = 0; i < 10; ++i) Step(p, {.93, .1, 0, 0});
    CHECK_LIMIT(p.Limit() == low);
    for (int i = 0; i < 50; ++i) Step(p, {.15});
    CHECK_LIMIT(p.Limit() == initial); // no disk counters, conservative ceiling
    for (int i = 0; i < 40; ++i) Step(p);
    CHECK_LIMIT(p.Limit() == high);
    p.ObserveFlush(90000);
    Step(p);
    CHECK_LIMIT(p.Limit() == (std::max)(low, high / 2));
    p.Observe(5000000, 1024, 2);
    p.Tick(idle);
    CHECK_LIMIT(p.Limit() == (std::max)(low, high / 4));
}

int main() {
    Limits(Drive::HDD, 1, 2, 4);
    Limits(Drive::SSD, 2, 4, 8);
    Limits(Drive::NVMe, 2, 6, 16);
    Limits(Drive::Unknown, 1, 2, 2);
    const Policy::Sample high[] = {
        {.2, .95, 0, 0}, {.15, .2, 13, 0}, {.1, .2, .5, .04}
    };
    for (const auto& s : high) {
        Policy p(Drive::SSD);
        Step(p, s);
        CHECK_LIMIT(p.Limit() == 2);
        Step(p);
        Step(p, {.5, .75, 0, 0});
        Step(p);
        CHECK_LIMIT(p.Limit() == 2); // medium pressure breaks recovery
        Step(p);
        CHECK_LIMIT(p.Limit() == 3);
    }
    Policy p(Drive::NVMe);
    std::vector<std::thread> threads;
    for (unsigned n = 0; n < 8; ++n) threads.emplace_back([&p] {
        for (unsigned i = 0; i < 5000; ++i) {
            p.Observe(2000, 512, 5);
            p.ObserveFlush(100);
            CHECK_LIMIT(p.Limit() >= 2 && p.Limit() <= 16);
        }
    });
    for (int i = 0; i < 400; ++i) p.Tick(i % 3 ? idle : high[1]);
    for (auto& t : threads) t.join();
    CHECK_LIMIT(Policy::DetectDrive({}) == Drive::Unknown);
    CHECK_LIMIT(Policy::DetectDrive(L"relative") == Drive::Unknown);
    CHECK_LIMIT(Policy::DetectDrive(L"\\\\remote\\share") == Drive::Unknown);
#ifdef _WIN32
    wchar_t path[MAX_PATH]{};
    const auto n = GetCurrentDirectoryW(MAX_PATH, path);
    if (n && n < MAX_PATH) {
        auto drive = Policy::DetectDrive(path);
        Policy probe(drive, path);
        probe.Tick();
        probe.Observe(1000, 32, 4);
        probe.Tick();
        std::cout << "Windows telemetry smoke, drive=" << static_cast<int>(drive)
                  << " limit=" << probe.Limit() << std::endl;
        CHECK_LIMIT(probe.Limit() >= 1 && probe.Limit() <= 16);
    }
#endif
    std::cout << "PASS adaptive verification limits, pressure, hysteresis, fallback and concurrent feedback" << std::endl;
    return 0;
}
