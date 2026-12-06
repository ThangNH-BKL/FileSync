#pragma once
// HostKey->ClientPath historical view cache must be scoped to ServerRoot.
// Never use a cached path for an unrelated ServerRoot with the same IP/EXE key.
#include "InstanceIdentity.h"
#include <string>
namespace fsyn { namespace ui_host_root_scope {
inline std::wstring ProfileSection(const std::wstring& serverRoot) {
    const auto key=instance_identity::ClientKeyForDirectory(serverRoot);
    return L"HostRootsV8612_" + key.substr(key.size()-16);
}
}} // namespace fsyn::ui_host_root_scope
