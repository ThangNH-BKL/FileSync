#include "pch.h"
#include "Logger.h"
#include "Util.h"
#include "ClientReportPolicy.h"
#include <vector>
#include <chrono>
#include <share.h>

namespace fsyn {
namespace {

constexpr uint64_t kRotateBytes = 5ull * 1024ull * 1024ull; // 5 MB

std::string TimestampMs() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04u-%02u-%02u %02u:%02u:%02u.%03u",
                  st.wYear, st.wMonth, st.wDay,
                  st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    return buf;
}

const char* LvStr(LogLevel lv) {
    switch (lv) {
        case LogLevel::Info:  return "INFO";
        case LogLevel::Warn:  return "WARN";
        case LogLevel::Error: return "ERR";
    }
    return "???";
}

void AppendSingleLine(std::string& out, const std::string& text) {
    bool separate = false;
    for (unsigned char ch : text) {
        if (ch < 32 || ch == 127) {
            separate = true;
            continue;
        }
        if (separate && ch != ' ' && !out.empty() && out.back() != ' ')
            out.push_back(' ');
        separate = false;
        out.push_back(static_cast<char>(ch));
    }
}
} // namespace

Logger::~Logger() { Close(); }

bool Logger::Open(const std::wstring& pathUtf16, bool enableSnapshot) {
    std::lock_guard<std::mutex> g(mu_);
    if (fp_) { std::fclose(fp_); fp_ = nullptr; }
    path_ = pathUtf16;
    snapshotEnabled_=enableSnapshot;
    return OpenFile_();
}

bool Logger::OpenFile_() {
    fp_ = _wfsopen(path_.c_str(), snapshotEnabled_ ? L"a+b" : L"ab", _SH_DENYWR);
    if (!fp_ && snapshotEnabled_) {
        snapshotEnabled_ = false;
        fp_ = _wfsopen(path_.c_str(), L"ab", _SH_DENYWR);
    }
    if (!fp_) return false;
    const auto size = _fseeki64(fp_, 0, SEEK_END) == 0 ? _ftelli64(fp_) : -1;
    if (size < 0) {
        std::fclose(fp_);
        fp_ = nullptr;
        return false;
    }
    size_ = static_cast<uint64_t>(size);
    if (!size_) {
        constexpr unsigned char bom[] = {0xef, 0xbb, 0xbf};
        size_ = std::fwrite(bom, 1, sizeof(bom), fp_);
    }
    return true;
}

void Logger::RotateIfNeeded_() {
    if (!fp_ || size_ < kRotateBytes) return;

    std::fclose(fp_);
    fp_ = nullptr;

    // Đổi tên path -> path.old (xoay vòng đơn giản, giữ 1 file cũ)
    std::wstring oldPath = path_ + L".old";
    MoveFileExW(path_.c_str(), oldPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    OpenFile_();
}

void Logger::LogFolderChange(const std::string& stamp,const std::string& message){
    std::lock_guard<std::mutex> g(mu_);
    WriteLine_(LogLevel::Info,message,stamp);
}

void Logger::WriteLine_(LogLevel lv, const std::string& msg,const std::string& stamp) {
    std::string line;
    line.reserve(msg.size() + 32);
    line += stamp.empty()?TimestampMs():stamp;
    line += " [";
    line += LvStr(lv);
    line += "] ";
    AppendSingleLine(line, context_);
    AppendSingleLine(line, msg);
    while (!line.empty() && line.back() == ' ') line.pop_back();

    FILE* stream = fp_ ? fp_ : stderr;
    const auto written = std::fwrite(line.data(), 1, line.size(), stream);
    const auto newline = std::fwrite("\r\n", 1, 2, stream);
    std::fflush(stream);
    if (fp_) {
        size_ += written + newline;
        RotateIfNeeded_();
    }

    if (sink_) sink_(sinkCtx_, lv, line);
}

void Logger::Log(LogLevel lv, const std::string& msg) {
    std::lock_guard<std::mutex> g(mu_);
    WriteLine_(lv, msg);
}

void Logger::LogWin32(LogLevel lv, const std::string& msg, DWORD err) {
    std::string m = msg;
    m += " (err=";
    m += std::to_string(err);
    m += " \"";
    m += ErrStr(err);
    m += "\")";
    Log(lv, m);
}

void Logger::SetContext(std::string context) {
    std::lock_guard<std::mutex> g(mu_);
    context_.swap(context);
}

bool Logger::Snapshot(std::vector<uint8_t>& out) {
    std::lock_guard<std::mutex> g(mu_);
    out.clear();
    if(!snapshotEnabled_ || !fp_ || std::fflush(fp_)!=0 || _fseeki64(fp_,0,SEEK_END)!=0) return false;
    const auto n=_ftelli64(fp_);
    if(n<0 || static_cast<uint64_t>(n)>client_report::kMaxBytes) return false;
    if(_fseeki64(fp_,0,SEEK_SET)!=0) return false;
    bool ok=false;
    try {
        out.resize(static_cast<size_t>(n));
        ok=out.empty() || std::fread(out.data(),1,out.size(),fp_)==out.size();
    } catch(...) { ok=false; }
    std::clearerr(fp_);
    if(_fseeki64(fp_,0,SEEK_END)!=0) ok=false;
    if(!ok) out.clear();
    return ok;
}

void Logger::Close() {
    std::lock_guard<std::mutex> g(mu_);
    if (fp_) { std::fclose(fp_); fp_ = nullptr; }
}

} // namespace fsyn
