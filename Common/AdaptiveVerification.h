#pragma once
// Limits new destination verification work only. No file can become unchanged
// as a consequence of a drive type, performance counter or latency estimate.
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstddef>
#include <mutex>
#include <string>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#include <pdh.h>
#include <pdhmsg.h>
#ifdef _MSC_VER
#pragma comment(lib, "pdh.lib")
#endif
#endif

namespace fsyn {
class AdaptiveVerification {
public:
    enum class Drive { Unknown, HDD, SSD, NVMe };
    struct Sample {
        // Fractions in [0,1], queue in requests, transfer latency in seconds.
        // A negative value means the counter is unavailable.
        double cpu = -1, busy = -1, queue = -1, latency = -1;
    };

    static Drive DetectDrive(const std::wstring& root) {
#ifdef _WIN32
        const auto letter = LocalDriveLetter(root);
        if (!letter) return Drive::Unknown;
        wchar_t device[] = L"\\\\.\\X:";
        device[4] = letter;
        HANDLE h = CreateFileW(device, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return Drive::Unknown;
        STORAGE_PROPERTY_QUERY request{};
        request.QueryType = PropertyStandardQuery;
        request.PropertyId = StorageDeviceSeekPenaltyProperty;
        DEVICE_SEEK_PENALTY_DESCRIPTOR seek{};
        DWORD got = 0;
        const bool hasSeek = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY,
            &request, sizeof(request), &seek, sizeof(seek), &got, nullptr) &&
            got >= sizeof(seek) && seek.Size >= sizeof(seek);
        request.PropertyId = StorageDeviceProperty;
        STORAGE_DEVICE_DESCRIPTOR disk{};
        const bool nvme = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY,
            &request, sizeof(request), &disk, sizeof(disk), &got, nullptr) &&
            got >= offsetof(STORAGE_DEVICE_DESCRIPTOR, BusType) + sizeof(disk.BusType) &&
            disk.BusType == BusTypeNvme;
        CloseHandle(h);
        if (hasSeek && seek.IncursSeekPenalty) return Drive::HDD;
        if (nvme) return Drive::NVMe;
        if (hasSeek) return Drive::SSD;
#else
        (void)root;
#endif
        return Drive::Unknown;
    }

    explicit AdaptiveVerification(Drive drive = Drive::Unknown, const std::wstring& root = {})
        : limits_(ForDrive(drive)), limit_(limits_.initial) {
#ifdef _WIN32
        letter_ = LocalDriveLetter(root);
#else
        (void)root;
#endif
    }
    ~AdaptiveVerification() {
#ifdef _WIN32
        if (query_) PdhCloseQuery(query_);
#endif
    }
    unsigned Limit() const { return limit_.load(std::memory_order_relaxed); }

