#pragma once
// ExtensionFilter.h — Bộ lọc đuôi file.
// Cấu hình dạng "*.txt,*.log,*" — không phân biệt hoa/thường; "*" = tất cả.

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>
#include <unordered_set>

namespace fsyn {

class ExtensionFilter {
public:
    // Parse chuỗi cấu hình; "*" hoặc rỗng -> acceptAll.
    void Parse(const std::string& spec);
    static constexpr std::size_t kMaxFolderSpecBytes = 4096;
    // Empty disables the folder filter. Invalid input leaves the previous policy intact.
    bool SetFolderSpec(const std::string& spec);
    const std::string& FolderSpec() const noexcept { return folderSpec_; }
    bool SetExclusionSpecs(const std::string& folders, const std::string& files);
    const std::string& ExcludedFolderSpec() const noexcept { return excludedFolderSpec_; }
    const std::string& ExcludedFileSpec() const noexcept { return excludedFileSpec_; }
    bool HasExclusions() const noexcept { return !excludedFolderNames_.empty() || !excludedFileNames_.empty(); }
    bool IsExcludedFolderName(std::wstring_view name) const;
    void SetSkipLog(bool skip) noexcept { skipLog_ = skip; }
    bool SkipLog() const noexcept { return skipLog_; }

    // Trả true nếu đường dẫn có đuôi được chấp nhận.
    // Path có thể chứa dấu \ hoặc /; chỉ phần đuôi sau dấu chấm cuối được so.
    // Folder policy is independent of the allowed file extensions.
    bool AcceptDirectory(const std::string& relative, bool requireSelection = true) const;
    bool Accept(const std::string& relPathUtf8) const;

    // True means all extensions, not that excluded directories are allowed.
    bool AcceptAll() const { return acceptAll_; }
    std::string Spec() const;

private:
    std::string folderSpec_;
    std::vector<std::wstring> folderNames_;
    std::string excludedFolderSpec_, excludedFileSpec_;
    std::vector<std::wstring> excludedFolderNames_, excludedFileNames_;
    bool acceptAll_ = true;
    bool skipLog_ = false;
    std::unordered_set<std::string> exts_;  // lưu dạng ".txt", ".log" (đã lowercase)
};

} // namespace fsyn
