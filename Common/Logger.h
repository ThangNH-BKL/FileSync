#pragma once
// Logger.h — log UTF-8, có timestamp ms, thread-safe, flush ngay, xoay khi > 5MB.
// Dùng ở cả Client/Server (mỗi app 1 Logger riêng) và trong Tests.

#include <string>
#include <mutex>
#include <cstdio>
#include <vector>
#include <cstdint>

namespace fsyn {

enum class LogLevel { Info = 0, Warn = 1, Error = 2 };

class Logger {
public:
    Logger() = default;
    ~Logger();
    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

    // Mở file (append). Trả false nếu không mở được.
    bool Open(const std::wstring& pathUtf16, bool enableSnapshot = false);

    // Ghi 1 dòng. Nếu file chưa Open → ghi ra stderr.
    void Log(LogLevel lv, const std::string& msg);
    void LogFolderChange(const std::string& stamp,const std::string& message);

    // Log lỗi Win32 kèm mã lỗi.
    void LogWin32(LogLevel lv, const std::string& msg, DWORD err);

    // Immutable, bounded copy of the current log under the writer mutex.
    bool Snapshot(std::vector<uint8_t>& out);
    void Close();
    void SetContext(std::string context);

    // Callback tuỳ chọn: nhận mỗi dòng log (đã có timestamp) để UI hiển thị.
    using Sink = void(*)(void* ctx, LogLevel lv, const std::string& line);
    void SetSink(Sink sink, void* ctx) { sink_ = sink; sinkCtx_ = ctx; }

private:
    bool OpenFile_();
    void RotateIfNeeded_();
    void WriteLine_(LogLevel lv, const std::string& msg,const std::string& stamp={});

    std::mutex  mu_;
    FILE*       fp_        = nullptr;
    std::wstring path_;
    std::string context_;
    bool        snapshotEnabled_ = false;
    uint64_t    size_      = 0;
    Sink        sink_      = nullptr;
    void*       sinkCtx_   = nullptr;
};

} // namespace fsyn
