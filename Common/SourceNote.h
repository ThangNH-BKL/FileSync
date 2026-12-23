#pragma once
#include <cstdint>
#include <string>

namespace fsyn {
// Diagnostic only. The server provides hostKey, peer address and receive time.
struct SourceNote {
    std::string hostKey,ip,watchRoot,code,detail,action,sourceId;
    uint64_t when=0;
    uint32_t error=0,attempts=0;
    bool confirmedInventory=false; // Set only by the server after DONE. Never decoded from the wire.
};
}
