#pragma once
#include "InstanceIdentity.h"
#include <string>
#include <cwctype>
namespace fsyn { namespace executable_root_policy {
inline bool SameDirectory(const std::wstring& selected,const std::wstring& runningExeDir) {
    return instance_identity::NormalizeDirectory(selected)==
           instance_identity::NormalizeDirectory(runningExeDir);
}
inline bool LooksLikeIpv4DataFolder(const std::wstring& part) {
    if(part.empty() || part.size()>15) return false;
    unsigned octets=0;size_t i=0;
    while(i<part.size()) {
        const auto end=part.find(L'.',i);
        const auto stop=end==std::wstring::npos?part.size():end;
        if(stop==i || stop-i>3) return false;
        unsigned n=0;
        for(size_t j=i;j<stop;++j) {
            if(part[j]<L'0'||part[j]>L'9')return false;
            n=n*10+(part[j]-L'0');
        }
        if(n>255)return false;
        ++octets;
        if(end==std::wstring::npos)break;
        i=end+1;
    }
    return octets==4;
}
}} // namespace fsyn
