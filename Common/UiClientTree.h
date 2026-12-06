#pragma once
// Display-only mapping. Client-supplied WatchRoot NEVER becomes a Server path.
// The physical path remains ServerRoot\HostKey\relative-file exactly as V8.6.9.
// A missing/invalid WatchRoot must NOT create an IP\ExeFolder fallback node:
// that duplicates the real IP\D:\...\ExeFolder branch for historical HostKeys.
#include "UiServerTreePath.h"
#include "UiNetworkPath.h"
#include <string>
#include <vector>
#include <cctype>

namespace fsyn { namespace ui_client_tree {
inline std::vector<std::wstring> RootSegments(const std::string& ip,
                                               const std::wstring& watchRoot) {
    std::vector<std::wstring> result;
    if(!ui_path::IsIpv4(ip)) return result;
    result.push_back(std::wstring(ip.begin(),ip.end()));
    // Only trusted syntax, NOT a trusted path. Normalize drive letter to D:.
    if(watchRoot.size()<3 || watchRoot.size()>2048 ||
       !((watchRoot[0]>=L'A'&&watchRoot[0]<=L'Z') ||
         (watchRoot[0]>=L'a'&&watchRoot[0]<=L'z')) ||
       watchRoot[1]!=L':' || (watchRoot[2]!=L'\\'&&watchRoot[2]!=L'/')) {
        return result; // Keep only the IP until an authentic Client path is known.
    }
    wchar_t drive=watchRoot[0];
    if(drive>=L'a'&&drive<=L'z') drive-=L'a'-L'A';
    std::wstring driveLabel(1,drive);driveLabel+=L':';
    std::vector<std::wstring> fragments{driveLabel};
    size_t start=3;
    while(start<watchRoot.size()) {
        size_t end=watchRoot.find_first_of(L"\\/",start);
        if(end==std::wstring::npos) end=watchRoot.size();
        const auto seg=watchRoot.substr(start,end-start);
        if(!ui_tree::IsSafeComponent(seg)) {
            return {std::wstring(ip.begin(),ip.end())}; // No invented folder.
        }
        fragments.push_back(seg);
        start=end+1;
        if(start==watchRoot.size()) break;
    }
    result.insert(result.end(),fragments.begin(),fragments.end());
    return result;
}
// Return true only when the original, validated drive path is available.
// IP-only fallback is a valid summary node, NOT a location to attach files.
inline bool HasClientDrivePath(const std::vector<std::wstring>& segments) {
    return segments.size() >= 2 && segments[1].size() == 2 &&
           segments[1][0] >= L'A' && segments[1][0] <= L'Z' &&
           segments[1][1] == L':';
}
inline bool SplitStoragePath(const std::wstring& storage,
                             std::wstring& hostKey,
                             std::vector<std::wstring>& tail) {
    hostKey.clear();tail.clear();
    const auto p=storage.find(L'\\');
    if(p==std::wstring::npos || p==0) return false;
    const auto q=storage.find(L'\\',p+1);
    if(q==p+1) return false;
    const auto ip=storage.substr(0,p),exe=storage.substr(p+1,q==std::wstring::npos?std::wstring::npos:q-p-1);
    if(!ui_path::IsIpv4(std::wstring_view(ip)) ||
       !ui_tree::IsSafeComponent(exe)) return false;
    hostKey=ip+L"\\"+exe;
    if(q==std::wstring::npos) return true;
    if(storage.back()==L'\\') {hostKey.clear();return false;}
    size_t start=q+1;
    while(start<storage.size()) {
        auto end=storage.find(L'\\',start);
        if(end==std::wstring::npos) end=storage.size();
        auto seg=storage.substr(start,end-start);
        if(!ui_tree::IsSafeComponent(seg)) {hostKey.clear();tail.clear();return false;}
        tail.push_back(std::move(seg));start=end+1;
    }
    return true;
}
}} // namespace fsyn::ui_client_tree
