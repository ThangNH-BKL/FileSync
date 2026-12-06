#include "../../FileClient/ClientServerIpPolicy.h"
#include <cassert>
#include <iostream>
int main() {
    using fsyn::client_server_ip::Resolve;
    const std::wstring target=L"107.107.179.162";
    assert(Resolve(L"")==target);
    assert(Resolve(L" \t\r\n")==target);
    assert(Resolve(L"127.0.0.1")==target);
    assert(Resolve(L" 127.0.0.1\t")==target);
    assert(Resolve(target)==target);
    assert(Resolve(L" 107.107.179.162 ")==target);
    assert(Resolve(L"192.168.0.97")==L"192.168.0.97");
    assert(Resolve(L" 10.2.3.4 ")==L"10.2.3.4");
    assert(Resolve(L"127.0.0.2")==L"127.0.0.2");
    assert(Resolve(Resolve(L"127.0.0.1"))==target);
    std::wcout << L"PASS 10 default, migration, whitespace, custom IP and idempotence checks\n";
}
