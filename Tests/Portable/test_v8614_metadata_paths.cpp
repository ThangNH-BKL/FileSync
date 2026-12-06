#include "../../Common/MetadataPathPolicy.h"
#include <cassert>
#include <iostream>
using namespace fsyn::metadata_path_policy;
int main() {
    std::wstring relative;
    assert(RelativeSourceState(L".fsync_state\\192.168.0.97\\D\\Project_Codex\\x64\\Release",true,relative));
    assert(relative==L"192.168.0.97\\D\\Project_Codex\\x64\\Release");
    assert((L".fsync_state\\"+relative)==L".fsync_state\\192.168.0.97\\D\\Project_Codex\\x64\\Release");
    assert(RelativeSourceState(L"192.168.0.97\\Release",false,relative));
    assert(relative==L"192.168.0.97\\Release");
    assert(!RelativeSourceState(L".fsync_state\\",true,relative));
    assert(!RelativeSourceState(L".fsync_state\\IP\\D\\..\\Other",true,relative));
    assert(!RelativeSourceState(L"IP\\D\\A\\",true,relative));
    assert(!RelativeSourceState(L"IP\\D\\\\A",true,relative));
    std::cout << "PASS V8.6.14 no duplicate .fsync_state, correct drive+path and legacy paths\n";
}
