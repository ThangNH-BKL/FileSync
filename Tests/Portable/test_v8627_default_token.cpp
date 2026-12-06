#include "../../Common/DefaultTokenPolicy.h"
#include "../../FileClient/ClientServerIpPolicy.h"
#include <cassert>
#include <iostream>

int main() {
    using fsyn::default_token::Resolve;
    const std::wstring expected=L"ThangNH";
    assert(Resolve(L"")==expected);
    assert(Resolve(L" \t\r\n\v\f")==expected);
    assert(Resolve(L"secret")==expected);
    assert(Resolve(expected)==expected);
    assert(Resolve(L"custom-token")==L"custom-token");
    assert(Resolve(L"Secret")==L"Secret");
    assert(Resolve(L" secret ")==L" secret ");
    assert(Resolve(L" ThangNH ")==L" ThangNH ");
    assert(Resolve(L"thangnh")==L"thangnh");
    assert(Resolve(Resolve(L"secret"))==expected);
    assert(Resolve(std::wstring(256,L'x'))==std::wstring(256,L'x'));
    assert(fsyn::client_server_ip::Resolve(L"127.0.0.1")==L"107.107.179.162");
    std::cout << "PASS 12 token/default IP policy checks\n";
}
