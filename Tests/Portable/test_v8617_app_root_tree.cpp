#include "../../Common/ExecutableRootPolicy.h"
#include "../../Common/UiMirroredTreeMapping.h"
#include <cassert>
#include <iostream>
#include <vector>
int main() {
    using namespace fsyn;
    assert(executable_root_policy::SameDirectory(L"D:\\Apps\\FileServer\\",L"d:/apps/fileserver"));
    assert(!executable_root_policy::SameDirectory(L"D:\\Apps\\FileServer",L"D:\\Apps\\Other"));
    assert(executable_root_policy::LooksLikeIpv4DataFolder(L"192.168.0.97"));
    assert(executable_root_policy::LooksLikeIpv4DataFolder(L"10.0.0.1"));
    for(auto s:{L"Release",L"FileServer.exe",L"256.1.1.1",L"192.168.1",L".fsync_state",L"192.168.0.97.log"})
        assert(!executable_root_policy::LooksLikeIpv4DataFolder(s));
    const auto route=ui_mirrored_tree::Make("192.168.0.97",L"d:\\Project_Codex\\x64\\Release",
                                              L"192.168.0.97\\D\\Project_Codex\\x64\\Release");
    assert((route.display==std::vector<std::wstring>{L"192.168.0.97",L"D:",L"Project_Codex",L"x64",L"Release"}));
    assert((route.storage==std::vector<std::wstring>{L"192.168.0.97",L"192.168.0.97\\D",
         L"192.168.0.97\\D\\Project_Codex",L"192.168.0.97\\D\\Project_Codex\\x64",
         L"192.168.0.97\\D\\Project_Codex\\x64\\Release"}));
    assert(ui_mirrored_tree::Make("192.168.0.97",L"D:\\Project_Codex",
                L"192.168.0.97\\Release").storage.empty());
    assert(ui_mirrored_tree::Make("192.168.0.97",L"\\\\host\\share",
                L"192.168.0.97\\D\\Project_Codex").storage.empty());
    auto e=ui_mirrored_tree::Make("192.168.0.97",L"e:\\NewModel\\CAMERA",
                                  L"192.168.0.97\\E\\NewModel\\CAMERA");
    assert(e.storage[1]==L"192.168.0.97\\E");
    assert(e.storage[2]==L"192.168.0.97\\E\\NewModel");
    std::cout<<"PASS V8.6.17: executable-root scope, old IP data guard, every Tree node physical D/E mapping\n";
}
