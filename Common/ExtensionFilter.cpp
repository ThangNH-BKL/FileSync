#include "pch.h"
#include "ExtensionFilter.h"
#include "LogFolderPolicy.h"
#include <algorithm>
#include <utility>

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

} // namespace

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

bool ExtensionFilter::Accept(const std::string& relPathUtf8) const {
    if (log_folder::ExcludedFile(relPathUtf8, skipLog_)) return false;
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
