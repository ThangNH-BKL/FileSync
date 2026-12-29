#pragma once
// FileSync V7 preview: ALL persistent file-generation metadata lives under
// State folder: <ServerRoot>\.fsync_state\<ClientIP>\<Drive>\<ClientPath> (no data sidecars)
//   baseline_v7/shard_XXXX.bin     : indexed first-generation identities
//   baseline.log                   : read-only legacy migration source
//   versions\<hash-prefix>\<SHA256>.vmap : generation reservations (only on recreate)
// NEVER create <logical>.fsync.versions beside a committed data file.
// Legacy V6/V6.1 sidecars are migrated atomically on first access. A partial
// migration fails closed and preserves both identity and older data.
// Existing V6 wire protocol and SHA-256 commit checks are unchanged.
#include "VersionedFileNames.h"
#include "FileInstanceId.h"
#include "FileIo.h"
#include "Crypto.h"
#include "ShardedBaselineIndex.h"
#include "DurabilityTelemetry.h"
#include "DiskBaselineLookup.h"
#include "ServerLsmBaselineIndex.h"
#include "MetadataPathPolicy.h"
#include "RetentionHistory.h"
#include "ServerLayoutBinding.h"
#include <cstddef>
#include <cstring>
#include <windows.h>
#include <vector>
#include <utility>
#include <mutex>
#include <sstream>
#include <limits>
#include <algorithm>
#include <cstdlib>
#include <unordered_map>
#include <unordered_set>
#include <map>
#include <memory>
#include <array>
#include <cwctype>
namespace fsyn {
struct VersionPlan {
    std::wstring destination;
    std::wstring base;
    std::string identity;
    uint32_t index = 0;
    bool destinationExisted = false;
    bool legacyAdoption = false;
};
class FileVersionStore {
    using Entries = std::vector<std::pair<std::string, uint32_t>>;
    static constexpr uint32_t kArchiveOffset = 1000000;
    struct ArchiveIntent {
        uint32_t source = 0;
        uint32_t archiveNumber = 0;
        std::string physicalId;
    };
    // FILETIME creation is mutable. The first 24 digits identify the volume
    // and non-zero file reference. Never merge on that prefix alone.
    static bool SameReference(const std::string& a,const std::string& b){
        return a.size()==40&&b.size()==40&&a.compare(0,24,b,0,24)==0&&
               a.find_first_not_of('0',8)<24;
    }
    static bool Archived(uint32_t n) { return n > kArchiveOffset; }
    static std::wstring Physical(const std::wstring& logical, uint32_t index) {
        return Archived(index) ? ClientDeletedFilePath(logical, index-kArchiveOffset) :
            NumberedFilePath(logical, index);
    }
    static std::mutex& PathLock(const std::wstring& root, const std::wstring& client,
                               const std::wstring& logical) {
        static std::array<std::mutex,257> locks;
        return locks[std::hash<std::wstring>{}(root+L"|"+client+L"|"+logical)%locks.size()];
    }
    // Only for filesystem calls on validated metadata paths. Keep the original
    // spelling for containment checks, locks, keys, LSM records and wire data.
    // The extended Win32 namespace does not normalize separators, dot
    // components or trailing spaces. Never opt ambiguous paths into it.
    static std::wstring MetadataIoPath(const std::wstring& path) {
#ifdef _WIN32
        if(path.size()<200)return path;
        const bool drive=((path[0]>=L'A' && path[0]<=L'Z') || (path[0]>=L'a' && path[0]<=L'z')) &&
            path[1]==L':' && path[2]==L'\\';
        const bool unc=path[0]==L'\\' && path[1]==L'\\' && path[2]!=L'?' && path[2]!=L'.';
        if(!drive && !unc)return path;
        size_t start=drive?3:2;
        if(path.find_first_of(L"/:*?\"<>|",start)!=std::wstring::npos ||
           path.find(L'\0')!=std::wstring::npos)return path;
        size_t components=0;
        while(start<path.size()) {
            const size_t slash=path.find(L'\\',start);
            const size_t end=slash==std::wstring::npos?path.size():slash;
            if(end==start || path[end-1]==L'.' || path[end-1]==L' ')return path;
            ++components;
            start=end+1;
        }
        if(drive)return L"\\\\?\\"+path;
        if(components>=3)return L"\\\\?\\UNC\\"+path.substr(2);
#endif
        return path;
    }
    class BaselineFacade {
    public:
        BaselineFacade(const std::wstring& clientState,const std::wstring& trustedServerRoot)
            : clientState_(clientState) {
            const auto state=std::filesystem::path(clientState_);
            const auto serverRoot=std::filesystem::path(trustedServerRoot);
            // Never infer ServerRoot from the last metadata folder(s): its
            // depth is variable and the *real Client path itself* may contain
            // a directory named .fsync_state. The trusted caller supplies the
            // ServerRoot already validated at handshake.
            const auto relative=state.lexically_relative(serverRoot/L".fsync_state");
            if(relative.empty()||relative.is_absolute()) {blocked_=true;return;}
            for(const auto& piece:relative) {
                if(piece==L".." || piece==L".") {blocked_=true;return;}
            }
            const auto storage=std::filesystem::path(MetadataIoPath(clientState_));
            const auto marker=serverRoot/L".fsync_state"/L"baseline_lsm_v85"/L"ACTIVE_V85";
            std::error_code ec;
            char mode[8]{};
            const bool lsm=GetEnvironmentVariableA("FILESYNC_EXPERIMENTAL_LSM_WAL",mode,sizeof(mode))==1 &&
                mode[0]=='1';
            if(lsm) {
                // Shared WAL across ALL clients of the same ServerRoot; one
                // group fsync can publish multiple independent reservations.
                static std::mutex sharedMu;
                static std::map<std::wstring,std::weak_ptr<ServerLsmBaselineIndex>> shared;
                std::lock_guard<std::mutex> g(sharedMu);
                auto& ptr=shared[serverRoot.wstring()];
                lsm_=ptr.lock();
                if(!lsm_) {
                    lsm_=std::make_shared<ServerLsmBaselineIndex>(serverRoot);
                    ptr=lsm_;
                }
                bool hasLegacy=std::filesystem::exists(storage/L"baseline.log",ec);
                if(ec){blocked_=true;return;}
                const auto oldDir=storage/L"baseline_v7";
                if(std::filesystem::exists(oldDir,ec)) {
                    if(ec){blocked_=true;return;}
                    for(const auto& entry:std::filesystem::directory_iterator(oldDir,ec)) {
                        if(ec)break;
                        if(entry.is_regular_file(ec)&&entry.path().extension()==L".bin"){
                            hasLegacy=true;break;
                        }
                    }
                }
                if(ec){blocked_=true;return;}
                if(hasLegacy)legacy_=std::make_unique<DiskBaselineLookup>(storage);
            } else {
                // Stop a silent downgrade from ignoring newer WAL reservations.
                if(std::filesystem::exists(marker,ec)||ec){blocked_=true;return;}
                if(GetEnvironmentVariableA("FILESYNC_EXPERIMENTAL_DISK_INDEX",mode,sizeof(mode))==1 &&
                   mode[0]=='1')
                    v8_=std::make_unique<DiskBaselineLookup>(storage);
                else
                    v7_=std::make_unique<ShardedBaselineIndex>(storage);
            }
        }
        bool Find(const std::wstring& key,std::string& out) {
            if(blocked_)return false;
            if(lsm_) {
                if(!lsm_->Find(clientState_,key,out))return false;
                return !out.empty() || !legacy_ || legacy_->Find(key,out);
            }
            return v8_?v8_->Find(key,out):v7_->Find(key,out);
        }
        bool Reserve(const std::wstring& key,const std::string& id) {
            if(blocked_)return false;
            if(lsm_) {
                std::string existing;
                if(!Find(key,existing))return false;
                if(!existing.empty())return existing==id;
                return lsm_->Reserve(clientState_,key,id);
            }
            return v8_?v8_->Reserve(key,id):v7_->Reserve(key,id);
        }
    private:
        std::filesystem::path clientState_;
        bool blocked_=false;
        std::shared_ptr<ServerLsmBaselineIndex> lsm_;
        std::unique_ptr<DiskBaselineLookup> legacy_;
        std::unique_ptr<DiskBaselineLookup> v8_;
        std::unique_ptr<ShardedBaselineIndex> v7_;
    };
    static BaselineFacade& Index(const std::wstring& indexPath,
                                 const std::wstring& trustedServerRoot) {
        static std::mutex poolMu;
        static std::map<std::wstring,std::unique_ptr<BaselineFacade>> pool;
        std::lock_guard<std::mutex> guard(poolMu);
        auto& store=pool[indexPath];
        if (!store) {
            auto pos=indexPath.find_last_of(L"\\/");
            store=std::make_unique<BaselineFacade>(indexPath.substr(0,pos),trustedServerRoot);
        }
        return *store;
    }
    static std::string LegacyId() { return std::string(40, '0'); }
    static constexpr char kRelayPrimaryId[] = "relay-primary";
    static bool Exists(const std::wstring& p) {
        DWORD a = GetFileAttributesW(p.c_str());
        return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
    }
    static bool IsMissing(const std::wstring& p) {
        if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
        DWORD e = GetLastError();
        return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND;
    }
    // V2 manifests bind the reservations to the canonical relative pathname.
    // A SHA-256 filename collision (or a mis-copied vmap) must fail closed.
    // Legacy sidecars use V1 format and are READ-ONLY inputs for migration.
    static bool Load(const std::wstring& manifest, Entries& entries,
                     const std::string& expectedKey, bool allowV1, ArchiveIntent* intent = nullptr) {
        if (IsMissing(manifest)) return true;
        FileIo file;
        if (!file.OpenForRead(manifest) || file.Size() > 256u*1024u) return false;
        std::vector<uint8_t> bytes;
        if (!FileIo::ReadAll(manifest, bytes)) return false;
        const std::string content(bytes.begin(), bytes.end());
        if (content.empty() || content.back() != '\n') return false;
        std::istringstream lines(content);
        std::string header;
        if (!std::getline(lines,header)) return false;
        const bool archiveFormat = header == "FSYN-VERSION-3";
        if (archiveFormat || header == "FSYN-VERSION-2") {
            std::string boundKey;
            if (!std::getline(lines,boundKey) || boundKey != expectedKey) return false;
        } else if (!allowV1 || header != "FSYN-VERSION-1") return false;
        std::string line;
        if (archiveFormat) {
            if (!std::getline(lines, line)) return false;
            if (line != "-") {
                if (!intent) return false;
                std::istringstream pending(line);
                std::string extra;
                if (!(pending >> intent->source >> intent->archiveNumber >> intent->physicalId) ||
                    (pending >> extra) || intent->source >= kArchiveOffset ||
                    !intent->archiveNumber || intent->archiveNumber >= kArchiveOffset ||
                    !retention_history::ValidIdentity(intent->physicalId)) return false;
            }
        }
        const auto maxIndex = archiveFormat ? 2*kArchiveOffset-1 : kArchiveOffset;
        std::unordered_set<uint32_t> positions;
        std::unordered_set<std::string> activeIds;
        while (std::getline(lines,line)) {
            std::istringstream entry(line);
            std::string id, extra;
            unsigned long long n = 0;
            if (line.empty() || !(entry >> id >> n) || (entry >> extra) ||
                (!IsValidFileInstanceId(id) && (allowV1 || id != kRelayPrimaryId || n != 0)) ||
                n > maxIndex || (archiveFormat && n == kArchiveOffset)) return false;
            const auto index = static_cast<uint32_t>(n);
            if (!positions.insert(index).second || (!Archived(index) && !activeIds.insert(id).second)) return false;
            entries.emplace_back(std::move(id), index);
        }
        return !entries.empty();
    }
    static bool Save(const std::wstring& manifest, const Entries& entries,
                     const std::string& canonicalKey, const ArchiveIntent* intent = nullptr) {
        const bool archiveFormat = intent || std::any_of(entries.begin(), entries.end(),
            [](const auto& entry) { return Archived(entry.second); });
        std::ostringstream text;
        text << (archiveFormat ? "FSYN-VERSION-3\n" : "FSYN-VERSION-2\n") << canonicalKey << "\n";
        if (intent)
            text << intent->source << ' ' << intent->archiveNumber << ' ' << intent->physicalId << '\n';
        else if (archiveFormat)
            text << "-\n";
        for (const auto& e : entries) text << e.first << ' ' << e.second << '\n';
        const std::string data = text.str();
        if (data.size() > 256u*1024u) return false;
        const std::wstring tmp = manifest + L".writing";
        if (!FileIo::EnsureParentDir(tmp)) return false;
        HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        DWORD written = 0;
        bool ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) &&
                  written == data.size();
        if(ok) {
            const auto started=durability::Clock::now();
            ok=FlushFileBuffers(h)!=FALSE;
            durability::RecordManifest(durability::Us(started));
        }
        CloseHandle(h);
        if (!ok) { DeleteFileW(tmp.c_str()); return false; }
        ok = MoveFileExW(tmp.c_str(), manifest.c_str(),
                          MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
        if (!ok) DeleteFileW(tmp.c_str());
        return ok;
    }
    static std::wstring Normalized(const std::wstring& s) {
        std::wstring t(s);
        for (auto& c : t) {
            if (c == L'/') c = L'\\';
            c = static_cast<wchar_t>(std::towlower(c));
        }
        return t;
    }
    static bool Paths(const std::wstring& serverRoot, const std::wstring& clientRoot,
                      const std::wstring& logical, std::wstring& indexPath,
                      std::wstring& key,
                      const std::wstring& metadataClientRoot = L"") {
        // Root/subtree checks prevent metadata escaping the designated ServerRoot.
        auto root = Normalized(serverRoot), client = Normalized(clientRoot), path = Normalized(logical);
        while (root.size() > 1 && root.back() == L'\\') root.pop_back();
        while (client.size() > 3 && client.back() == L'\\') client.pop_back();
        if (client.size() <= root.size() || client.compare(0, root.size(), root) ||
            client[root.size()] != L'\\' ||
            path.size() <= client.size() || path.compare(0, client.size(), client) ||
            path[client.size()] != L'\\') return false;
        // The actual file path is under the mirrored Client WatchRoot. The
        // New V8.6.14 metadata identity mirrors the physical Client path,
        // including the normalized drive component. Legacy server roots are
        // rejected at handshake instead of silently adopting old indices.
        const auto stateClient = metadataClientRoot.empty() ? client : Normalized(metadataClientRoot);
        if(stateClient.size()<=root.size() || stateClient.compare(0,root.size(),root) ||
           stateClient[root.size()]!=L'\\') return false;
        std::wstring relativeClient;
        if(!metadata_path_policy::RelativeSourceState(
                stateClient.substr(root.size()+1),!metadataClientRoot.empty(),relativeClient))return false;
        key = path.substr(client.size() + 1);
        if(key.empty())return false;
        indexPath = serverRoot;
        if (!indexPath.empty() && indexPath.back() != L'\\' && indexPath.back() != L'/')
            indexPath += L'\\';
        indexPath += L".fsync_state\\" + relativeClient + L"\\baseline.log";
        return true;
    }
    static std::string HexKey(const std::wstring& key) {
        static const char* digits = "0123456789abcdef";
        std::string out;
        out.reserve(key.size() * 4);
        for (wchar_t wc : key) {
            unsigned n = static_cast<unsigned>(wc) & 0xffffu; // Windows UTF-16
            out.push_back(digits[(n >> 12) & 15]); out.push_back(digits[(n >> 8) & 15]);
            out.push_back(digits[(n >> 4) & 15]); out.push_back(digits[n & 15]);
        }
        return out;
    }
    static bool StateManifestPath(const std::wstring& indexPath,
                                  const std::wstring& key,
                                  std::wstring& manifest, std::string& canonicalKey) {
        canonicalKey = HexKey(key);
        uint8_t sha[32]{};
        if (!Sha256::HashBuffer(canonicalKey.data(),canonicalKey.size(),sha)) return false;
        const std::string hash=Sha256ToHex(sha);
        const auto slash=indexPath.find_last_of(L"\\/");
        if (slash==std::wstring::npos) return false;
        manifest=indexPath.substr(0,slash) + L"\\versions\\" +
                 Utf8Ascii(hash.substr(0,2)) + L"\\" + Utf8Ascii(hash) + L".vmap";
        manifest=MetadataIoPath(manifest);
        return true;
    }
    static std::wstring Utf8Ascii(const std::string& s) {
        return std::wstring(s.begin(),s.end()); // only lowercase hex digits
    }
    static bool HideStateRoot(const std::wstring& serverRoot) {
        std::wstring state=serverRoot;
        if (!state.empty() && state.back()!=L'\\' && state.back()!=L'/') state+=L'\\';
        state+=L".fsync_state";
        DWORD attr=GetFileAttributesW(state.c_str());
        return attr!=INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) &&
               ((attr & FILE_ATTRIBUTE_HIDDEN) ||
                SetFileAttributesW(state.c_str(),attr|FILE_ATTRIBUTE_HIDDEN)!=FALSE);
    }
    static bool IsContained(const Entries& oldEntries, const Entries& newer) {
        for (const auto& old : oldEntries) {
            bool matched=false;
            for (const auto& current : newer)
                if (old==current) {matched=true;break;}
            if (!matched) return false;
        }
        return true;
    }
    static bool DecodeKey(const std::string& hex, std::wstring& out) {
        if (hex.empty() || hex.size() % 4 != 0 || hex.size() > 32768u) return false;
        out.clear();
        for (size_t i = 0; i < hex.size(); i += 4) {
            unsigned n = 0;
            for (size_t j = i; j < i + 4; ++j) {
                char c = hex[j];
                unsigned v = c >= '0' && c <= '9' ? c - '0' :
                    c >= 'a' && c <= 'f' ? c - 'a' + 10 : 16;
                if (v == 16) return false;
                n = (n << 4) | v;
            }
            out.push_back(static_cast<wchar_t>(n));
        }
        return true;
    }
    static bool ReadBaseline(const std::wstring& path,const std::wstring& key,
                             std::string& id,const std::wstring& serverRoot) {
        return Index(path,serverRoot).Find(key,id);
    }
    static bool RecordBaseline(const std::wstring& path,const std::wstring& key,
                               const std::string& id,const std::wstring& serverRoot) {
        return Index(path,serverRoot).Reserve(key,id);
    }
    // An ordinary source can fit MAX_PATH while its Client_DL suffix does not.
    // Apply the same validated extended spelling to collision checks, rename
    // and replay of the persisted archive intent. Keep display paths unchanged.
    static std::wstring ArchiveIoName(const std::wstring& name){
        return name.size()>=MAX_PATH?MetadataIoPath(name):name;
    }
    static bool RenameGeneration(const std::wstring& source, const std::wstring& dest,
                                 const std::string& expectedId) {
        UniqueHandle file(CreateFileW(source.c_str(), DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (file.get() == INVALID_HANDLE_VALUE) return false;
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(file.get(), &info) || info.nNumberOfLinks != 1 ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
            FormatFileInstanceId(info) != expectedId) return false;
        const DWORD nameBytes = static_cast<DWORD>(dest.size() * sizeof(wchar_t));
        const DWORD bytes = static_cast<DWORD>(offsetof(FILE_RENAME_INFO, FileName)) + nameBytes + sizeof(wchar_t);
        std::vector<uint64_t> buffer((bytes + sizeof(uint64_t)-1) / sizeof(uint64_t), 0);
        auto* rename = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
        rename->FileNameLength = nameBytes;
        std::memcpy(rename->FileName, dest.data(), nameBytes);
        return SetFileInformationByHandle(file.get(), FileRenameInfo, rename, bytes) != FALSE;
    }

    static bool FinishArchive(const std::wstring& serverRoot, const std::wstring& logical,
                             const std::wstring& manifest, const std::string& key,
                             Entries& entries, ArchiveIntent& intent) {
        const auto previous = std::find_if(entries.begin(), entries.end(),
            [&](const auto& e) { return e.second == intent.source; });
        if (previous == entries.end()) return false;
        const auto source = Physical(logical, intent.source);
        auto dest = ArchiveIoName(ClientDeletedFilePath(logical, intent.archiveNumber));
        if (!server_layout_binding::IsSafeExistingParent(source, serverRoot)) return false;
        if (!IsMissing(source)) {
            if (GetFileInstanceId(source) != intent.physicalId) return false;
            if (!IsMissing(dest)) {
                do {
                    if (++intent.archiveNumber >= kArchiveOffset) return false;
                    dest = ArchiveIoName(ClientDeletedFilePath(logical, intent.archiveNumber));
                } while (!IsMissing(dest));
                if (!Save(manifest, entries, key, &intent)) return false;
            }
            if (!RenameGeneration(source, dest, intent.physicalId)) return false;
        } else if (GetFileInstanceId(dest) != intent.physicalId) {
            return false;
        }
        previous->second = kArchiveOffset + intent.archiveNumber;
        return Save(manifest, entries, key);
    }
    static bool MigrateLegacyVersions(const std::wstring& serverRoot, const std::wstring& logical,
            const std::wstring& indexPath, const std::wstring& key, const std::wstring& manifest,
            const std::string& keyHex, std::string& baselineId, Entries& entries) {
        const auto legacySidecar = MetadataIoPath(logical + L".fsync.versions");
        if (IsMissing(legacySidecar)) return true;
        // Write and flush the replacement metadata before removing the sidecar.
        Entries old;
        if (!Load(legacySidecar,old,keyHex,true)) return false;
        if (entries.empty() && old.size()==1 && old[0].second==0) {
            if (!baselineId.empty() && baselineId!=old[0].first) return false;
            if (baselineId.empty()) {
                if (!RecordBaseline(indexPath,key,old[0].first,serverRoot) || !HideStateRoot(serverRoot)) return false;
                baselineId=old[0].first;
            }
        } else if (entries.empty()) {
            if (!Save(manifest,old,keyHex) || !HideStateRoot(serverRoot)) return false;
            entries=std::move(old);
        } else if (!IsContained(old,entries)) {
            // Keep a conflicting sidecar available for manual recovery.
            return false;
        }
        return DeleteFileW(legacySidecar.c_str()) || IsMissing(legacySidecar);
    }
public:
    // A relay replacement updates the file at index zero independently of
    // the source generation. Disown any old mapping before publishing new
    // bytes so a later normal session cannot archive them under the old ID.
    static bool ForgetVersionedPrimaryForRelay(const std::wstring& serverRoot,
            const std::wstring& clientRoot, const std::wstring& logical,
            const std::wstring& metadataClientRoot = L"") {
        std::lock_guard<std::mutex> guard(PathLock(serverRoot,clientRoot,logical));
        std::wstring indexPath,key,manifest;
        std::string keyHex,baselineId;
        Entries entries;
        ArchiveIntent pending;
        if (!Paths(serverRoot,clientRoot,logical,indexPath,key,metadataClientRoot) ||
            !StateManifestPath(indexPath,key,manifest,keyHex) ||
            !ReadBaseline(indexPath,key,baselineId,serverRoot) ||
            !Load(manifest,entries,keyHex,false,&pending) || pending.archiveNumber ||
            !MigrateLegacyVersions(serverRoot,logical,indexPath,key,manifest,keyHex,baselineId,entries)) return false;
        const auto primary = std::find_if(entries.begin(), entries.end(),
            [](const auto& entry) { return entry.second == 0; });
        if (primary != entries.end()) {
            if (primary->first == kRelayPrimaryId) return true;
            primary->first = kRelayPrimaryId;
        } else {
            if (baselineId.empty() || std::any_of(entries.begin(), entries.end(),
                [](const auto& entry) { return Archived(entry.second); })) return true;
            entries.emplace_back(kRelayPrimaryId,0u);
        }
        return Save(manifest,entries,keyHex) && HideStateRoot(serverRoot);
    }

    // A recreated/offline file must become the live logical name, not a
    // numbered sibling. Only call after the replacement stage passed SHA-256
    // and timestamp verification. Preserve the displaced primary through the
    // same replayable archive intent as an observed deletion. Never overwrite
    // an occupied name or delete an existing numbered generation.
    static bool BindVerifiedPrimary(const std::wstring& serverRoot,const std::wstring& clientRoot,
            const std::wstring& logical,const std::string& identity,uint32_t reservation,
            const std::wstring& metadataClientRoot) {
        if (!IsValidFileInstanceId(identity) || !reservation || reservation>=kArchiveOffset) return false;
        std::lock_guard<std::mutex> guard(PathLock(serverRoot,clientRoot,logical));
        std::wstring indexPath,key,manifest;
        std::string keyHex;
        Entries entries;
        if (!Paths(serverRoot,clientRoot,logical,indexPath,key,metadataClientRoot) ||
            !StateManifestPath(indexPath,key,manifest,keyHex) ||
            !Load(manifest,entries,keyHex,false) ||
            !server_layout_binding::IsSafeExistingParent(logical,serverRoot)) return false;
        auto next=std::find(entries.begin(),entries.end(),std::make_pair(identity,reservation));
        if (next==entries.end()) return false;
        auto previous=std::find_if(entries.begin(),entries.end(),[](const auto& e){return e.second==0;});
        if (previous!=entries.end()) {
            uint32_t number=1;
            for (const auto& e:entries)
                if (Archived(e.second)) number=(std::max)(number,e.second-kArchiveOffset+1);
            while (number<kArchiveOffset && !IsMissing(ArchiveIoName(ClientDeletedFilePath(logical,number)))) ++number;
            if (number>=kArchiveOffset) return false;
            if (previous->first==kRelayPrimaryId) previous->first=LegacyId();
            if (IsMissing(logical)) {
                // The old file was already removed (e.g. retention). Retire
                // only its mapping, never infer that a live file was deleted.
                previous->second=kArchiveOffset+number;
            } else {
                const auto physical=GetFileInstanceId(logical);
                if (!retention_history::ValidIdentity(physical)) return false;
                ArchiveIntent intent{0,number,physical};
                if (!Save(manifest,entries,keyHex,&intent) ||
                    !FinishArchive(serverRoot,logical,manifest,keyHex,entries,intent)) return false;
            }
        }
        if (!IsMissing(logical)) return false;
        next->second=0;
        return Save(manifest,entries,keyHex);
    }

    static bool ArchiveDeletedGeneration(const std::wstring& serverRoot, const std::wstring& clientRoot,
            const std::wstring& logical, const std::string& identity,
            const std::wstring& metadataClientRoot, std::wstring& archived) {
        if (!retention_history::ValidIdentity(identity)) return false;
        std::lock_guard<std::mutex> guard(PathLock(serverRoot,clientRoot,logical));
        std::wstring indexPath, key, manifest;
        std::string keyHex, baseline;
        Entries entries;
        ArchiveIntent pending;
        if (!Paths(serverRoot, clientRoot, logical, indexPath, key, metadataClientRoot) ||
            !StateManifestPath(indexPath, key, manifest, keyHex) ||
            !ReadBaseline(indexPath, key, baseline, serverRoot) ||
            !Load(manifest, entries, keyHex, false, &pending) ||
            !IsMissing(ArchiveIoName(logical+L".fsync.versions"))) return false;
        if (pending.archiveNumber && !FinishArchive(serverRoot, logical, manifest, keyHex, entries, pending))
            return false;
        if (entries.empty() && !baseline.empty()) entries.emplace_back(baseline, 0);
        // A retransmitted deletion cannot move the newer generation.
        for (const auto& entry : entries)
            if (entry.first == identity && Archived(entry.second)) return true;
        const auto current = std::find_if(entries.begin(), entries.end(),
            [&](const auto& entry) { return entry.first == identity && !Archived(entry.second); });
        if (current == entries.end()) return true;
        const auto source = Physical(logical, current->second);
        if (IsMissing(source)) return true;
        const auto physicalId = GetFileInstanceId(source);
        if (!retention_history::ValidIdentity(physicalId) ||
            !server_layout_binding::IsSafeExistingParent(source, serverRoot)) return false;
        uint32_t number = 1;
        for (const auto& entry : entries)
            if (Archived(entry.second)) number = (std::max)(number, entry.second-kArchiveOffset+1);
        while (number < kArchiveOffset && !IsMissing(ArchiveIoName(ClientDeletedFilePath(logical, number)))) ++number;
        if (number >= kArchiveOffset) return false;
        ArchiveIntent intent{current->second, number, physicalId};
        if (!Save(manifest, entries, keyHex, &intent) ||
            !FinishArchive(serverRoot, logical, manifest, keyHex, entries, intent)) return false;
        archived = ClientDeletedFilePath(logical, intent.archiveNumber);
        return true;
    }

    // Inventory must never call Resolve(), repair manifests or migrate a baseline.
    // The caller owns this short-lived, read-only shard cache.
    static bool InspectMapping(const std::wstring& root,const std::wstring& client,
            const std::wstring& logical,uint32_t index,ShardedBaselineIndex& shards,bool& mapped) {
        mapped=false;
        std::wstring path,key,manifest;std::string hex;
        if(!Paths(root,client,logical,path,key)||!StateManifestPath(path,key,manifest,hex))return false;
        Entries entries;
        for(auto p=std::filesystem::path(manifest);;p=p.parent_path()){
            const DWORD a=GetFileAttributesW(p.c_str());
            if(a!=INVALID_FILE_ATTRIBUTES&&(a&FILE_ATTRIBUTE_REPARSE_POINT))return false;
            if(p.filename()==L"versions")break;
            if(p==p.root_path())return false;
        }
        if(!Load(manifest,entries,hex,false))return false;
        for(const auto& e:entries)if(e.second==index){
            mapped=e.first!=LegacyId();
            return true;
        }
        if(!index&&entries.empty()){
            std::string id;
            if(!shards.InspectOnly(key,id))return false;
            mapped=!id.empty()&&id!=LegacyId();
        }
        return true;
    }
    // Only called by retention while the physical file is exclusively open
    // and the IP gate is held. Read existing mappings without reserving IDs.
    static bool ExistingPhysicalIdentity(const std::wstring& serverRoot,
            const std::wstring& clientRoot,const std::wstring& physical,
            std::string& identity) {
        identity.clear();
        const auto lookup=[&](const std::wstring& logical,uint32_t index,std::string& id) {
            std::lock_guard<std::mutex> lock(PathLock(serverRoot,clientRoot,logical));
            std::wstring indexPath,key,manifest;std::string keyHex,baseline;
            Entries entries;
            if(!Paths(serverRoot,clientRoot,logical,indexPath,key) ||
               !StateManifestPath(indexPath,key,manifest,keyHex) ||
               !ReadBaseline(indexPath,key,baseline,serverRoot) ||
               !Load(manifest,entries,keyHex,false))return false;
            // Old sidecars or half-adopted legacy manifests require normal
            // Resolve/reconciliation first. Never guess a deletion identity.
            if(!IsMissing(logical+L".fsync.versions"))return false;
            id.clear();
            for(const auto& e:entries)if(e.second==index)id=e.first;
            // A relay primary has no source generation suitable for a
            // retention tombstone, even when an old baseline still exists.
            if(id==kRelayPrimaryId)return false;
            if(index==0&&!baseline.empty() && !std::any_of(entries.begin(), entries.end(),
                [](const auto& e) {return Archived(e.second);})) {
                if(!id.empty()&&id!=baseline&&!SameReference(id,baseline))return false;
                if(id.empty())id=baseline;
            }
            if(!id.empty()&&!retention_history::ValidIdentity(id))return false;
            return true;
        };
        std::string direct,numbered;std::wstring logical;uint32_t index=0;
        if(!lookup(physical,0,direct))return false;
        if(retention_history::NumberedSource(physical,logical,index)&&
           !lookup(logical,index,numbered))return false;
        // A natural filename "A (1).txt" could overlap with a numbered
        // generation of A.txt. Do not retire an ambiguous mapping.
        if(!direct.empty()&&!numbered.empty())return false;
        identity=direct.empty()?numbered:direct;
        return !identity.empty();
    }
    // The legacy V4 chunk journal is metadata, not user data. Keep it in the
    // same private metadata hierarchy if the legacy handler is ever invoked.
    static bool JournalPath(const std::wstring& serverRoot,
                            const std::wstring& clientRoot,
                            const std::wstring& logical,
                            std::wstring& out,
                            const std::wstring& metadataClientRoot = L"") {
        std::wstring indexPath,key,manifest;
        std::string keyHex;
        if (!Paths(serverRoot,clientRoot,logical,indexPath,key,metadataClientRoot) ||
            !StateManifestPath(indexPath,key,manifest,keyHex)) return false;
        const auto slash=manifest.find_last_of(L"\\/");
        if (slash==std::wstring::npos) return false;
        const auto hashName=manifest.substr(slash+1);
        const auto prefix=hashName.substr(0,2);
        const auto clientState=indexPath.substr(0,indexPath.find_last_of(L"\\/"));
        out=clientState + L"\\journals\\" + prefix + L"\\" +
            hashName.substr(0,hashName.size()-5) + L".blocks";
        return true;
    }
    // Resume across sessions without creating a name in the client's data tree.
    // The two wire formats keep independent stages for the same destination.
    static bool TransferStagePath(const std::wstring& serverRoot,
                                  const std::wstring& clientRoot,
                                  const std::wstring& destination,
                                  const std::wstring& metadataClientRoot,
                                  bool delta, std::wstring& out) {
        std::wstring indexPath,key;
        if (!Paths(serverRoot,clientRoot,destination,indexPath,key,metadataClientRoot)) return false;
        // Include the complete source scope in the key without repeating
        // every WatchRoot component in the on-disk stage path.
        auto identity = Normalized(indexPath);
        identity.push_back(L'\0');
        identity += key;
        const auto keyHex = HexKey(identity);
        uint8_t sha[32]{};
        if (!Sha256::HashBuffer(keyHex.data(), keyHex.size(), sha)) return false;
        const auto hash = Utf8Ascii(Sha256ToHex(sha));
        out = serverRoot;
        if (out.back() != L'\\' && out.back() != L'/') out += L'\\';
        out += L".fsync_state\\transfer_stage\\" + hash.substr(0,2) + L"\\" +
               hash + (delta ? L".v5.tmp" : L".v4.tmp");
        return true;
    }
    // Reservations are serialized by per-logical-path striped locks.
    // ServerRoot and clientRoot must be trusted paths determined by handshake.
    static bool Resolve(const std::wstring& serverRoot, const std::wstring& clientRoot,
                        const std::wstring& logical, const std::string& identity,
                        VersionPlan& out,
                        const std::wstring& metadataClientRoot = L"") {
        if (!IsValidFileInstanceId(identity)) return false;
        std::lock_guard<std::mutex> guard(PathLock(serverRoot,clientRoot,logical));
        std::wstring indexPath,key,manifest;
        std::string keyHex;
        if (!Paths(serverRoot,clientRoot,logical,indexPath,key,metadataClientRoot) ||
            !StateManifestPath(indexPath,key,manifest,keyHex)) return false;
        std::string baselineId;
        if (!ReadBaseline(indexPath,key,baselineId,serverRoot)) return false;
        Entries entries;
        ArchiveIntent pending;
        if (!Load(manifest,entries,keyHex,false,&pending)) return false;
        if (pending.archiveNumber && !FinishArchive(serverRoot, logical, manifest, keyHex, entries, pending))
            return false;
        if (!MigrateLegacyVersions(serverRoot,logical,indexPath,key,manifest,keyHex,baselineId,entries)) return false;
        bool hasBaseline=!baselineId.empty();

        // A V5 legacy file may have been adopted (after checking SHA-256) just
        // before a crash; the baseline append succeeded but the manifest remove
        // didn't. Complete the clean-up idempotently on the next Resolve().
        if (entries.size()==2 && entries[0].first==LegacyId() && entries[0].second==0 &&
            entries[1].second!=0 && hasBaseline &&
            baselineId==entries[1].first && Exists(logical) &&
            !Exists(NumberedFilePath(logical,entries[1].second))) {
            if (!DeleteFileW(manifest.c_str()) && !IsMissing(manifest)) return false;
            entries.clear();
        }

        // Generation 0 from an old manifest can be collapsed to baseline.
        if (entries.size()==1 && entries[0].second==0 && entries[0].first!=kRelayPrimaryId &&
            !(hasBaseline&&entries[0].first!=baselineId&&SameReference(baselineId,entries[0].first))) {
            if (!hasBaseline) {
                if (!RecordBaseline(indexPath,key,entries[0].first,serverRoot) || !HideStateRoot(serverRoot)) return false;
                baselineId=entries[0].first; hasBaseline=true;
            }
            if (baselineId!=entries[0].first) return false;
            if (!DeleteFileW(manifest.c_str()) && !IsMissing(manifest)) return false;
            entries.clear();
        }

        if (entries.empty()) {
            /* baseline remains loaded */
            if (hasBaseline) {
                if (baselineId==identity) {
                    out=VersionPlan{};
                    out.identity=identity;
                    out.destination=logical;
                    out.destinationExisted=Exists(logical);
                    if (out.destinationExisted) out.base=logical;
                    return true;
                }
                // Client recreated the file while either peer was offline.
                entries.emplace_back(baselineId,0u);
            } else if (!Exists(logical)) {
                if (!RecordBaseline(indexPath,key,identity,serverRoot) || !HideStateRoot(serverRoot)) return false;
                out=VersionPlan{};
                out.identity=identity;
                out.destination=logical;
                return true;
            } else {
                // V5 data has no identity: reserve an alternative until SHA-256
                // verifies whether the existing file can be adopted safely.
                entries.emplace_back(LegacyId(),0u);
            }
        }

        auto current = std::find_if(entries.begin(), entries.end(),
            [&](const auto& entry) { return entry.first == identity && !Archived(entry.second); });
        const bool mainFree = std::any_of(entries.begin(), entries.end(),
            [](const auto& entry) { return Archived(entry.second); }) &&
            std::none_of(entries.begin(), entries.end(), [](const auto& entry) { return entry.second == 0; }) &&
            IsMissing(logical);
        uint32_t index = 0;
        std::wstring priorDestination;
        if (mainFree) {
            if (current != entries.end()) {
                priorDestination = Physical(logical, current->second);
                current->second = 0;
            } else {
                entries.emplace_back(identity, 0);
            }
            if (!Save(manifest, entries, keyHex)) return false;
        } else if (current != entries.end()) {
            index = current->second;
        } else {
            for (const auto& entry : entries)
                if (!Archived(entry.second)) index = (std::max)(index, entry.second);
            ++index;
            while (index < kArchiveOffset && !IsMissing(Physical(logical, index))) ++index;
            if (index >= kArchiveOffset) return false;
            entries.emplace_back(identity,index);
            if (!Save(manifest,entries,keyHex) || !HideStateRoot(serverRoot)) return false;
        }
        out=VersionPlan{};
        out.identity=identity;
        out.index=index;
        out.destination=NumberedFilePath(logical,index);
        out.destinationExisted=Exists(out.destination);
        out.legacyAdoption=index!=0 && !out.destinationExisted && !IsClientDeletedFileName(logical) &&
            entries.size()==2 && (entries[0].first==LegacyId() || SameReference(entries[0].first,identity)) &&
            entries[0].second==0 && entries[1].first==identity &&
            entries[1].second==index;
        if (out.destinationExisted) out.base=out.destination;
        else if (!priorDestination.empty() && Exists(priorDestination)) out.base = priorDestination;
        else {
            uint32_t latest=0;
            bool have=false;
            for (const auto& e : entries) {
                if (e.second==index) continue;
                const auto candidate=Physical(logical,e.second);
                if (Exists(candidate) && (!have || e.second>latest)) {
                    latest=e.second;have=true;
                }
            }
            if (have) out.base=Physical(logical,latest);
            else if (index && Exists(logical)) out.base=logical;
        }
        return true;
    }
    // Called ONLY after Server has verified the existing V5 file's SHA-256
    // equals the Client's identical source (never on a hash mismatch).
    static bool AdoptIdenticalLegacy(const std::wstring& serverRoot,
                                     const std::wstring& clientRoot,
                                     const std::wstring& logical,
                                     const std::string& identity,
                                     const std::wstring& metadataClientRoot = L"") {
        std::lock_guard<std::mutex> guard(PathLock(serverRoot,clientRoot,logical));
        std::wstring indexPath,key,manifest;
        std::string keyHex;
        if (!Paths(serverRoot,clientRoot,logical,indexPath,key,metadataClientRoot) ||
            !StateManifestPath(indexPath,key,manifest,keyHex)) return false;
        Entries entries;
        if (!Load(manifest,entries,keyHex,false) || entries.size()!=2 ||
            (entries[0].first!=LegacyId()&&!SameReference(entries[0].first,identity)) || entries[0].second!=0 ||
            entries[1].first!=identity || entries[1].second==0 ||
            !Exists(logical) || Exists(NumberedFilePath(logical,entries[1].second)))
            return false;
        if(entries[0].first!=LegacyId()){
            // Preserve the immutable baseline. Replace the active mapping only
            // after verified identical content, never on a different File ID.
            entries.resize(1);entries.front().first=identity;
            return Save(manifest,entries,keyHex);
        }
        if (!RecordBaseline(indexPath,key,identity,serverRoot) || !HideStateRoot(serverRoot)) return false;
        // A crash here is safe: Resolve() detects the adopted ID in baseline
        // and discards the stale V5 reservation without making A (1).
        return DeleteFileW(manifest.c_str())!=FALSE || IsMissing(manifest);
    }
};
}
