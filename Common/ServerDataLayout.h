#pragma once
// FileSync V8.6.14: both Data and per-Client Metadata mirror IP\DRIVE\ClientPath.
// Disk names use D, E, F (no colon) while the UI displays D:, E:, F:.
// This is a PURE C++17 validator/mapper.
#include <string>
#include <vector>
#include <cwctype>

namespace fsyn { namespace server_data_layout {
inline bool SafeComponent(const std::wstring& s) {
    if(s.empty() || s==L"." || s==L".." || s.size()>255 || s.back()==L' ' || s.back()==L'.') return false;
    for(wchar_t ch:s) {
        if(ch<32 || ch==L'\\'||ch==L'/'||ch==L':'||ch==L'*'||ch==L'?'||ch==L'"'||
           ch==L'<'||ch==L'>'||ch==L'|') return false;
    }
    std::wstring base=s.substr(0,s.find(L'.'));
    for(auto& c:base) c=static_cast<wchar_t>(std::towupper(c));
    if(base==L"CON"||base==L"PRN"||base==L"AUX"||base==L"NUL")return false;
    if(base.size()==4 && (base.substr(0,3)==L"COM"||base.substr(0,3)==L"LPT") &&
       base[3]>=L'1' && base[3]<=L'9')return false;
    return true;
}
inline bool ParseWatchRoot(const std::wstring& input,std::vector<std::wstring>& components) {
    components.clear();
    if(input.size()<4 || input.size()>1024) return false;
    const wchar_t drive=static_cast<wchar_t>(std::towupper(input[0]));
    if(drive<L'A'||drive>L'Z'||input[1]!=L':'||
       (input[2]!=L'\\' && input[2]!=L'/'))return false;
    if(input.back()==L'\\' || input.back()==L'/') {
        if(input.size()==3) return false;
    }
    std::wstring component;
    for(size_t i=3;i<input.size();++i) {
        const wchar_t ch=input[i];
        if(ch==L'\\' || ch==L'/') {
            if(!SafeComponent(component)) return false;
            components.push_back(component); component.clear();
        } else component.push_back(ch);
    }
    if(!component.empty()) {
        if(!SafeComponent(component))return false;
        components.push_back(component);
    } else if(input.back()==L'\\'||input.back()==L'/') {
        // One trailing delimiter is harmless for a non-drive-root path.
        if(components.empty())return false;
    }
    return !components.empty();
}
inline bool DataRelative(const std::string& ip,const std::wstring& watchRoot,std::wstring& out) {
    out.clear();
    if(ip.empty()||ip.size()>15)return false;
    unsigned octets=0;size_t st=0;
    while(st<ip.size()) {
        const auto k=ip.find('.',st),end=k==std::string::npos?ip.size():k;
        if(end==st||end-st>3)return false;
        int n=0;for(size_t i=st;i<end;++i) {
            if(ip[i]<'0'||ip[i]>'9')return false;
            n=n*10+ip[i]-'0';
        }
        if(n>255)return false;
        ++octets;if(k==std::string::npos)break;st=k+1;
    }
    if(octets!=4)return false;
    std::vector<std::wstring> segments;
    if(!ParseWatchRoot(watchRoot,segments))return false;
    out.assign(ip.begin(),ip.end());
    out += L'\\';
    out += static_cast<wchar_t>(std::towupper(watchRoot[0]));
    for(const auto& s:segments) {out+=L'\\';out+=s;}
    return true;
}
inline std::wstring NormalizeComparable(std::wstring s) {
    for(auto& c:s) {
        if(c==L'/')c=L'\\';
        c=static_cast<wchar_t>(std::towlower(c));
    }
    while(s.size()>3 && s.back()==L'\\')s.pop_back();
    return s;
}
inline bool Overlaps(const std::wstring& left,const std::wstring& right) {
    auto a=NormalizeComparable(left),b=NormalizeComparable(right);
    return a==b || (a.size()<b.size() && b.compare(0,a.size(),a)==0 && b[a.size()]==L'\\') ||
           (b.size()<a.size() && a.compare(0,b.size(),b)==0 && a[b.size()]==L'\\');
}
}}
