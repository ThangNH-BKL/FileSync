#include "../../Common/ServerDataLayout.h"
#include <cassert>
#include <iostream>
using namespace fsyn::server_data_layout;
int main() {
    std::wstring path;
    assert(DataRelative("192.168.0.97",L"D:\\Project_Codex\\x64\\Release",path));
    assert(path==L"192.168.0.97\\D\\Project_Codex\\x64\\Release");
    assert(DataRelative("192.168.0.97",L"E:\\Model\\Data\\",path));
    assert(path==L"192.168.0.97\\E\\Model\\Data");
    assert(DataRelative("192.168.0.97",L"f:\\A\\B",path));
    assert(path==L"192.168.0.97\\F\\A\\B");
    assert(DataRelative("192.168.0.97",L"D:\\Project\\Project\\Release",path));
    assert(path==L"192.168.0.97\\D\\Project\\Project\\Release");
    assert(!DataRelative("192.168.0.97",L"D:\\",path));
    assert(!DataRelative("192.168.0.97",L"D:\\A\\..\\B",path));
    assert(!DataRelative("192.168.0.97",L"D:\\CON\\Data",path));
    assert(!DataRelative("192.168.0.97",L"D:\\A:stream",path));
    assert(!DataRelative("192.168.0.97",L"D:\\A\\\\B",path));
    assert(!DataRelative("192.168.0.97",L"\\\\Server\\Share",path));
    assert(!DataRelative("300.1.1.1",L"D:\\A",path));
    assert(Overlaps(L"192.168.0.97\\D\\Project",L"192.168.0.97\\D\\Project\\Release"));
    assert(!Overlaps(L"192.168.0.97\\D\\Project",L"192.168.0.97\\E\\Project"));
    assert(!Overlaps(L"192.168.0.97\\D\\Project",L"192.168.0.98\\D\\Project"));
    assert(!Overlaps(L"192.168.0.97\\D\\Project",L"192.168.0.97\\D\\Project2"));
    std::cout<<"PASS V8.6.14: D/E/F in physical root, exact directories, overlaps, invalid paths\n";
}
