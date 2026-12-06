#include "../../Common/InstanceIdentity.h"
#include "../../Common/UiTreeScanPolicy.h"
#include "../../Common/UiHostRootScope.h"
#include "../../Common/UiClientTree.h"
#include <cassert>
#include <iostream>
#include <vector>
#include <string>

int main() {
  using namespace fsyn;
  using namespace instance_identity;
  assert(ServerKey()==L"FileSync_Server_Single_Instance_v1");
  assert(ui_host_root_scope::ProfileSection(L"D:\\FileSyncRoot") ==
         ui_host_root_scope::ProfileSection(L"d:/FILESYNCROOT/"));
  assert(ui_host_root_scope::ProfileSection(L"D:\\FileSyncRoot") !=
         ui_host_root_scope::ProfileSection(L"E:\\FileSyncRoot"));
  assert(NormalizeDirectory(L"D:/Client/Release/")==L"d:\\client\\release");
  assert(NormalizeDirectory(L"D:\\")==L"d:\\");
  assert(ClientKeyForDirectory(L"D:\\Client\\Release") ==
         ClientKeyForDirectory(L"d:/CLIENT/release/"));
  assert(ClientKeyForDirectory(L"D:\\Client\\Release") !=
         ClientKeyForDirectory(L"D:\\Client\\Other"));
  assert(ClientKeyForDirectory(L"D:\\Client\\Release").size()>22);
  assert(MigrateLegacyClientPort(L"9000"));
  assert(MigrateLegacyClientPort(L""));
  assert(!MigrateLegacyClientPort(L"9797"));
  assert(!MigrateLegacyClientPort(L"9001"));
  assert(!MigrateLegacyClientPort(L"18000"));
  // IP is a virtual display folder, even though it maps to ServerRoot/IP
  // for Explorer double-click. It may not enumerate its *physical* children.
  assert(!ui_tree_scan::ShouldEnumerate(true,false,false));
  assert(!ui_tree_scan::ShouldEnumerate(false,true,true));
  assert(!ui_tree_scan::ShouldEnumerate(false,false,false));
  assert(ui_tree_scan::ShouldEnumerate(false,false,true));
  // IP -> drive -> watch directory is the only correct visual projection.
  const auto view=ui_client_tree::RootSegments("192.168.0.97",
       L"D:\\.5.WGO5_T_OIS_EVT1.1_Mini_261027\\x64\\Release");
  assert((view == std::vector<std::wstring>{L"192.168.0.97",L"D:",
       L".5.WGO5_T_OIS_EVT1.1_Mini_261027",L"x64",L"Release"}));
  // Clicking root/IP must retain physical folder mapping independently.
  std::wstring storage;
  std::vector<std::wstring> tail;
  assert(ui_client_tree::SplitStoragePath(L"192.168.0.97\\Release\\Setting\\main.xml",storage,tail));
  assert(storage==L"192.168.0.97\\Release");
  std::cout<<"PASS V8.6.12: client 9797 migration, instance identity, virtual IP tree policy\n";
}
