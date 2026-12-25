#pragma once
// A positive durable record means a specific physical generation was known
// to exist, not merely reserved. No per-file tombstone file is created.
#include "ServerLsmBaselineIndex.h"
#include "ServerDataLayout.h"
#include "VersionedFileNames.h"
#include <filesystem>
#include <string>
namespace fsyn { namespace retention_history {
inline bool ValidIdentity(const std::string& id) {
    if(id.size()!=40 || id==std::string(40,'0'))return false;
    for(char c:id)if(!((c>='0'&&c<='9')||(c>='a'&&c<='f')))return false;
    return true;
}
inline std::wstring Key(const std::wstring& root,const std::wstring& physical,const std::string& id) {
    if(!ValidIdentity(id))return {};
    auto base=server_data_layout::NormalizeComparable(root);
    auto path=server_data_layout::NormalizeComparable(physical);
    if(!base.empty() && base.back()!=L'\\')base+=L'\\';
    if(base.empty()||path.size()<=base.size()||path.compare(0,base.size(),base))return {};
    auto rel=path.substr(base.size());
    size_t start=0,count=0;
    while(start<rel.size()) {
        auto end=rel.find(L'\\',start);if(end==std::wstring::npos)end=rel.size();
        if(!server_data_layout::SafeComponent(rel.substr(start,end-start)))return {};
        ++count;start=end+1;
    }
    if(count<4 || rel.size()+41>3000)return {};
    return rel+L"|"+std::wstring(id.begin(),id.end());
}
class History {
public:
    explicit History(std::filesystem::path root):root_(std::move(root)),
        index_(root_,ServerLsmBaselineIndex::Namespace::RetentionHistory),
        content_(root_,ServerLsmBaselineIndex::Namespace::LatestContent) {}
    bool Tracking() const {return tracking_;}
    bool Ready() {
#ifdef _WIN32
        const auto valid=[](const std::filesystem::path& p,bool directory,bool allowMissing) {
            const DWORD attrs=GetFileAttributesW(p.wstring().c_str());
            if(attrs==INVALID_FILE_ATTRIBUTES) {
                const DWORD error=GetLastError();
                return allowMissing&&(error==ERROR_FILE_NOT_FOUND||error==ERROR_PATH_NOT_FOUND);
            }
            return !(attrs&FILE_ATTRIBUTE_REPARSE_POINT) &&
                ((attrs&FILE_ATTRIBUTE_DIRECTORY)!=0)==directory;
        };
        const auto privateRoot=root_/L".fsync_state";
        tracking_=GetFileAttributesW((privateRoot/L"latest_content_v1").c_str())!=INVALID_FILE_ATTRIBUTES;
        for(const auto& dir:{privateRoot/L"retention_history_v8620",privateRoot/L"latest_content_v1"}){
        if(!valid(privateRoot,true,false)||!valid(dir,true,true)||!valid(dir/L"runs",true,true))return false;
        for(const auto* name:{L"baseline.wal",L"manifest.bin",L"writer.lock",L"ACTIVE_V85"})
            if(!valid(dir/name,false,true))return false;
        }
#endif
        std::string ignored;
        return index_.Find(State(),L"__retention_history_health_probe__",ignored)&&ignored.empty();
    }
    bool Remember(const std::wstring& physical,const std::string& id) {
        const auto key=Key(root_.wstring(),physical,id);
        return !key.empty() && index_.Reserve(State(),key,id);
    }
    // Store exactly one current (length, SHA-256) value per physical generation.
    // The shared group commit journal coalesces concurrent updates. Unlike an
    // "ever seen" digest set, A -> B -> expiry -> A must restore A.
    bool Content(const std::wstring& physical,const std::string& id,std::string& value,bool record) {
        const auto key=Key(root_.wstring(),physical,id);
        if(key.empty())return false;
        return record?content_.Reserve(State(),key,value):content_.Find(State(),key,value);
    }
    bool Known(const std::wstring& physical,const std::string& id,bool& known) {
        known=false;std::string found;
        const auto key=Key(root_.wstring(),physical,id);
        if(key.empty()||!index_.Find(State(),key,found))return false;
        if(!found.empty()&&found!=id)return false;
        known=!found.empty();return true;
    }
private:
    std::filesystem::path State()const {return root_/L".fsync_state"/L"retention_history_v8620"/L"records";}
    std::filesystem::path root_;
    bool tracking_=false;
    ServerLsmBaselineIndex index_,content_;
};
// Reverse the exact NumberedFilePath suffix, never infer from arbitrary '(n)'.
inline bool NumberedSource(const std::wstring& physical,std::wstring& logical,uint32_t& number) {
    logical.clear();number=0;
    const auto slash=physical.find_last_of(L"\\/");
    const auto dot=physical.find_last_of(L'.');
    const auto end=(dot!=std::wstring::npos && (slash==std::wstring::npos||dot>slash+1))?dot:physical.size();
    if(end<4||physical[end-1]!=L')')return false;
    const auto open=physical.rfind(L" (",end-1);
    if(open==std::wstring::npos||(slash!=std::wstring::npos&&open<=slash)||open+3>=end)return false;
    unsigned n=0;
    for(size_t i=open+2;i<end-1;++i){const auto c=physical[i];if(c<L'0'||c>L'9')return false;
        n=n*10+unsigned(c-L'0');if(n>1000000)return false;}
    if(!n)return false;
    logical=physical.substr(0,open)+physical.substr(end);number=n;
    if(NumberedFilePath(logical,number)!=physical){logical.clear();number=0;return false;}
    return true;
}
}} // namespace
