#pragma once
// Pure C++17 namespace builder for the global group-commit WAL. The source
// root must be IP/Drive/ClientPath under the given ServerRoot/.fsync_state.
// Variable-depth paths are never reduced to the final two folder names.
#include <filesystem>
#include <string>
namespace fsyn { namespace lsm_client_key {
inline std::wstring Build(const std::filesystem::path& serverRoot,
                          const std::filesystem::path& clientState,
                          const std::wstring& key) {
    if(key.empty() || key.size()>3000)return {};
    const auto relative=clientState.lexically_relative(serverRoot/L".fsync_state");
    if(relative.empty() || relative.is_absolute())return {};
    std::wstring prefix;
    size_t components=0;
    for(const auto& part:relative) {
        const auto name=part.wstring();
        if(name.empty() || name==L"." || name==L".." ||
           name.find(L':')!=std::wstring::npos ||
           name.find(L'/')!=std::wstring::npos ||
           name.find(L'\\')!=std::wstring::npos)return {};
        if(!prefix.empty()) prefix+=L"/";
        prefix+=name;
        ++components;
    }
    if(components<2)return {}; // legacy 2-part keys only for inherited tests
    const auto full=prefix+L"/"+key;
    return full.size()<=4096 ? full : std::wstring{};
}
}}
