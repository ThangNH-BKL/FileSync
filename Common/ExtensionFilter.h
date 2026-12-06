#pragma once
// ExtensionFilter.h — Bộ lọc đuôi file.
// Cấu hình dạng "*.txt,*.log,*" — không phân biệt hoa/thường; "*" = tất cả.

#include <string>
#include <vector>
#include <unordered_set>

namespace fsyn {

class ExtensionFilter {
public:
    // Parse chuỗi cấu hình; "*" hoặc rỗng -> acceptAll.
    void Parse(const std::string& spec);
    void SetSkipLog(bool skip) noexcept { skipLog_ = skip; }
    bool SkipLog() const noexcept { return skipLog_; }

    // Trả true nếu đường dẫn có đuôi được chấp nhận.
    // Path có thể chứa dấu \ hoặc /; chỉ phần đuôi sau dấu chấm cuối được so.
    bool Accept(const std::string& relPathUtf8) const;

    // True means all extensions, not that excluded directories are allowed.
    bool AcceptAll() const { return acceptAll_; }
    std::string Spec() const;

private:
    bool acceptAll_ = true;
    bool skipLog_ = false;
    std::unordered_set<std::string> exts_;  // lưu dạng ".txt", ".log" (đã lowercase)
};

} // namespace fsyn
