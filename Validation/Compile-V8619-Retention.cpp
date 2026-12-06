// Compile only with stub declarations. No Win32 runtime behavior is simulated.
#include "../Common/ServerRetention.h"
void compile_retention(const std::wstring& root, const std::atomic<bool>& stop) {
    fsyn::retention::Sweeper s(root,stop,nullptr); (void)s.Run();
}
