#pragma once
#include <windows.h>
#include <vector>

namespace fsyn::installation_acl {

inline DWORD ParentRights(bool driveRoot) {
    // The volume root has no parent directory entry to remove. It can
    // still grant the ability to remove Program Files or change the DACL.
    return WRITE_DAC | WRITE_OWNER | FILE_DELETE_CHILD | (driveRoot ? 0 : DELETE);
}

struct Decision {
    DWORD error;
    PSID sid = nullptr; // borrowed from the DACL
    DWORD rights = 0;
};

template<class IsTrusted>
Decision Inspect(PACL acl, DWORD changeRights, IsTrusted trusted) {
    if (!acl || !IsValidAcl(acl)) return {ERROR_INVALID_ACL};
    GENERIC_MAPPING mapping{FILE_GENERIC_READ, FILE_GENERIC_WRITE, FILE_GENERIC_EXECUTE, FILE_ALL_ACCESS};
    struct Denial { PSID sid; DWORD rights; };
    std::vector<Denial> denied;
    for (DWORD i = 0; i < acl->AceCount; ++i) {
        void* item = nullptr;
        if (!GetAce(acl, i, &item)) return {GetLastError()};
        const auto& header = *static_cast<ACE_HEADER*>(item);
        if (header.AceFlags & INHERIT_ONLY_ACE) continue;
        if (header.AceType == ACCESS_ALLOWED_CALLBACK_ACE_TYPE ||
            header.AceType == ACCESS_ALLOWED_CALLBACK_OBJECT_ACE_TYPE ||
            header.AceType == ACCESS_ALLOWED_OBJECT_ACE_TYPE)
            return {ERROR_ACCESS_DENIED};
        if (header.AceType != ACCESS_ALLOWED_ACE_TYPE && header.AceType != ACCESS_DENIED_ACE_TYPE)
            continue;

        // Both ordinary ALLOW and DENY entries have the same mask and SID offsets.
        auto entry = static_cast<ACCESS_ALLOWED_ACE*>(item);
        PSID sid = &entry->SidStart;
        DWORD access = entry->Mask;
        MapGenericMask(&access, &mapping);
        access &= changeRights;
        if (!access || trusted(sid)) continue;
        if (header.AceType == ACCESS_DENIED_ACE_TYPE) {
            denied.push_back({sid, access});
            continue;
        }
        // Only an earlier, unconditional deny for the identical SID is
        // conclusive. Do not infer group membership or reorder entries.
        for (const auto& prior : denied) {
            if (EqualSid(sid, prior.sid)) access &= ~prior.rights;
        }
        if (access) return {ERROR_ACCESS_DENIED, sid, access};
    }
    return {ERROR_SUCCESS};
}
}
