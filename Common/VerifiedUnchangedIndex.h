#pragma once
// Expendable, isolated evidence cache; NEVER used as retention/deletion history.
#include "ServerLsmBaselineIndex.h"
#include <atomic>
namespace fsyn { namespace fast_unchanged {
class VerifiedIndex {
public:
    explicit VerifiedIndex(std::filesystem::path root):root_(std::move(root)),
        index_(root_,ServerLsmBaselineIndex::Namespace::VerifiedIndex){}
    bool Ready(){
#ifdef _WIN32
        const auto valid=[](const std::filesystem::path& p,bool dir,bool missing){
            const DWORD a=GetFileAttributesW(p.wstring().c_str());
            if(a==INVALID_FILE_ATTRIBUTES){const DWORD e=GetLastError();return missing&&(e==ERROR_FILE_NOT_FOUND||e==ERROR_PATH_NOT_FOUND);}
            return !(a&FILE_ATTRIBUTE_REPARSE_POINT)&&((a&FILE_ATTRIBUTE_DIRECTORY)!=0)==dir;
        };
        const auto d=root_/L".fsync_state"/L"verified_index_v8624";
        if(!valid(root_/L".fsync_state",true,false)||!valid(d,true,true)||!valid(d/L"runs",true,true))return false;
        for(const auto* n:{L"baseline.wal",L"manifest.bin",L"writer.lock",L"ACTIVE_V85"})if(!valid(d/n,false,true))return false;
#endif
        std::string ignored;return index_.Find(State(),L"__verified_health_probe__",ignored)&&ignored.empty();
    }
    bool Known(const std::wstring& key,const std::string& id){
        if(disabled_.load()||key.empty())return false;
        std::string found;if(!index_.Find(State(),key,found)){disabled_.store(true);return false;}
        return found==id;
    }
    bool RememberBatch(const std::vector<std::pair<std::wstring,std::string>>& items){
        if(disabled_.load())return false;
        if(items.empty())return true;
        if(!index_.ReserveVerifiedBatch(State(),items)){disabled_.store(true);return false;}
        return true;
    }
private:
    std::filesystem::path State()const{return root_/L".fsync_state"/L"verified_index_v8624"/L"records";}
    std::filesystem::path root_;
    ServerLsmBaselineIndex index_;
    std::atomic<bool> disabled_{false};
};
}} // namespace
