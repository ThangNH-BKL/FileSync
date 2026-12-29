#pragma once
#include "ManagerPolicy.h"
#include "../Common/ExeCopyWin.h"
#include <filesystem>
namespace filesync_manager {
// A hint handle to the volume's root is enough. No raw volume access,
// drive enumeration or backup privilege is needed.
inline std::wstring LocateDirectory(const Text& registered,const Text& fingerprint,const Text& source={}){
    Require(fingerprint.size()==40 && fingerprint.find_first_not_of(L"0123456789ABCDEF")==Text::npos,
        L"Invalid NTFS identity",ERROR_INVALID_DATA);
    const auto drive=std::filesystem::path(registered).root_path().wstring();
    Require(drive.size()==3 && drive[1]==L':' && drive[2]==L'\\' &&
        GetDriveTypeW(drive.c_str())==DRIVE_FIXED,L"Original volume is not available",ERROR_NOT_READY);
    DWORD serial=0;
    wchar_t fsType[32]{};
    Win(GetVolumeInformationW(drive.c_str(),nullptr,0,&serial,nullptr,nullptr,fsType,32),L"Cannot inspect source volume");
    Require(Equal(fsType,L"NTFS") && serial==wcstoul(fingerprint.substr(0,8).c_str(),nullptr,16),
        L"Original NTFS volume is not mounted at this drive",ERROR_WRONG_DISK);
    constexpr auto share=FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE;
    constexpr auto flags=FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT;
    fsyn::exe_copy::Handle root(CreateFileW(drive.c_str(),FILE_READ_ATTRIBUTES,share,nullptr,OPEN_EXISTING,flags,nullptr));
    Win(bool(root),L"Cannot open volume hint");
    FILE_ID_DESCRIPTOR id{};
    id.dwSize=sizeof(id);
    id.Type=FileIdType;
    id.FileId.QuadPart=static_cast<LONGLONG>(_wcstoui64(fingerprint.substr(8,16).c_str(),nullptr,16));
    Require(id.FileId.QuadPart!=0,L"Empty NTFS file index");
    fsyn::exe_copy::Handle h(OpenFileById(root.h,&id,FILE_READ_ATTRIBUTES,share,nullptr,flags));
    Win(bool(h),L"Cannot locate original NTFS directory");
    wchar_t path[1024]{};
    const DWORD n=GetFinalPathNameByHandleW(h.h,path,1024,FILE_NAME_NORMALIZED|VOLUME_NAME_DOS);
    Require(n>7 && n<1024 && wcsncmp(path,L"\\\\?\\",4)==0 && Equal(Text(path+4,3),drive),
        L"Unexpected volume or path for NTFS directory",ERROR_BAD_PATHNAME);
    const Text result=path+4;
    Require(fsyn::exe_copy::NormalizeRoot(result)==result,L"Unusable final NTFS path",ERROR_BAD_PATHNAME);
    Check(fsyn::source_retry::CheckHandle(h.h,fingerprint,result,std::string(source.begin(),source.end())),
          L"The NTFS directory identity changed");
    return result;
}
}
