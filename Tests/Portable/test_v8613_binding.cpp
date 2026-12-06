// Pure binding text encoding tests. Win32 kernel calls are declared through
// stub API but never invoked. Validated on GCC/Clang and sanitizers.
#include "../../Common/ServerLayoutBinding.h"
#include <cassert>
#include <iostream>
// The production implementation of these Unicode functions lives in Util.cpp.
// Use ASCII-only fixture paths here; no Windows code is called in this test.
namespace fsyn {
std::string WideToUtf8(const std::wstring& w) {
    std::string out;for(wchar_t c:w){ assert(c>=0 && c<128);out+=static_cast<char>(c); }return out;
}
std::wstring Utf8ToWide(const std::string& s) {
    std::wstring out;for(unsigned char c:s){ assert(c<128);out+=static_cast<wchar_t>(c); }return out;
}
}
int main() {
    using namespace fsyn::server_layout_binding;
    const std::wstring relative=L"192.168.0.97\\D\\Project_Codex\\x64\\Release";
    const std::wstring watch=L"D:\\Project_Codex\\x64\\Release";
    const auto bytes=Serialize(relative,watch);
    std::wstring outRel,outWatch;
    assert(Parse(bytes,outRel,outWatch));
    assert(outRel==relative && outWatch==watch);
    assert(!Parse(bytes.substr(0,bytes.size()-1),outRel,outWatch));
    assert(!Parse("BAD_LAYOUT\n"+bytes,outRel,outWatch));
    assert(!Parse(bytes+"CORRUPTED",outRel,outWatch));
    assert(!Parse("FSYN_LAYOUT_V2\n\n\n",outRel,outWatch));
    auto corrupted=bytes;
    corrupted[20]=corrupted[20]=='D'?'E':'D';
    assert(!Parse(corrupted,outRel,outWatch));
    assert(!Parse("FSYN_LAYOUT_V1\n"+bytes,outRel,outWatch));
    std::cout<<"PASS V8.6.14 CRC32 binding, reject old layout, corrupted and truncated records\n";
}
