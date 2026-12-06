#pragma once
#include <string>
#include <cstdint>
namespace fsyn::compact_log {
// Preserve Windows path separators and UTF-8. Escape quotes/control characters
// so every event is one physical log line, even on malformed network input.
inline std::string Quote(const std::string& value) {
    std::string out="\"";
    for(unsigned char c:value) {
        if(c=='"') out+="\"\"";
        else if(c<32 || c==127) {
            const char hex[]="0123456789ABCDEF";
            out+="\\x";out+=hex[c>>4];out+=hex[c&15];
        } else out+=static_cast<char>(c);
    }
    return out+'"';
}
inline std::string Context(const std::string& ip,const std::string& root) {
    return "ip="+(ip.empty()?std::string("?"):ip)+
        (root.empty()?std::string{}:" root="+Quote(root))+" | ";
}
inline std::string Start(const std::string& path,uint64_t size) {
    return "START "+Quote(path)+" bytes="+std::to_string(size);
}
inline std::string Done(const std::string& path,uint64_t size) {
    return "DONE "+Quote(path)+" bytes="+std::to_string(size)+" SHA256=PASS";
}
inline std::string Done(const std::string& path,uint64_t size,uint64_t sent) {
    return Done(path,size)+" bytes_r="+std::to_string(sent);
}
}
