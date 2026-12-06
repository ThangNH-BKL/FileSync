// Compile-only with WinApiStub: verifies the real binding header parses.
#include "../Common/ServerLayoutBinding.h"
void test_compile_only() {
    std::wstring physical,state;
    std::string error;
    auto line=fsyn::server_layout_binding::Serialize(L"192.168.0.97\\A",L"D:\\A");
    (void)line;
    (void)physical;(void)state;(void)error;
}
