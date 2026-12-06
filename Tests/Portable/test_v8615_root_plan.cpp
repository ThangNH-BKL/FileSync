#include "../../Common/ServerRootSuggestion.h"
#include "../../Common/ServerDataLayout.h"
#include <cassert>
#include <iostream>
#include <set>
using namespace fsyn;
int main() {
    using namespace server_root_suggestion;
    using Path=std::filesystem::path;
    // Test POSIX absolute paths; Windows-specific path behavior is covered
    // by Tests/test_v8615_serverroot.cpp in MSVC on the real filesystem.
    const auto a=Candidate(Path("/server/old_root/"));
    assert(a==Path("/server/old_root_V8615_Fresh"));
    assert(a.parent_path()==Path("/server"));
    assert(Candidate(Path("/")).empty());
    assert(Candidate(Path("/server/old_root"),2)==Path("/server/old_root_V8615_Fresh_2"));
    const std::set<Path> existing{Path("/server/old_root_V8615_Fresh")};
    const auto suggestion=FirstUnused(Path("/server/old_root/"),[&](const Path& path,bool& ok){
        ok=true;return existing.count(path)!=0;
    });
    assert(suggestion==Path("/server/old_root_V8615_Fresh_2"));
    assert(FirstUnused(Path("/server/old_root"),[](const Path&,bool& ok){ok=false;return false;}).empty());
    std::wstring data;
    assert(server_data_layout::DataRelative("192.168.0.97",L"D:\\Project\\Release",data));
    assert(data==L"192.168.0.97\\D\\Project\\Release");
    std::cout<<"PASS V8.6.15: sibling recovery not nested, no clobber, D/E/F data layout unchanged\n";
}
