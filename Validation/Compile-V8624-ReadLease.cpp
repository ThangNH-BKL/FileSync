#include "../Common/FastUnchangedFile.h"
// Compile-only probe; no implementations of Win32 or BCrypt are linked.
void ValidateReadLease(const std::wstring& path,std::atomic<bool>& stop){
    fsyn::fast_unchanged::ReadLease source;
    if(source.Open(path,true)){
        auto hash=source.Hash(stop,std::chrono::steady_clock::now()+std::chrono::seconds(1));
        std::string token;
        if(source.Token(token)) (void)fsyn::fast_unchanged::EvidenceKey(path,source.Identity(),token,hash);
    }
}
