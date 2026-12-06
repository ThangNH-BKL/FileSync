#pragma once
// Portable, side-effect-free name selection. The new root is a SIBLING,
// never a child of a legacy ServerRoot (including a path ending in \\).
#include <filesystem>
#include <string>
#include <system_error>
namespace fsyn { namespace server_root_suggestion {
inline std::filesystem::path Candidate(const std::filesystem::path& input,unsigned ordinal=1) {
    auto path=input;
    while(path.filename().empty() && path.has_parent_path() && path!=path.root_path())
        path=path.parent_path();
    if(path.empty() || path==path.root_path() || path.filename().empty())return {};
    std::wstring name=path.filename().wstring()+L"_V8615_Fresh";
    if(ordinal>1) name+=L"_"+std::to_wstring(ordinal);
    return path.parent_path()/name;
}
template<typename Exists>
std::filesystem::path FirstUnused(const std::filesystem::path& oldRoot,Exists exists) {
    for(unsigned i=1;i<=100;++i) {
        const auto next=Candidate(oldRoot,i);
        if(next.empty())return {};
        bool readable=true;
        if(!exists(next,readable)) {
            if(readable)return next;
            return {};
        }
    }
    return {};
}
}} // namespace fsyn::server_root_suggestion
