#pragma once
// V8.6.14: compatibility-aware metadata path join. The FileVersionStore API
// accepts either an older logical Client root (root/IP/ExeFolder) or an
// explicit full Metadata root (root/.fsync_state/IP/D/ClientPath).
// Exactly one .fsync_state component is emitted by FileVersionStore.
#include <string>
#include <utility>
namespace fsyn { namespace metadata_path_policy {
inline bool RelativeSourceState(std::wstring input,bool explicitFullMetadata,
                                std::wstring& output) {
    output.clear();
    if(input.empty())return false;
    const std::wstring privatePrefix=L".fsync_state\\";
    if(explicitFullMetadata && input.compare(0,privatePrefix.size(),privatePrefix)==0)
        input.erase(0,privatePrefix.size());
    if(input.empty() || input.back()==L'\\' || input.front()==L'\\')return false;
    size_t start=0;
    while(start<input.size()) {
        const auto end=input.find(L'\\',start);
        const auto component=input.substr(start,end==std::wstring::npos?
            std::wstring::npos:end-start);
        if(component.empty()||component==L"."||component==L".." ||
           component.find(L':')!=std::wstring::npos ||
           component.find(L'/')!=std::wstring::npos)return false;
        if(end==std::wstring::npos)break;
        start=end+1;
    }
    output=std::move(input);
    return true;
}
}}
