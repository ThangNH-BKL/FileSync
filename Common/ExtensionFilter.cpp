#include "pch.h"
#include "ExtensionFilter.h"
#include "LogFolderPolicy.h"
#include <algorithm>
#include <utility>
#include <string_view>
#ifndef _WIN32
#include <codecvt>
#include <locale>
#include <cwctype>
#endif

namespace fsyn {
namespace {

std::string TrimAscii(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

std::string ToLowerAscii(std::string input) {
    for (auto& c : input) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return input;
}

std::wstring StrictWide(std::string_view value) {
#ifdef _WIN32
    const int count = static_cast<int>(value.size());
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), count, nullptr, 0);
    if (length <= 0) return {};
    std::wstring wide(length, L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), count, wide.data(), length) != length)
        return {};
    return wide;
#else
    // The portable validation build does not link Win32.
    try {
        std::wstring_convert<std::codecvt_utf8_utf16<wchar_t>> convert;
        auto wide = convert.from_bytes(value.data(), value.data() + value.size());
        return convert.converted() == value.size() ? wide : std::wstring{};
    } catch (const std::range_error&) {
        return {};
    }
#endif
}

bool SameName(std::wstring_view component, std::wstring_view name) {
#ifdef _WIN32
    return CompareStringOrdinal(component.data(), static_cast<int>(component.size()),
                                name.data(), static_cast<int>(name.size()), TRUE) == CSTR_EQUAL;
#else
    return std::equal(component.begin(), component.end(), name.begin(), name.end(),
                      [](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); });
#endif
}

bool MatchesName(std::wstring_view component, const std::vector<std::wstring>& names) {
    return std::any_of(names.begin(), names.end(), [&](const auto& name) { return SameName(component, name); });
}

bool HasNamedAncestor(std::wstring_view directories, const std::vector<std::wstring>& names) {
    for (size_t start = 0; start < directories.size();) {
        const auto separator = directories.find_first_of(L"\\/", start);
        const auto end = separator == std::wstring::npos ? directories.size() : separator;
        if (end != start) {
            const auto component = std::wstring_view(directories).substr(start, end - start);
            if (MatchesName(component, names)) return true;
        }
        start = end + 1;
    }
    return false;
}

bool ParseNames(const std::string& spec, std::vector<std::wstring>& names) {
    if (spec.size() > ExtensionFilter::kMaxFolderSpecBytes) return false;
    if (!spec.empty()) {
        size_t start = 0;
        for (;;) {
            const auto end = spec.find_first_of(",;", start);
            const auto name = StrictWide(TrimAscii(spec.substr(start, end == std::string::npos ? end : end - start)));
            if (name.empty() || name.size() > 255 || name.back() == L'.' ||
                name.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos ||
                std::any_of(name.begin(), name.end(), [](wchar_t ch) { return ch < 32; }))
                return false;
            names.push_back(name);
            if (end == std::string::npos) break;
            start = end + 1;
        }
    }
    return true;
}

} // namespace

bool ExtensionFilter::SetFolderSpec(const std::string& spec) {
    std::vector<std::wstring> names;
    if (!ParseNames(spec, names)) return false;
    folderSpec_ = spec;
    folderNames_ = std::move(names);
    return true;
}

bool ExtensionFilter::SetExclusionSpecs(const std::string& folders, const std::string& files) {
    std::vector<std::wstring> folderNames, fileNames;
    if (!ParseNames(folders, folderNames) || !ParseNames(files, fileNames)) return false;
    excludedFolderSpec_ = folders;
    excludedFileSpec_ = files;
    excludedFolderNames_ = std::move(folderNames);
    excludedFileNames_ = std::move(fileNames);
    return true;
}

void ExtensionFilter::Parse(const std::string& spec) {
    exts_.clear();
    acceptAll_ = false;

    std::string trimmed = TrimAscii(spec);
    if (trimmed.empty() || trimmed == "*") {
        acceptAll_ = true;
        return;
    }

    size_t start = 0;
    while (start <= trimmed.size()) {
        size_t pos = trimmed.find(',', start);
        std::string tok = (pos == std::string::npos)
            ? trimmed.substr(start)
            : trimmed.substr(start, pos - start);
        tok = TrimAscii(tok);

        if (tok == "*") {
            acceptAll_ = true;
            exts_.clear();
            return;
        }

        // Chấp nhận cả ".txt" lẫn "*.txt" — chuẩn hóa thành ".txt"
        if (tok.size() >= 2 && tok[0] == '*' && tok[1] == '.') tok = tok.substr(1);
        if (!tok.empty() && tok[0] != '.') tok = "." + tok;
        if (tok.size() > 1) {
            exts_.insert(ToLowerAscii(std::move(tok)));
        }

        if (pos == std::string::npos) break;
        start = pos + 1;
    }

    if (exts_.empty()) acceptAll_ = true;
}

std::string ExtensionFilter::Spec() const {
    if(acceptAll_)return "*";
    std::vector<std::string> sorted(exts_.begin(),exts_.end());
    std::sort(sorted.begin(),sorted.end());
    std::string out;for(const auto& ext:sorted){if(!out.empty())out+=",";out+=ext;}return out;
}

bool ExtensionFilter::IsExcludedFolderName(std::wstring_view name) const {
    return MatchesName(name, excludedFolderNames_);
}

bool ExtensionFilter::AcceptDirectory(const std::string& relative, bool requireSelection) const {
    if (relative.empty()) return true; // the bound client root
    if (log_folder::ExcludedSyncDirectory(relative)) return false;
    if (excludedFolderNames_.empty() && (!requireSelection || folderNames_.empty())) return true;
    const auto path = StrictWide(relative);
    return !path.empty() && !HasNamedAncestor(path, excludedFolderNames_) &&
        (!requireSelection || folderNames_.empty() || HasNamedAncestor(path, folderNames_));
}

bool ExtensionFilter::Accept(const std::string& relPathUtf8) const {
    if (log_folder::ExcludedFile(relPathUtf8, skipLog_)) return false;
    if (!folderNames_.empty() || HasExclusions()) {
        const auto path = StrictWide(relPathUtf8);
        if (path.empty()) return false;
        const auto slash = path.find_last_of(L"\\/");
        const auto filename = std::wstring_view(path).substr(slash == std::wstring::npos ? 0 : slash + 1);
        const auto directories = slash == std::wstring::npos ? std::wstring_view{} : std::wstring_view(path).substr(0, slash);
        if (MatchesName(filename, excludedFileNames_) ||
            (!excludedFolderNames_.empty() && HasNamedAncestor(directories, excludedFolderNames_)) ||
            (!folderNames_.empty() && !HasNamedAncestor(directories, folderNames_))) return false;
    }
    if (acceptAll_) return true;
    if (relPathUtf8.empty()) return false;

    // Bỏ phần thư mục — chỉ xét tên file
    const auto slash = relPathUtf8.find_last_of("\\/");
    const auto dot = relPathUtf8.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return false;
    std::string ext = ToLowerAscii(relPathUtf8.substr(dot));
    return exts_.find(ext) != exts_.end();
}

} // namespace fsyn
