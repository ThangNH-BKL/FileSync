#pragma once
#include <windows.h>
#include "ReportTransport.h"
#include "Util.h"
#include <mutex>

namespace fsyn {
namespace manager_report {
inline std::unique_ptr<diagnostic::Reporter> sender;
inline std::mutex mu;
inline bool Read(const std::wstring& key,const wchar_t* name,std::wstring& result){
    wchar_t buf[4097]{};DWORD bytes=sizeof(buf);
    if(RegGetValueW(HKEY_LOCAL_MACHINE,key.c_str(),name,RRF_RT_REG_SZ,nullptr,buf,&bytes)!=ERROR_SUCCESS)return false;
    result=buf;
    SecureZeroMemory(buf,sizeof(buf));
    return !result.empty() && bytes==(result.size()+1)*sizeof(wchar_t);
}
}
inline void StopManagerReports() noexcept {
    std::lock_guard<std::mutex> lock(manager_report::mu);
    manager_report::sender.reset();
}
inline void ReportManagerNote(const std::wstring& id,const std::wstring& text,uint64_t /*eventTime*/) noexcept{
    // Use only an admin-configured worker endpoint. No remote control or
    // file access is granted by a report; timestamps are assigned by Server.
    try{
        if(id.size()!=64||id.find_first_not_of(L"0123456789ABCDEFabcdef")!=std::wstring::npos||text.empty())return;
        const auto key=L"SYSTEM\\CurrentControlSet\\Services\\FileSyncClient_"+id+L"\\Parameters";
        DWORD port=0,enabled=0,bytes=4;
        if(RegGetValueW(HKEY_LOCAL_MACHINE,key.c_str(),L"ManagerEnabled",RRF_RT_REG_DWORD,nullptr,&enabled,&bytes)||
           enabled!=1||RegGetValueW(HKEY_LOCAL_MACHINE,key.c_str(),L"Port",RRF_RT_REG_DWORD,nullptr,&port,&bytes)||
           port==0||port>65535)return;
        std::wstring ip,root,secret;
        if(!manager_report::Read(key,L"ServerIp",ip)||!manager_report::Read(key,L"StableWatchRoot",root))return;
        SourceNote n;n.watchRoot=WideToUtf8(root);n.sourceId=WideToUtf8(id);
        for(auto& c:n.sourceId)if(c>='a'&&c<='f')c-=32;
        const auto a=text.find(L'|');
        const auto b=a==text.npos?text.npos:text.find(L'|',a+1);
        if(b==text.npos){n.code="MANAGER";n.action="BLOCKED";n.detail=WideToUtf8(text);}
        else {
            n.code=WideToUtf8(text.substr(0,a));n.action=WideToUtf8(text.substr(a+1,b-a-1));
            n.detail=WideToUtf8(text.substr(b+1));
        }
        std::lock_guard<std::mutex> lock(manager_report::mu);
        if(!manager_report::sender)manager_report::sender=std::make_unique<diagnostic::Reporter>();
        if(!manager_report::Read(key,L"Token",secret))return;
        const int count=WideCharToMultiByte(CP_ACP,0,secret.data(),int(secret.size()),nullptr,0,nullptr,nullptr);
        std::string token(count,0);
        const int wrote=WideCharToMultiByte(CP_ACP,0,secret.data(),int(secret.size()),token.data(),count,nullptr,nullptr);
        SecureZeroMemory(secret.data(),secret.size()*sizeof(wchar_t));
        if(wrote>0)manager_report::sender->Offer(WideToUtf8(ip),uint16_t(port),token,std::move(n));
        if(count)SecureZeroMemory(token.data(),token.size());
    }catch(...){}
}
}
