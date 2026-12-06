#pragma once
// Live + persistent (UI serializes) administrative stop-list. The identity is
// the authenticated TCP peer IPv4 and stable source binding name.
// It MUST NOT be based on a claimed HELLO.ip, and never deletes server data.
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>
#include <algorithm>

namespace fsyn {
class HostKeyPolicy {
public:
    static bool Valid(const std::string& key) {
        const auto sep=key.find('\\');
        if (sep==std::string::npos || sep==0 || sep+1>=key.size() ||
            key.find('\\',sep+1)!=std::string::npos || key.size()>208) return false;
        const auto good=[](const std::string& part) {
            if (part.empty() || part.size()>100 || part=="." || part==".." ||
                part.back()=='.' || part.back()==' ') return false;
            for(unsigned char c:part)
                if (!((c>='0'&&c<='9')||(c>='A'&&c<='Z')||
                      (c>='a'&&c<='z')||c=='.'||c=='_'||c=='-')) return false;
            return true;
        };
        return good(key.substr(0,sep)) && good(key.substr(sep+1));
    }
    static std::string CanonicalKey(std::string key) {
        for(auto& c:key)if(c>='A'&&c<='Z')c=char(c-'A'+'a');
        return key;
    }
    bool SetPaused(const std::string& key,bool paused) {
        if(!Valid(key)) return false;
        std::lock_guard<std::mutex> lock(mu_);
        if(paused) paused_.insert(CanonicalKey(key)); else paused_.erase(CanonicalKey(key));
        return true;
    }
    bool IsPaused(const std::string& key) const {
        std::lock_guard<std::mutex> lock(mu_);
        return paused_.count(CanonicalKey(key))>0;
    }
    std::string Serialize() const {
        std::lock_guard<std::mutex> lock(mu_);
        std::vector<std::string> keys(paused_.begin(),paused_.end());
        std::sort(keys.begin(),keys.end());
        const char* hex="0123456789ABCDEF";
        std::string out;
        for(const auto& key:keys) {
            for(unsigned char c:key) {out+=hex[c>>4];out+=hex[c&15];}
            out+=';';
        }
        return out;
    }
    // Ignore corrupt legacy entries; never make an arbitrary path an identity.
    void Deserialize(const std::string& data) {
        std::unordered_set<std::string> parsed;
        size_t start=0;
        while(start<data.size() && parsed.size()<4096) {
            const auto end=data.find(';',start);
            const auto last=end==std::string::npos?data.size():end;
            const auto hex=data.substr(start,last-start);
            std::string key;
            if(hex.size()<=416 && hex.size()%2==0) {
                auto nibble=[](char c)->int {if(c>='0'&&c<='9')return c-'0';
                    if(c>='A'&&c<='F')return c-'A'+10;
                    if(c>='a'&&c<='f')return c-'a'+10;
                    return -1;
                };
                bool valid=true;
                for(size_t i=0;i<hex.size();i+=2) {
                    int a=nibble(hex[i]),b=nibble(hex[i+1]);
                    if(a<0||b<0) {valid=false;break;}
                    key.push_back(static_cast<char>((a<<4)|b));
                }
                if(valid && Valid(key)) parsed.insert(CanonicalKey(std::move(key)));
            }
            if(end==std::string::npos) break;
            start=end+1;
        }
        std::lock_guard<std::mutex> lock(mu_);
        paused_.swap(parsed);
    }
private:
    mutable std::mutex mu_;
    std::unordered_set<std::string> paused_;
};
} // namespace fsyn