    // Workers never wait on Windows performance counter collection.
    void Observe(uint64_t elapsedUs, uint64_t bytes, size_t files) {
        if (!files || !elapsedUs) return;
        std::lock_guard<std::mutex> g(workMu_);
        work_.elapsed += static_cast<double>(elapsedUs);
        work_.files += static_cast<double>(files);
        work_.mib += static_cast<double>(bytes) / 1048576.0;
        ++work_.batches;
    }
    void ObserveFlush(uint64_t us) {
        std::lock_guard<std::mutex> g(workMu_);
        work_.flush += static_cast<double>(us);
        ++work_.flushCount;
    }
    // Tick at one-second intervals from the flow monitor, outside admission locks.
    void Tick() {
        std::lock_guard<std::mutex> g(monitorMu_);
        Sample s;
#ifdef _WIN32
        SampleSystem(s);
#endif
        Adjust(s);
    }
    void Tick(const Sample& s) {
        std::lock_guard<std::mutex> g(monitorMu_);
        Adjust(s);
    }

private:
    struct Limits {
        unsigned floor, initial, ceiling;
        double queue, latency, usPerFile, usPerMiB;
    };
    static Limits ForDrive(Drive d) {
        switch (d) {
        case Drive::HDD:  return {1, 2, 4, 2, .025, 4000, 30000};
        case Drive::SSD:  return {2, 4, 8, 6, .012, 2000, 15000};
        case Drive::NVMe: return {2, 6, 16, 12, .008, 2000, 10000};
        default:          return {1, 2, 2, 2, .025, 4000, 30000};
        }
    }
    struct Work {
        double files = 0, elapsed = 0, mib = 0, flush = 0;
        uint64_t batches = 0, flushCount = 0;
    };
    void Adjust(const Sample& s) {
        Work w;
        {
            std::lock_guard<std::mutex> g(workMu_);
            w = work_;
            work_ = {};
        }
        // Include file-open/metadata cost for tiny files, and actual data cost
        // for large ones. These thresholds only gate future concurrency.
        const double budget = w.files * limits_.usPerFile + w.mib * limits_.usPerMiB;
        const double flush = w.flushCount ? w.flush / static_cast<double>(w.flushCount) : 0;
        const unsigned current = Limit();
        const bool noDiskSample = s.busy < 0 && s.queue < 0 && s.latency < 0;
        if (s.cpu >= .85 || s.busy >= .92 || s.queue >= limits_.queue ||
            s.latency >= limits_.latency || flush >= 40000 || w.elapsed > 2 * budget) {
            // Do not preempt or discard work already in flight.
            limit_.store((std::max)(limits_.floor, current / 2), std::memory_order_relaxed);
            cool_ = 0;
            return;
        }
        // A previously fast run should not grant extra slots indefinitely
        // after telemetry disappears or the next reconnect starts from idle.
        if (w.batches == 0 || s.cpu < 0 || noDiskSample) {
            if (stale_ < 5) ++stale_;
            if (stale_ >= 5 && current > limits_.initial)
                limit_.store(limits_.initial, std::memory_order_relaxed);
        } else {
            stale_ = 0;
        }
        if (w.batches == 0 || s.cpu < 0 || s.cpu >= .65 || s.busy >= .70 ||
            s.queue >= limits_.queue / 2 || s.latency >= limits_.latency / 2 ||
            flush >= 20000 || w.elapsed > budget) {
            cool_ = 0;
            return;
        }
        // Require two low-pressure windows and completed local reads. If all
        // disk counters are unavailable, use a more conservative ceiling.
        const unsigned ceiling = noDiskSample ? limits_.initial : limits_.ceiling;
        if (++cool_ >= 2) {
            cool_ = 0;
            if (current < ceiling) limit_.store(current + 1, std::memory_order_relaxed);
        }
    }
    const Limits limits_;
    std::atomic<unsigned> limit_;
    std::mutex workMu_, monitorMu_;
    Work work_{};
    unsigned cool_ = 0, stale_ = 0;

#ifdef _WIN32
    static wchar_t LocalDriveLetter(const std::wstring& path) {
        const auto pos = path.compare(0, 4, L"\\\\?\\") == 0 ? 4u : 0u;
        if (path.size() < pos + 3 || path[pos + 1] != L':' || path[pos + 2] != L'\\') return 0;
        wchar_t letter = path[pos];
        if (letter >= L'a' && letter <= L'z') letter -= L'a' - L'A';
        if (letter < L'A' || letter > L'Z') return 0;
        wchar_t drive[] = L"X:\\";
        drive[0] = letter;
        wchar_t volume[MAX_PATH]{};
        // Folder-mounted volumes must not inherit the containing drive's
        // performance classification, even when both happen to be NTFS.
        if (GetDriveTypeW(drive) != DRIVE_FIXED ||
            !GetVolumePathNameW(path.c_str() + pos, volume, MAX_PATH) ||
            _wcsicmp(volume, drive) != 0) return 0;
        return letter;
    }
    void InitCounters() {
        if (!letter_ || PdhOpenQueryW(nullptr, 0, &query_) != ERROR_SUCCESS) return;
        const auto add = [this](const wchar_t* name, PDH_HCOUNTER& counter) {
            wchar_t path[96]{};
            swprintf_s(path, 96, L"\\LogicalDisk(%lc:)\\%ls", letter_, name);
            if (PdhAddEnglishCounterW(query_, path, 0, &counter) != ERROR_SUCCESS) counter = nullptr;
        };
        add(L"% Idle Time", idleDisk_);
        add(L"Avg. Disk Queue Length", queue_);
        add(L"Avg. Disk sec/Transfer", latency_);
    }
    static double Value(PDH_HCOUNTER counter) {
        PDH_FMT_COUNTERVALUE v{};
        if (!counter || PdhGetFormattedCounterValue(counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100,
            nullptr, &v) != ERROR_SUCCESS ||
            (v.CStatus != PDH_CSTATUS_VALID_DATA && v.CStatus != PDH_CSTATUS_NEW_DATA)) return -1;
        return v.doubleValue;
    }
    static uint64_t Ticks(FILETIME ft) {
        return (uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    }
    void SampleSystem(Sample& s) {
        FILETIME idle{}, kernel{}, user{};
        if (GetSystemTimes(&idle, &kernel, &user)) {
            const auto total = Ticks(kernel) + Ticks(user); // kernel includes idle
            const auto rest = Ticks(idle);
            if (lastTotal_ && total > lastTotal_ && rest >= lastIdle_ &&
                rest - lastIdle_ <= total - lastTotal_)
                s.cpu = 1. - double(rest - lastIdle_) / double(total - lastTotal_);
            lastTotal_ = total;
            lastIdle_ = rest;
        }
        if (!attempted_) {
            attempted_ = true;
            InitCounters();
        }
        if (!query_ || PdhCollectQueryData(query_) != ERROR_SUCCESS) return;
        const double idlePct = Value(idleDisk_);
        if (idlePct >= 0 && idlePct <= 100) s.busy = 1. - idlePct / 100;
        s.queue = Value(queue_);
        s.latency = Value(latency_);
    }
    bool attempted_ = false;
    wchar_t letter_ = 0;
    uint64_t lastTotal_ = 0, lastIdle_ = 0;
    PDH_HQUERY query_ = nullptr;
    PDH_HCOUNTER idleDisk_ = nullptr, queue_ = nullptr, latency_ = nullptr;
#endif
};
} // namespace fsyn
