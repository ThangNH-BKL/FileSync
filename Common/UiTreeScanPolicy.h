#pragma once
// Pure projection rule for the MFC TreeView. An IP node has a physical
// ServerRoot\IP path (used for double-click), but must NOT enumerate that
// directory: the real HostKey folders would appear beside the virtual D:.
namespace fsyn { namespace ui_tree_scan {
inline bool ShouldEnumerate(bool clientsRoot,bool ipNode,bool mappedPhysicalFolder) {
    return !clientsRoot && !ipNode && mappedPhysicalFolder;
}
}} // namespace fsyn::ui_tree_scan
