#pragma once
// V8.6.33.1: a bounded Exit-for-copy request and a process-lifetime stop record.
// These identifiers correlate one local instance/job; they are not credentials.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include "UiNetworkPath.h"

namespace fsyn { namespace exe_copy {
using Digest = std::array<uint8_t,32>;
using Id = std::array<uint8_t,16>;
using Wire = std::array<uint8_t,80>;
constexpr uint64_t MinStoppedDelayMs = 5000;
constexpr uint64_t RequestLifetimeMs = 30000;
constexpr uint64_t MaxExeBytes = 128ull * 1024 * 1024;
enum class Kind : uint8_t { Running=1, CleanStopped=2, Request=3, Stopped=4 };
struct Record {
    Kind kind = Kind::Running;
    Digest root{};
    Id boot{},job{};
};
template<size_t N> inline bool Nonzero(const std::array<uint8_t,N>& value) {
    return std::any_of(value.begin(),value.end(),[](uint8_t b){return b!=0;});
}
inline bool ValidRecord(const Record& record) {
    if(!Nonzero(record.root)||!Nonzero(record.boot))return false;
    switch(record.kind) {
    case Kind::Running: case Kind::CleanStopped:return !Nonzero(record.job);
    case Kind::Request: case Kind::Stopped:return Nonzero(record.job);
    }
    return false;
}
inline Wire Encode(const Record& record) {
    Wire wire{};
    const uint8_t magic[8]={'F','S','C','P','3','3','0','1'};
    std::copy_n(magic,8,wire.begin());
    wire[8]=static_cast<uint8_t>(record.kind);
    std::copy(record.root.begin(),record.root.end(),wire.begin()+16);
    std::copy(record.boot.begin(),record.boot.end(),wire.begin()+48);
    std::copy(record.job.begin(),record.job.end(),wire.begin()+64);
    return wire;
}
inline bool Decode(const Wire& wire,Record& record) {
    const uint8_t magic[8]={'F','S','C','P','3','3','0','1'};
    if(!std::equal(magic,magic+8,wire.begin()))return false;
    for(size_t i=9;i<16;++i)if(wire[i])return false;
    Record decoded{};
    decoded.kind=static_cast<Kind>(wire[8]);
    std::copy_n(wire.begin()+16,32,decoded.root.begin());
    std::copy_n(wire.begin()+48,16,decoded.boot.begin());
    std::copy_n(wire.begin()+64,16,decoded.job.begin());
    if(!ValidRecord(decoded))return false;
    record=decoded;return true;
}
// Length is checked before any byte is read; malformed TCP/file payloads never
// mutate the caller's previous record.
inline bool Decode(const uint8_t* data,size_t length,Record& record) {
    if(!data||length!=Wire{}.size())return false;
    Wire wire{};
    std::copy_n(data,wire.size(),wire.begin());
    return Decode(wire,record);
}
inline bool SameInstance(const Record& a,const Record& b) {
    return a.root==b.root&&a.boot==b.boot;
}
inline bool SameRecord(const Record& a,const Record& b) {
    return a.kind==b.kind&&SameInstance(a,b)&&a.job==b.job;
}
inline bool IsStoppedRecord(const Record& record) {
    return ValidRecord(record)&&(record.kind==Kind::CleanStopped||record.kind==Kind::Stopped);
}
inline bool AcceptRequest(const Record& request,const Record& running) {
    return ValidRecord(request)&&ValidRecord(running)&&request.kind==Kind::Request&&
           running.kind==Kind::Running&&SameInstance(request,running);
}
inline bool MatchingStop(const Record& stopped,const Record& request) {
    return ValidRecord(stopped)&&ValidRecord(request)&&stopped.kind==Kind::Stopped&&
           request.kind==Kind::Request&&SameInstance(stopped,request)&&stopped.job==request.job;
}
inline bool CanReplace(const Record& observed,const Record& expected,bool exclusive,
                       bool oldUnchanged,bool stagedMatches,uint64_t stoppedForMs) {
    if(!exclusive||!oldUnchanged||!stagedMatches||stoppedForMs<MinStoppedDelayMs)return false;
    if(expected.kind==Kind::Request)return MatchingStop(observed,expected);
    return IsStoppedRecord(expected)&&SameRecord(observed,expected);
}
inline bool LocalRequestFresh(uint64_t receivedMs,uint64_t nowMs) {
    return nowMs>=receivedMs&&nowMs-receivedMs<=RequestLifetimeMs;
}
inline bool SafeRoot(const std::wstring& root) {
    if(root.size()<4||root.size()>30000||root[1]!=L':'||root[2]!=L'\\')return false;
    const wchar_t drive=root[0];
    if(!((drive>=L'A'&&drive<=L'Z')||(drive>=L'a'&&drive<=L'z')))return false;
    size_t start=3;
    while(start<root.size()) {
        const auto slash=root.find(L'\\',start);
        const auto end=slash==std::wstring::npos?root.size():slash;
        if(end==start)return false;
        const auto component=root.substr(start,end-start);
        if(component==L"."||component==L".."||component.front()==L' '||
           component.back()==L' '||component.back()==L'.')return false;
        for(wchar_t c:component)if(c<32||c==L':'||c==L'/'||c==L'"'||c==L'<'||
                                  c==L'>'||c==L'|'||c==L'?'||c==L'*')return false;
        if(slash==std::wstring::npos)return true;
        start=slash+1;
    }
    return false; // a trailing slash is normalized before calling this helper
}
inline std::wstring NormalizeRoot(std::wstring root) {
    for(auto& c:root)if(c==L'/')c=L'\\';
    while(root.size()>3&&root.back()==L'\\')root.pop_back();
    return SafeRoot(root)?root:std::wstring();
}
inline std::wstring UncRoot(const std::string& ip,const std::wstring& input) {
    const auto root=NormalizeRoot(input);
    if(root.empty()||ip.empty()||ip.back()=='.')return {};
    return ui_path::StandardSharePath(ip,root);
}
}} // namespace fsyn::exe_copy
