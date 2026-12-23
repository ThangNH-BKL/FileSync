#pragma once
// V8.6.18: fixed folder exclusion, independent of extension filter.
// Exclude Log/Logs, temporary sync subtrees and FileClient diagnostic logs.
// V8.6.29: optional Server-controlled .log suffix exclusion for ordinary data.
#include <algorithm>
#include <string_view>
#include "Protocol.h"

namespace fsyn { namespace log_folder {
template<class C> inline bool Separator(C c) noexcept { return c==C('\\') || c==C('/'); }
template<class C> inline bool Name(std::basic_string_view<C> s) noexcept {
    // Win32 normalizes trailing dots/spaces in ordinary path components.
    while (!s.empty() && (s.back()==C('.') || s.back()==C(' '))) s.remove_suffix(1);
    return (s.size()==3 || (s.size()==4 && (s[3]==C('S') || s[3]==C('s')))) &&
        (s[0]==C('L') || s[0]==C('l')) && (s[1]==C('O') || s[1]==C('o')) &&
        (s[2]==C('G') || s[2]==C('g'));
}
template<class C> inline bool ContainsFolderMarker(std::basic_string_view<C> component, std::string_view marker) noexcept {
    const auto matches = [](C character, char expected) {
        if (character >= C('A') && character <= C('Z')) character = C(character - C('A') + C('a'));
        return character == C(expected);
    };
    return std::search(component.begin(), component.end(), marker.begin(), marker.end(), matches) != component.end();
}
template<class C> inline bool Path(std::basic_string_view<C> s, bool includeFinal, bool syncSubtree = false) noexcept {
    const auto excluded = [syncSubtree](std::basic_string_view<C> component) {
        return Name(component) || (syncSubtree &&
            (ContainsFolderMarker(component, "_me") || ContainsFolderMarker(component, ".collector")));
    };
    size_t start=0;
    for(size_t i=0;i<s.size();++i) {
        if(Separator(s[i])) {
            if(excluded(s.substr(start,i-start))) return true;
            start=i+1;
        }
    }
    return includeFinal && excluded(s.substr(start));
}
inline bool DirectoryName(std::string_view s) noexcept {return Name(s);}
inline bool DirectoryName(std::wstring_view s) noexcept {return Name(s);}
inline bool ExcludedDirectory(std::string_view s) noexcept {return Path(s,true);}
inline bool ExcludedDirectory(std::wstring_view s) noexcept {return Path(s,true);}
// The marker rule takes a path relative to the Watch folder.
inline bool ExcludedSyncDirectory(std::string_view s) noexcept {return Path(s,true,true);}
inline bool ExcludedSyncDirectory(std::wstring_view s) noexcept {return Path(s,true,true);}
template<class C> inline bool DiagnosticFile(std::basic_string_view<C> s) noexcept {
    size_t start=0;
    for(size_t i=0;i<s.size();++i) if(Separator(s[i])) start=i+1;
    s.remove_prefix(start);
    while(!s.empty()&&(s.back()==C('.')||s.back()==C(' '))) s.remove_suffix(1);
    const auto eq=[&](std::string_view name){
        if(s.size()!=name.size()) return false;
        for(size_t i=0;i<s.size();++i){ C c=s[i]; if(c>=C('A')&&c<=C('Z')) c=C(c-C('A')+C('a'));
            if(c!=C(name[i])) return false; }
        return true;
    };
    return eq("client_conn.log") || eq("client_conn.log.old") || eq(".filesyncidentity");
}
template<class C> inline bool LogExtension(std::basic_string_view<C> s) noexcept {
    size_t start=0;
    for(size_t i=0;i<s.size();++i) if(Separator(s[i])) start=i+1;
    s.remove_prefix(start);
    while(!s.empty()&&(s.back()==C('.')||s.back()==C(' '))) s.remove_suffix(1);
    if(s.size()<4) return false;
    s.remove_prefix(s.size()-4);
    return s[0]==C('.') && (s[1]==C('l')||s[1]==C('L')) &&
        (s[2]==C('o')||s[2]==C('O')) && (s[3]==C('g')||s[3]==C('G'));
}
inline bool ExcludedFile(std::string_view s, bool skipLog=false) noexcept {
    return Path(s,false,true)||DiagnosticFile(s)||(skipLog&&LogExtension(s));
}
inline bool ExcludedFile(std::wstring_view s, bool skipLog=false) noexcept {
    return Path(s,false,true)||DiagnosticFile(s)||(skipLog&&LogExtension(s));
}
inline const std::string& Target(const FileEventMsg& e) noexcept {
    return e.action==FileAction::Renamed && !e.newRelPath.empty()?e.newRelPath:e.relPath;
}
// Keep a delete and a new creation at the same pathname as separate intents.
inline std::string EventQueueKey(const FileEventMsg& e) {
    if (e.action != FileAction::Deleted) return Target(e);
    return std::string(1, '\0') + e.instanceId + e.relPath;
}
// A file moved out of an excluded directory becomes eligible under its new name.
inline bool NormalizeEvent(FileEventMsg& e, bool skipLog=false) {
    if(ExcludedFile(Target(e),skipLog)) return false;
    if(e.action==FileAction::Renamed && !e.newRelPath.empty() && ExcludedFile(e.relPath,skipLog)) {
        e.relPath=e.newRelPath; e.newRelPath.clear(); e.action=FileAction::Created;
    }
    return true;
}
}} // namespace fsyn::log_folder
