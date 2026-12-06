#pragma once
// Pure canonical Client-source => physical ServerRoot-relative mapping.
// "D:" is ONLY a display node. On disk it is "D".
#include "ServerDataLayout.h"
#include "UiClientTree.h"
#include <string>
#include <vector>
namespace fsyn { namespace ui_mirrored_tree {
struct Route {
    std::vector<std::wstring> display; // IP, D:, ClientPath...
    std::vector<std::wstring> storage; // IP, IP\D, IP\D\ClientPath...
};
inline Route Make(const std::string& ip,const std::wstring& watchRoot,
                  const std::wstring& boundPhysicalRoot) {
    Route result;
    std::wstring expected;
    const auto display=ui_client_tree::RootSegments(ip,watchRoot);
    if(!ui_client_tree::HasClientDrivePath(display) ||
       !server_data_layout::DataRelative(ip,watchRoot,expected) ||
       server_data_layout::NormalizeComparable(expected)!=
           server_data_layout::NormalizeComparable(boundPhysicalRoot)) return result;
    result.display=display;
    std::wstring physical=display[0];
    result.storage.push_back(physical);
    for(size_t i=1;i<display.size();++i) {
        physical+=L'\\';
        physical+=(i==1?display[i].substr(0,1):display[i]);
        result.storage.push_back(physical);
    }
    return result;
}
}} // namespace fsyn
