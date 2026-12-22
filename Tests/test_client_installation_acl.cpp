#include "MiniTest.h"
#include "../FileClient/InstallationAcl.h"
#include <sddl.h>
#include <memory>

#pragma comment(lib, "Advapi32.lib")

namespace {
DWORD CheckAclSample(const wchar_t* sddl, DWORD rights) {
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    REQUIRE_TRUE(ConvertStringSecurityDescriptorToSecurityDescriptorW(
        sddl, SDDL_REVISION_1, &descriptor, nullptr));
    const std::unique_ptr<void, decltype(&LocalFree)> release(descriptor, LocalFree);
    BOOL present = FALSE, defaulted = FALSE;
    PACL acl = nullptr;
    REQUIRE_TRUE(GetSecurityDescriptorDacl(descriptor, &present, &acl, &defaulted) && present);
    const auto result = fsyn::installation_acl::Inspect(acl, rights, [](PSID sid) {
        return IsWellKnownSid(sid, WinBuiltinAdministratorsSid) || IsWellKnownSid(sid, WinLocalSystemSid);
    });
    EXPECT_EQ(result.error, DWORD(result.rights ? ERROR_ACCESS_DENIED : ERROR_SUCCESS));
    return result.rights;
}
}

TEST(client_installation_drive_permissions) {
    const DWORD root = fsyn::installation_acl::ParentRights(true);
    const DWORD parent = fsyn::installation_acl::ParentRights(false);
    EXPECT_EQ(CheckAclSample(L"D:(A;;0x1000a1;;;S-1-15-3-65536-1888954469-739942743-1668119174-2468466756-4239452838-1296943325-355587736-700089176)"
        L"(A;OICI;FA;;;BA)(A;OICI;FA;;;SY)(A;OICI;0x1200a9;;;BU)(A;OICIIO;0x1301bf;;;AU)(A;;0x4;;;AU)", root), 0u);
    EXPECT_EQ(CheckAclSample(L"D:(A;;SD;;;BU)", root), 0u);
    EXPECT_EQ(CheckAclSample(L"D:(A;;SD;;;BU)", parent), DWORD(DELETE));
    EXPECT_EQ(CheckAclSample(L"D:(A;;0x40;;;BU)", root), DWORD(FILE_DELETE_CHILD));
    EXPECT_EQ(CheckAclSample(L"D:(A;;FA;;;AU)", root), DWORD(WRITE_DAC | WRITE_OWNER | FILE_DELETE_CHILD));
    EXPECT_EQ(CheckAclSample(L"D:(A;;GA;;;WD)", parent), parent);
    EXPECT_EQ(CheckAclSample(L"D:(A;;GW;;;BU)", FILE_ADD_FILE), DWORD(FILE_ADD_FILE));
}

TEST(client_installation_deny_order_and_scope) {
    const DWORD root = fsyn::installation_acl::ParentRights(true);
    EXPECT_EQ(CheckAclSample(L"D:(D;;0x40;;;BU)(A;;0x40;;;BU)", root), 0u);
    EXPECT_EQ(CheckAclSample(L"D:(D;;0x40;;;BU)(A;;0x40040;;;BU)", root), DWORD(WRITE_DAC));
    EXPECT_EQ(CheckAclSample(L"D:(D;;0x40;;;AU)(A;;0x40;;;BU)", root), DWORD(FILE_DELETE_CHILD));
    EXPECT_EQ(CheckAclSample(L"D:(A;;0x40;;;BU)(D;;0x40;;;BU)", root), DWORD(FILE_DELETE_CHILD));
    EXPECT_EQ(CheckAclSample(L"D:(D;CIIO;0x40;;;BU)(A;;0x40;;;BU)", root), DWORD(FILE_DELETE_CHILD));
    const auto invalid = fsyn::installation_acl::Inspect(nullptr, root, [](PSID) { return false; });
    EXPECT_EQ(invalid.error, DWORD(ERROR_INVALID_ACL));
}
