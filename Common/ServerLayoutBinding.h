#pragma once
// V8.6.14 — durable, immutable HostKey binding for NEW ServerRoots.
// Data:     ServerRoot/IP/D/ClientPath[/relative file]
// Metadata: ServerRoot/.fsync_state/IP/D/ClientPath/{baseline_v7,versions,journals}
// Registry: same V8614 directory; existing names preserved; new src_SHA256.binding.
// Old V8.6.13 roots are rejected. No automatic migration or metadata reset.
#include "ServerDataLayout.h"
#include "ExecutableRootPolicy.h"
#include "BindingDirectoryProbe.h"
#include <windows.h>
#include "Util.h"
#include "FileIo.h"
#include "Crypto.h"
#include "SourceHostIdentity.h"
#include <filesystem>
#include <string>
#include <mutex>
#include <vector>
#include <cstdint>

namespace fsyn { namespace server_layout_binding {
namespace detail {
inline constexpr const char* kActive = "FSYN_LAYOUT_V2_ACTIVE\n";
inline std::string CrcHex(const std::string& content) {
    uint32_t crc=0xffffffffu;
    for(unsigned char c:content) {
        crc ^= c;
        for(unsigned i=0;i<8;++i) crc=(crc>>1)^(0xedb88320u & (0u-(crc&1u)));
    }
    crc=~crc;
    const char chars[]="0123456789ABCDEF";
    std::string result(8,'0');
    for(int i=7;i>=0;--i) {result[static_cast<size_t>(i)]=chars[crc&15u];crc>>=4;}
    return result;
}
inline bool ReadBytes(const std::wstring& file,std::string& out,size_t maxBytes=4096) {
    FileIo f;
    if(!f.OpenForRead(file))return false;
    const auto size=f.Size();
    if(size==0 || size>maxBytes)return false;
    std::vector<char> bytes(static_cast<size_t>(size));
    if(f.ReadAt(0,bytes.data(),static_cast<DWORD>(bytes.size()))!=bytes.size() || f.Size()!=size)return false;
    out.assign(bytes.begin(),bytes.end());return true;
}
inline bool DurableCreate(const std::wstring& file,const std::string& data) {
    if(!FileIo::EnsureParentDir(file))return false;
    HANDLE h=CreateFileW(file.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
                         FILE_ATTRIBUTE_NORMAL,nullptr);
    if(h==INVALID_HANDLE_VALUE)return false;
    DWORD written=0;
    const bool ok=WriteFile(h,data.data(),static_cast<DWORD>(data.size()),&written,nullptr)!=FALSE &&
                  written==data.size() && FlushFileBuffers(h)!=FALSE;
    if(!CloseHandle(h))return false;
    // Never erase a partial file. Next startup must fail closed.
    return ok;
}
// An inspection must not write any file. Before a Server listens on TCP,
// classify its selected root and report a *specific* actionable error.
// A legacy/unknown root is never auto-adopted or overwritten.
enum class RootState { Active, Empty, Missing, Legacy, Invalid };
inline RootState InspectRoot(const std::wstring& root,std::string& error) {
    error.clear();
    std::filesystem::path base(root);
    while(base.filename().empty() && base.has_parent_path() &&
          base!=base.root_path()) base=base.parent_path();
    // Keep legitimate Windows paths ending in a backslash. Reject traversal,
    // drive root, and relative paths, but never reject D:\Folder\ solely
    // because lexically_normal() treats its final separator differently.
    if(root.empty() || !base.is_absolute() || base == base.root_path()) {
        error="UNSAFE_SERVERROOT: select a normal absolute folder, not a drive root";
        return RootState::Invalid;
    }
    for(const auto& part:base) {
        if(part==L".." || part==L".") {
            error="UNSAFE_SERVERROOT: dot-segments in configured path";
            return RootState::Invalid;
        }
    }
    // A path through a junction/reparse point can resolve outside the chosen
    // physical volume. Check all EXISTING ancestors, not only the last parent.
    // This is especially important when the final ServerRoot doesn't exist yet.
    for(auto ancestor=base; !ancestor.empty(); ) {
        const DWORD parentAttrs=GetFileAttributesW(ancestor.wstring().c_str());
        if(parentAttrs!=INVALID_FILE_ATTRIBUTES &&
           (parentAttrs&FILE_ATTRIBUTE_REPARSE_POINT)) {
            error="UNSAFE_SERVERROOT: ancestor is a reparse point or junction";
            return RootState::Invalid;
        }
        const auto next=ancestor.parent_path();
        if(next.empty() || next==ancestor) break;
        ancestor=next;
    }
    const auto privateDir=base/L".fsync_state";
    const auto marker=privateDir/L"layout_v8614"/L"ACTIVE_V8614";
    const DWORD attrs=GetFileAttributesW(base.wstring().c_str());
    if(attrs==INVALID_FILE_ATTRIBUTES) {
        const DWORD code=GetLastError();
        if(code!=ERROR_FILE_NOT_FOUND && code!=ERROR_PATH_NOT_FOUND) {
            error="SERVERROOT_ACCESS_DENIED_OR_UNREADABLE: Win32="+std::to_string(code);
            return RootState::Invalid;
        }
        const auto parent=base.parent_path();
        const DWORD parentAttrs=GetFileAttributesW(parent.wstring().c_str());
        if(parentAttrs==INVALID_FILE_ATTRIBUTES || !(parentAttrs&FILE_ATTRIBUTE_DIRECTORY) ||
           (parentAttrs&FILE_ATTRIBUTE_REPARSE_POINT)) {
            error="SERVERROOT_PARENT_MISSING_OR_UNSAFE: create/select a valid parent folder";
            return RootState::Invalid;
        }
        return RootState::Missing;
    }
    if(!(attrs&FILE_ATTRIBUTE_DIRECTORY) || (attrs&FILE_ATTRIBUTE_REPARSE_POINT)) {
        error="SERVERROOT_NOT_A_REAL_DIRECTORY: reparse points/files are disallowed";
        return RootState::Invalid;
    }
    std::error_code ec;
    if(std::filesystem::exists(privateDir/L"layout_v8613",ec) || ec) {
        error="LEGACY_V8613_LAYOUT: old Data/Metadata; use a separate fresh ServerRoot";
        return RootState::Legacy;
    }
    ec.clear();
    const bool markerExists=std::filesystem::exists(marker,ec);
    if(ec) {error="CANNOT_INSPECT_V8614_MARKER";return RootState::Invalid;}
    if(markerExists) {
        std::string text;
        if(!ReadBytes(marker.wstring(),text) || text!=kActive) {
            error="MARKER_CORRUPT: do not erase metadata; restore from backup";
            return RootState::Invalid;
        }
        return RootState::Active;
    }
    // Only the directory holding the RUNNING FileServer.exe can contain
    // unrelated executable/support files before the first ACTIVE marker.
    // Never infer this merely from a FileServer.exe file lying in an old root.
    wchar_t runningExe[32768]{};
    const DWORD count=::GetModuleFileNameW(nullptr,runningExe,(sizeof(runningExe)/sizeof(runningExe[0])));
    const bool currentExeDir=count>0 && count<(sizeof(runningExe)/sizeof(runningExe[0])) &&
        fsyn::executable_root_policy::SameDirectory(
            base.wstring(),std::filesystem::path(runningExe).parent_path().wstring());
    for(std::filesystem::directory_iterator it(base,ec),end;it!=end && !ec;it.increment(ec)) {
        const auto& item=*it;
        if(item.path().filename()!=L".fsync_state") {
            // Physical data namespaces always start with an IPv4 directory.
            // That is evidence of an old/unbound layout: fail closed.
            if(!currentExeDir ||
               fsyn::executable_root_policy::LooksLikeIpv4DataFolder(
                   item.path().filename().wstring())) {
                error="EXISTING_SERVERROOT_UNSUPPORTED: old files detected; use a fresh ServerRoot";
                return RootState::Legacy;
            }
            // Existing content in the app directory is NOT a ServerRoot
            // layout. Preserve .exe/.pdb/.dll/logs/configs/folders unchanged.
            const auto attr=::GetFileAttributesW(item.path().wstring().c_str());
            if(attr==INVALID_FILE_ATTRIBUTES || (attr&FILE_ATTRIBUTE_REPARSE_POINT)) {
                error="UNSAFE_APPLICATION_ROOT_ENTRY: unreadable/reparse point";
                return RootState::Invalid;
            }
            continue;
        }
        if(!item.is_directory(ec) || ec || item.is_symlink(ec)) {
            error="LEGACY_METADATA_LAYOUT: private metadata is not a safe directory";
            return RootState::Legacy;
        }
        if(!std::filesystem::is_empty(privateDir,ec) || ec) {
            error="LEGACY_METADATA_LAYOUT: existing metadata without V8614 marker";
            return RootState::Legacy;
        }
    }
    if(ec) {error="CANNOT_ENUMERATE_SERVERROOT";return RootState::Invalid;}
    return RootState::Empty;
}
inline bool RootActivatedOrFresh(const std::wstring& root,std::string& error) {
    // Startup and first handshake may both call this; never race marker creation.
    static std::mutex markerMu;
    std::lock_guard<std::mutex> guard(markerMu);
    auto state=InspectRoot(root,error);
    if(state==RootState::Active) return true;
    if(state==RootState::Missing) {
        // Safe one-level initialization: the selected *parent* already exists.
        // There is no migration, adoption or deletion of previous files.
        auto actualPath=std::filesystem::path(root);
        while(actualPath.filename().empty() && actualPath.has_parent_path() &&
              actualPath!=actualPath.root_path()) actualPath=actualPath.parent_path();
        if(!CreateDirectoryW(actualPath.wstring().c_str(),nullptr)) {
            const DWORD code=GetLastError();
            if(code!=ERROR_ALREADY_EXISTS) {
                error="CANNOT_CREATE_NEW_SERVERROOT: Win32="+std::to_string(code);
                return false;
            }
        }
        state=InspectRoot(root,error);
    }
    if(state!=RootState::Empty) return false;
    const auto marker=(std::filesystem::path(root)/L".fsync_state"/
                        L"layout_v8614"/L"ACTIVE_V8614").wstring();
    if(!DurableCreate(marker,kActive)) {
        error="CANNOT_CREATE_V8614_MARKER: inspect filesystem permissions and free space";
        return false;
    }
    // Check that the marker was persisted and can be reread before accepting.
    const auto confirmed=InspectRoot(root,error);
    if(confirmed!=RootState::Active) {
        if(error.empty()) error="MARKER_UNREADABLE_AFTER_CREATE";
        return false;
    }
    return true;
}
} // namespace detail

inline std::wstring BindingPath(const std::wstring& serverRoot,
                                const std::string& ip,const std::string& exeFolder) {
    return (std::filesystem::path(serverRoot)/L".fsync_state"/L"layout_v8614"/
        Utf8ToWide(ip)/(Utf8ToWide(exeFolder)+L".binding")).wstring();
}
inline std::string Serialize(const std::wstring& relative,const std::wstring& watchRoot) {
    const std::string body="FSYN_LAYOUT_V2\n"+WideToUtf8(relative)+"\n"+WideToUtf8(watchRoot)+"\n";
    return body+detail::CrcHex(body)+"\n";
}
inline bool Parse(const std::string& bytes,std::wstring& relative,std::wstring& watchRoot) {
    relative.clear();watchRoot.clear();
    const std::string header="FSYN_LAYOUT_V2\n";
    if(bytes.compare(0,header.size(),header)!=0 || bytes.empty() || bytes.back()!='\n')return false;
    const size_t p=bytes.find('\n',header.size());
    const size_t q=p==std::string::npos?std::string::npos:bytes.find('\n',p+1);
    const size_t r=q==std::string::npos?std::string::npos:bytes.find('\n',q+1);
    if(p==std::string::npos || q==std::string::npos || r!=bytes.size()-1 ||
       p==header.size() || q==p+1 || r!=q+9)return false;
    const auto body=bytes.substr(0,q+1);
    if(bytes.substr(q+1,8)!=detail::CrcHex(body))return false;
    relative=Utf8ToWide(bytes.substr(header.size(),p-header.size()));
    watchRoot=Utf8ToWide(bytes.substr(p+1,q-p-1));
    return !relative.empty() && !watchRoot.empty() &&
           WideToUtf8(relative)==bytes.substr(header.size(),p-header.size()) &&
           WideToUtf8(watchRoot)==bytes.substr(p+1,q-p-1);
}
inline bool Read(const std::wstring& name,std::wstring& relative,std::wstring& watchRoot) {
    std::string data;
    const DWORD attrs=GetFileAttributesW(name.c_str());
    return attrs!=INVALID_FILE_ATTRIBUTES && !(attrs&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) &&
           detail::ReadBytes(name,data,16384) && Parse(data,relative,watchRoot);
}
inline bool IsSafeExistingParent(const std::wstring& path,const std::wstring& root) {
    std::filesystem::path child(path),base(root);
    auto cur=base;
    const auto rel=child.lexically_relative(base);
    if(rel.empty() || rel.is_absolute())return false;
    for(const auto& part:rel) {
        if(part==L".." || part==L".")return false;
        cur/=part;
        const auto attr=GetFileAttributesW(cur.wstring().c_str());
        if(attr==INVALID_FILE_ATTRIBUTES) {
            const auto code=GetLastError();
            if(code!=ERROR_FILE_NOT_FOUND && code!=ERROR_PATH_NOT_FOUND)return false;
        } else if(attr&FILE_ATTRIBUTE_REPARSE_POINT)return false;
    }
    return true;
}
// Use Windows ordinal case-insensitive comparison for NTFS-like path spelling,
// independent of the process C locale. Never compare only the hash.
inline std::wstring SlashNormalized(std::wstring path) {
    for(auto& c:path) if(c==L'/')c=L'\\';
    while(path.size()>3 && path.back()==L'\\')path.pop_back();
    return path;
}
inline bool EqualPath(const std::wstring& a,const std::wstring& b) {
    const auto x=SlashNormalized(a),y=SlashNormalized(b);
    return CompareStringOrdinal(x.c_str(),static_cast<int>(x.size()),
                                y.c_str(),static_cast<int>(y.size()),TRUE)==CSTR_EQUAL;
}
inline bool OverlapsPath(const std::wstring& a,const std::wstring& b) {
    const auto x=SlashNormalized(a),y=SlashNormalized(b);
    if(EqualPath(x,y))return true;
    if(x.size()<y.size())return y[x.size()]==L'\\' && EqualPath(x,y.substr(0,x.size()));
    return x.size()>y.size() && x[y.size()]==L'\\' && EqualPath(y,x.substr(0,y.size()));
}
inline std::string SourceBindingName(const std::wstring& relative) {
    const auto path=SlashNormalized(relative);
    const int count=LCMapStringEx(LOCALE_NAME_INVARIANT,LCMAP_UPPERCASE,path.data(),
        static_cast<int>(path.size()),nullptr,0,nullptr,nullptr,0);
    if(count<=0)return {};
    std::wstring folded(static_cast<size_t>(count),L'\0');
    if(LCMapStringEx(LOCALE_NAME_INVARIANT,LCMAP_UPPERCASE,path.data(),
        static_cast<int>(path.size()),folded.data(),count,nullptr,nullptr,0)!=count)return {};
    const auto bytes=WideToUtf8(folded);
    uint8_t digest[32]{};
    if(bytes.empty() || !Sha256::HashBuffer(bytes.data(),bytes.size(),digest))return {};
    return "src_"+Sha256ToHex(digest);
}
// Reject existing short-name aliases (8.3) in target paths: comparing only
// lexical strings could otherwise miss a physical parent/child overlap.
inline bool LongSpelling(const std::wstring& path,std::wstring& actual) {
    const DWORD needed=GetLongPathNameW(path.c_str(),nullptr,0);
    if(!needed || needed>32768)return false;
    actual.assign(static_cast<size_t>(needed),L'\0');
    const DWORD written=GetLongPathNameW(path.c_str(),actual.data(),needed);
    if(!written || written>=needed)return false;
    actual.resize(written);return true;
}
inline bool HasOrdinaryPathSpelling(const std::wstring& path,const std::wstring& root) {
    auto current=std::filesystem::path(SlashNormalized(path));
    const auto base=std::filesystem::path(SlashNormalized(root));
    while(!EqualPath(current.wstring(),base.wstring()) && !current.empty() && current!=current.root_path()) {
        const DWORD attrs=GetFileAttributesW(current.wstring().c_str());
        if(attrs!=INVALID_FILE_ATTRIBUTES) {
            if(!(attrs&FILE_ATTRIBUTE_DIRECTORY) || (attrs&FILE_ATTRIBUTE_REPARSE_POINT))return false;
            std::wstring actual,actualBase;
            if(!LongSpelling(current.wstring(),actual) || !LongSpelling(base.wstring(),actualBase))return false;
            const auto suffix=current.lexically_relative(base);
            return !suffix.empty() && !suffix.is_absolute() &&
                   EqualPath((std::filesystem::path(actualBase)/suffix).wstring(),actual);
        }
        const DWORD code=GetLastError();
        if(code!=ERROR_FILE_NOT_FOUND && code!=ERROR_PATH_NOT_FOUND)return false;
        current=current.parent_path();
    }
    return EqualPath(current.wstring(),base.wstring());
}
inline bool Prepare(const std::wstring& root,const std::string& ip,
                    const std::string& /*legacyExe*/,const std::wstring& watchRoot,
                    std::wstring& newPhysicalRoot,std::wstring& mirroredMetadataRoot,
                    std::string& error,std::string* resolvedName=nullptr,
                    std::wstring* resolvedWatchRoot=nullptr) {
    static std::mutex mu;
    std::lock_guard<std::mutex> guard(mu);
    if(resolvedName)resolvedName->clear();
    if(resolvedWatchRoot)resolvedWatchRoot->clear();
    newPhysicalRoot.clear();mirroredMetadataRoot.clear();error.clear();
    std::wstring relative;
    if(!server_data_layout::DataRelative(ip,watchRoot,relative) ||
       Utf8ToWide(WideToUtf8(watchRoot))!=watchRoot) {
        error="WatchRoot must be a safe absolute D:\\Folder\\... path";return false;
    }
    if(!detail::RootActivatedOrFresh(root,error))return false;
    const auto base=std::filesystem::path(root);
    const auto proposed=SourceBindingName(relative);
    if(proposed.empty()){error="cannot compute source identity";return false;}
    const auto bindDir=std::filesystem::path(BindingPath(root,ip,proposed)).parent_path();
    if(!IsSafeExistingParent(bindDir.wstring(),root)) {
        error="unsafe binding directory: reparse point or inaccessible parent";return false;
    }
    const DWORD bindAttrs=::GetFileAttributesW(bindDir.wstring().c_str());
    const DWORD bindErr=bindAttrs==INVALID_FILE_ATTRIBUTES ? ::GetLastError() : 0u;
    const auto bindState=binding_directory_probe::Classify(bindAttrs,bindErr);
    std::error_code ec;
    std::vector<source_host::Record> records;
    std::unordered_set<std::string> names;
    if(bindState==binding_directory_probe::State::Directory) {
        std::filesystem::directory_iterator it(bindDir,ec),end;
        if(ec){error="cannot enumerate binding directory: ec="+std::to_string(ec.value());return false;}
        for(;it!=end;it.increment(ec)) {
            if(ec){error="binding directory enumeration failed: ec="+std::to_string(ec.value());return false;}
            if(!EqualPath(it->path().extension().wstring(),L".binding"))continue;
            source_host::Record record;
            record.name=WideToUtf8(it->path().stem().wstring());
            std::wstring expected;
            if(records.size()>=source_host::kMaxBindingsPerIp ||
               !HostKeyPolicy::Valid(ip+"\\"+record.name) ||
               !Read(it->path().wstring(),record.relative,record.watchRoot) ||
               !server_data_layout::DataRelative(ip,record.watchRoot,expected) ||
               !EqualPath(expected,record.relative)) {
                error="corrupt or invalid binding record: "+WideToUtf8(it->path().filename().wstring());return false;
            }
            auto foldedName=record.name;
            for(auto& c:foldedName)if(c>='A'&&c<='Z')c=char(c-'A'+'a');
            if(!names.insert(foldedName).second){error="duplicate binding filename";return false;}
            // Existing aliases can hide physical overlaps even if their text
            // differs. Validate every registered root before accepting a new one.
            const auto oldData=(base/expected).wstring();
            const auto oldMeta=(base/L".fsync_state"/expected).wstring();
            if(!IsSafeExistingParent(oldData,root) || !IsSafeExistingParent(oldMeta,root) ||
               !HasOrdinaryPathSpelling(oldData,root) || !HasOrdinaryPathSpelling(oldMeta,root)) {
                error="unsafe existing binding root or short-name alias: "+record.name;return false;
            }
            // Use recomputed mapped path, never unchecked serialized path.
            record.relative=std::move(expected);
            records.push_back(std::move(record));
        }
        if(ec){error="binding directory enumeration failed: ec="+std::to_string(ec.value());return false;}
    } else if(bindState==binding_directory_probe::State::Unsafe) {
        error="unsafe binding directory: not a real directory / reparse point";return false;
    } else if(bindState==binding_directory_probe::State::Inaccessible) {
        error="binding directory access error: Win32="+std::to_string(bindErr);return false;
    }
    const auto selected=source_host::Select(records,relative,proposed,EqualPath,OverlapsPath);
    if(selected.error){error=selected.error;return false;}
    const bool isBound=selected.match!=nullptr;
    const auto name=isBound?selected.match->name:proposed;
    const auto source=isBound?selected.match->watchRoot:watchRoot;
    if(isBound)relative=selected.match->relative;
    newPhysicalRoot=(base/relative).wstring();
    mirroredMetadataRoot=(base/L".fsync_state"/relative).wstring();
    if(!IsSafeExistingParent(newPhysicalRoot,root) ||
       !IsSafeExistingParent(mirroredMetadataRoot,root) ||
       !HasOrdinaryPathSpelling(newPhysicalRoot,root) ||
       !HasOrdinaryPathSpelling(mirroredMetadataRoot,root)) {
        error="unsafe Data/Metadata parent or short-name alias";return false;
    }
    if(!isBound) {
        if(std::filesystem::exists(newPhysicalRoot,ec) || ec ||
           std::filesystem::exists(mirroredMetadataRoot,ec) || ec) {
            error="unbound Data/Metadata destination exists; refuse implicit adoption";return false;
        }
        const auto binding=BindingPath(root,ip,name);
        if(!detail::DurableCreate(binding,Serialize(relative,watchRoot))) {
            error="durable source binding create failed; inspect private state";return false;
        }
        std::wstring persisted,storedSource;
        if(!Read(binding,persisted,storedSource) || !EqualPath(persisted,relative) ||
           !EqualPath(storedSource,watchRoot)) {
            error="new binding unreadable after durable create";return false;
        }
    }
    if(resolvedName)*resolvedName=name;
    if(resolvedWatchRoot)*resolvedWatchRoot=source;
    return true;
}
}} // namespace fsyn::server_layout_binding
