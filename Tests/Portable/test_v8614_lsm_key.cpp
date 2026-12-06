#include "../../Common/LsmClientKey.h"
#include <cassert>
#include <iostream>
#include <filesystem>
using namespace fsyn::lsm_client_key;
int main() {
    const std::filesystem::path root="/serverroot";
    const auto a=Build(root,"/serverroot/.fsync_state/192.168.0.97/D/Project/x64/Release",L"Data/A.xml");
    const auto b=Build(root,"/serverroot/.fsync_state/192.168.0.97/E/Project/x64/Release",L"Data/A.xml");
    const auto c=Build(root,"/serverroot/.fsync_state/192.168.0.98/D/Project/x64/Release",L"Data/A.xml");
    const auto d=Build(root,"/serverroot/.fsync_state/192.168.0.97/D/NewModel/x64/Release",L"Data/A.xml");
    assert(a==L"192.168.0.97/D/Project/x64/Release/Data/A.xml");
    assert(b==L"192.168.0.97/E/Project/x64/Release/Data/A.xml");
    assert(!a.empty() && a!=b && a!=c && a!=d);
    assert(Build(root,"/serverroot/.fsync_state/192.168.0.97/D/Project",L"Data/A.xml") !=
           Build(root,"/serverroot/.fsync_state/192.168.0.97/D/Project/Release",L"Data/A.xml"));
    assert(Build(root,"/otherroot/.fsync_state/192.168.0.97/D/Project",L"file").empty());
    assert(Build(root,"/serverroot/.fsync_state/192.168.0.97/D/Project",L"").empty());
    std::cout<<"PASS V8.6.14 global LSM WAL keys retain full IP/Drive/Path hierarchy\n";
}
