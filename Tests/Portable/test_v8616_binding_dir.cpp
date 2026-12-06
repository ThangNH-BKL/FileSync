#include "../../Common/BindingDirectoryProbe.h"
#include <filesystem>
#include <system_error>
#include <cassert>
#include <iostream>
#include <cstdint>
int main() {
    using namespace fsyn::binding_directory_probe;
    assert(Classify(kInvalidAttributes,2)==State::Missing);
    assert(Classify(kInvalidAttributes,3)==State::Missing);
    assert(Classify(kInvalidAttributes,5)==State::Inaccessible);  // access denied
    assert(Classify(kInvalidAttributes,32)==State::Inaccessible); // sharing violation
    assert(Classify(kInvalidAttributes,123)==State::Inaccessible);// invalid name
    assert(Classify(kInvalidAttributes,0)==State::Inaccessible);  // unknown error
    assert(Classify(kDirectoryAttribute)==State::Directory);
    assert(Classify(kDirectoryAttribute|0x2u)==State::Directory); // hidden dir
    assert(Classify(kDirectoryAttribute|kReparseAttribute)==State::Unsafe);
    assert(Classify(kReparseAttribute)==State::Unsafe);
    assert(Classify(0x80u)==State::Unsafe); // regular file
    // Reproduce the failure mode: is_directory with ec on an absent path can
    // report no_such_file_or_directory, which is NOT an access-denied error.
    std::error_code ec;
    auto parent=std::filesystem::temp_directory_path()/"fsync_v8616_no_such_binding_root_573827";
    const auto missing=parent/"layout_v8614"/"192.168.0.97";
    assert(!std::filesystem::is_directory(missing,ec));
    if(ec) assert(ec==std::errc::no_such_file_or_directory);
    std::cout<<"PASS V8.6.16: first HostKey missing directory is allowed; denied, file and junction are rejected\n";
}
