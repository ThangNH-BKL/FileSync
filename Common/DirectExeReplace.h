#pragma once
#include "ExeCopyWin.h"
#include <aclapi.h>
#pragma comment(lib, "Advapi32.lib")

namespace fsyn::exe_copy {
enum class ExeDestination { ProtectedInstallation, ClientFolder };
inline bool ReadAt(HANDLE file,uint64_t offset,void* data,DWORD size) {
    LARGE_INTEGER where{};where.QuadPart=static_cast<LONGLONG>(offset);
    if(!SetFilePointerEx(file,where,nullptr,FILE_BEGIN))return false;
    DWORD total=0;
    while(total<size) {
        DWORD read=0;
        if(!ReadFile(file,static_cast<BYTE*>(data)+total,size-total,&read,nullptr)||!read)return false;
        total+=read;
    }
    return true;
}
inline bool BasicExe(HANDLE file,uint64_t bytes) {
    if(bytes<sizeof(IMAGE_DOS_HEADER)||bytes>MaxExeBytes)return false;
    IMAGE_DOS_HEADER dos{};
    if(!ReadAt(file,0,&dos,sizeof(dos))||dos.e_magic!=IMAGE_DOS_SIGNATURE||
       dos.e_lfanew<static_cast<LONG>(sizeof(dos)))return false;
    const uint64_t offset=static_cast<uint64_t>(dos.e_lfanew);
    if(offset>bytes||sizeof(IMAGE_NT_HEADERS64)>bytes-offset)return false;
    IMAGE_NT_HEADERS64 nt{};
    if(!ReadAt(file,offset,&nt,sizeof(nt))||nt.Signature!=IMAGE_NT_SIGNATURE||
       nt.FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64||
       nt.OptionalHeader.Magic!=IMAGE_NT_OPTIONAL_HDR64_MAGIC||
       nt.FileHeader.SizeOfOptionalHeader!=sizeof(IMAGE_OPTIONAL_HEADER64)||
       !(nt.FileHeader.Characteristics&IMAGE_FILE_EXECUTABLE_IMAGE)||
       (nt.FileHeader.Characteristics&IMAGE_FILE_DLL)||
       !nt.FileHeader.NumberOfSections||nt.FileHeader.NumberOfSections>96)return false;
    const uint64_t sections=offset+sizeof(DWORD)+sizeof(IMAGE_FILE_HEADER)+nt.FileHeader.SizeOfOptionalHeader;
    const uint64_t sectionBytes=static_cast<uint64_t>(nt.FileHeader.NumberOfSections)*sizeof(IMAGE_SECTION_HEADER);
    if(sections>bytes||sectionBytes>bytes-sections||
       sections+sectionBytes>nt.OptionalHeader.SizeOfHeaders||nt.OptionalHeader.SizeOfHeaders>bytes)return false;
    for(WORD i=0;i<nt.FileHeader.NumberOfSections;++i) {
        IMAGE_SECTION_HEADER section{};
        if(!ReadAt(file,sections+static_cast<uint64_t>(i)*sizeof(section),&section,sizeof(section)))return false;
        if(section.SizeOfRawData) {
            const uint64_t start=section.PointerToRawData,length=section.SizeOfRawData;
            if(start<nt.OptionalHeader.SizeOfHeaders||start>bytes||length>bytes-start)return false;
        }
    }
    return true;
}

inline DWORD ValidateFileClientImage(HANDLE file) {
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file, &length)) return GetLastError();
    return length.QuadPart > 0 && BasicExe(file, static_cast<uint64_t>(length.QuadPart))
        ? ERROR_SUCCESS : ERROR_BAD_EXE_FORMAT;
}

template<class BeforeReplace>
DWORD ReplaceInstalledFile(HANDLE source, const Digest& expected, const std::wstring& destination,
                           BeforeReplace beforeReplace, std::wstring& retainedBackup,
                           ExeDestination kind = ExeDestination::ProtectedInstallation) {
    retainedBackup.clear();
    {
        auto installed = OpenRead(destination, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
        if (!installed) {
            const auto error = GetLastError();
            return error ? error : ERROR_INVALID_DATA;
        }
    }
    Id id{};
    if (!Random(id)) return ERROR_GEN_FAILURE;
    const auto base = destination + L"." + Hex(id.data(), id.size());
    const auto stage = base + L".tmp";
    auto copy = CreateNew(stage);
    if (!copy) return GetLastError();
    struct Cleanup {
        Handle& file;
        const std::wstring& path;
        ~Cleanup() { file.reset(); DeleteFileW(path.c_str()); }
    } cleanup{copy, stage};
    Digest stagedHash{};
    if (!CopyHandle(source, copy.h) || !Hash(copy.h, stagedHash) || stagedHash != expected)
        return ERROR_CRC;
    copy.reset();

    if (kind == ExeDestination::ProtectedInstallation) {
        BYTE owner[SECURITY_MAX_SID_SIZE]{};
        DWORD bytes = sizeof(owner);
        if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, owner, &bytes)) return GetLastError();
        auto stagePath = stage;
        const auto protection = SetNamedSecurityInfoW(stagePath.data(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION,
                                                      owner, nullptr, nullptr, nullptr);
        if (protection) return protection;
    }
    if (const auto error = beforeReplace()) return error;

    const auto backup = base + L".bak";
    if (ReplaceFileW(destination.c_str(), stage.c_str(), backup.c_str(), 0, nullptr, nullptr)) {
        if (!DeleteFileW(backup.c_str())) retainedBackup = backup;
        return ERROR_SUCCESS;
    }

    const auto error = GetLastError();
    if (PlainPath(backup, false)) {
        if (GetFileAttributesW(destination.c_str()) == INVALID_FILE_ATTRIBUTES &&
            MoveFileExW(backup.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH)) return error;
        retainedBackup = backup;
    }
    return error;
}
}
