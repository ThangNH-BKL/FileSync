// Compile-only check (real header, stub API declarations) for the Windows
// handshake code. Does not test Windows kernel object behavior.
#include "../Common/WinSingleInstance.h"
void exercise() {
  auto& s=fsyn::win_instance::ServerGuard();
  auto& c=fsyn::win_instance::ClientGuard();
  (void)&s;(void)&c;
  fsyn::win_instance::ExecutableDirectory();
  fsyn::win_instance::ArmExitWatchdog();
}
