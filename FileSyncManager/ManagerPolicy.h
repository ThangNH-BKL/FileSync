#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <algorithm>
#include <cstdint>
#include "../Common/SourceRootGuard.h"

namespace filesync_manager {
using Text=std::wstring;
constexpr wchar_t marker[]=L".FileSyncIdentity";
constexpr wchar_t prefix[]=L"FileSyncClient_";
constexpr wchar_t managerName[]=L"FileSyncManager";
constexpr wchar_t version[]=L"FileSyncManagedPathV1";

inline bool Equal(const Text& a,const Text& b) {
    return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_EQUAL;
}
inline bool ValidId(const Text& id) {
    return id.size()==64 && id.find_first_not_of(L"0123456789ABCDEF")==Text::npos;
}
inline bool Below(const Text& path,const Text& root) {
    return path.size()>root.size() && path[root.size()]==L'\\' &&
           Equal(path.substr(0,root.size()),root);
}
inline bool Overlap(const Text& a,const Text& b) {
    return Equal(a,b)||Below(a,b)||Below(b,a);
}
inline bool Within(const Text& path,const Text& scope){return Equal(path,scope)||Below(path,scope);}
inline bool Missing(DWORD error) {
    return error==ERROR_FILE_NOT_FOUND || error==ERROR_PATH_NOT_FOUND;
}
inline bool IsInformational(const Text& note){
    return note.rfind(L"READY|",0)==0 || note.rfind(L"MOVED|",0)==0;
}
inline bool ShouldReport(const Text& note,bool changed){
    return !note.empty() && (changed || !IsInformational(note));
}
inline bool ShouldRestart(bool running,bool manualStop,bool disabled,bool wasRunning,
                          DWORD lastError,bool automatic) {
    if(manualStop || disabled)return false;
    // Recover a failed automatic launch only with prior running evidence.
    // A normal operator stop is never treated as a failed launch.
    return running || (automatic && wasRunning && Missing(lastError));
}
inline Text WorkerCommand(const Text& image,const Text& id) {
    return L"\""+image+L"\" --source-service "+id;
}
struct Problem {DWORD code;Text message;};
inline void Require(bool ok,const Text& message,DWORD code=ERROR_INVALID_DATA) {
    if(!ok)throw Problem{code,message};
}
inline void Check(DWORD error,const Text& message) {
    if(error!=ERROR_SUCCESS)throw Problem{error,message};
}
inline void Win(BOOL result,const wchar_t* message) {
    if(!result){DWORD e=GetLastError();throw Problem{e?e:ERROR_GEN_FAILURE,message};}
}
inline Text Fingerprint(const BY_HANDLE_FILE_INFORMATION& info) {
    return fsyn::source_retry::FolderId(info);
}
inline Text Select(const std::vector<Text>& found,const Text& supplied,const Text& scope) {
    Require(!found.empty(),L"No source marker in authorized scope",ERROR_PATH_NOT_FOUND);
    Require(found.size()==1,L"Duplicate source ID in authorized scope",ERROR_DUP_NAME);
    Require(Within(found[0],scope),L"Source outside authorized scope",ERROR_BAD_PATHNAME);
    Require(supplied.empty()||Equal(found[0],supplied),L"Marker does not match requested folder");
    return found[0];
}

// All persistent mutations are bracketed by a flushed journal. If a partial
// change fails, undo all fields before any other enrollment is permitted.
template<class T>
void Commit(T& transaction) {
    transaction.Prepare();
    try {
        transaction.Apply();
        transaction.Verify();
        transaction.Complete();
    } catch(...) {
        transaction.Rollback();
        throw;
    }
}
} // namespace filesync_manager
