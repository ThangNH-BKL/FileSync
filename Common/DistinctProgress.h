#pragma once
// UI statistics only. One owner (the session thread), one tree per authenticated
// HostKey. Nothing in this index is evidence for a transfer, ACK or deletion.
// Each connection builds from the mandatory inventory, so there is no persistent
// per-file state to trust, migrate or replay after a crash.
#include "ClientConnectionInfo.h"
#include "Crypto.h"
#include "Util.h"
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <list>
#include <atomic>
#include <unordered_map>
#include <string>
#include <vector>
#include <utility>
#include <filesystem>

namespace fsyn {
class DistinctProgress {
    enum State : unsigned char { Removed, Pending, Verified, Updated, Skipped };
    struct Record {
        std::string key;
        std::array<char,40> generation{};
        uint64_t version=0; // child page for an internal separator
        State state=Removed;
        uint32_t physical=0;
        bool Matches(const std::string& id)const {
            return id.size()==generation.size() && !memcmp(id.data(),generation.data(),id.size());
        }
    };
    // Paged B+ tree. Children have inclusive lower bounds; the leftmost
    // separator is empty. Only a small LRU of pages is resident. An eviction
    // coalesces changes to an entire page in one write, never a per-ACK flush.
    static constexpr size_t PageSize=16384, Header=20, CachePages=24;
    struct Page {
        uint64_t number=0;
        bool leaf=true,dirty=true;
        size_t used=Header;
        std::vector<Record> items;
        size_t Bytes(const Record& r)const{return 2+r.key.size()+8+(leaf?45:0);}
        auto Lower(const std::string& k){
            return std::lower_bound(items.begin(),items.end(),k,
                [](const Record& r,const std::string& key){return r.key<key;});
        }
    };
    struct Fault{};
    static void Require(bool ok){if(!ok)throw Fault{};}
    // Loan additional pages only while physical memory has headroom.
    // Keep the original small window available even with hundreds of sources.
    static inline std::atomic<size_t> borrowed_{0};
    static constexpr size_t GlobalBonus=3072,PerSourceBonus=768;
    size_t bonus_=0;
    ULONGLONG retryGrowth_=0;
    const size_t maxBonus_;
    bool Grow(){
        if(bonus_>=maxBonus_||borrowed_.load()>=GlobalBonus)return false;
        if(GetTickCount64()<retryGrowth_)return false;
        MEMORYSTATUSEX m{};m.dwLength=sizeof(m);
        if(!GlobalMemoryStatusEx(&m)||m.dwMemoryLoad>=80||m.ullAvailPhys<512ull*1024*1024){retryGrowth_=GetTickCount64()+5000;return false;}
        auto room=(std::min)({size_t(32),maxBonus_-bonus_,GlobalBonus});
        auto old=borrowed_.load();
        while(old+room<=GlobalBonus){
            if(borrowed_.compare_exchange_weak(old,old+room)){bonus_+=room;return true;}
        }
        return false;
    }
    std::list<Page> cache_;
    std::unordered_map<uint64_t,std::list<Page>::iterator> resident_;
    std::wstring fileName_;
    HANDLE file_=INVALID_HANDLE_VALUE;
    uint64_t root_=0,pageCount_=0,serial_=0,writes_=0,reads_=0;
    bool healthy_=true;
    HostFileProgress counts_{0,0,true,true,0};

    void Seek(uint64_t number){
        LARGE_INTEGER pos{};pos.QuadPart=static_cast<LONGLONG>((number-1)*PageSize);
        Require(SetFilePointerEx(file_,pos,nullptr,FILE_BEGIN)!=FALSE);
    }
    void Store(const Page& p){
        if(file_==INVALID_HANDLE_VALUE){
            Require(!fileName_.empty());
            file_=CreateFileW(fileName_.c_str(),GENERIC_READ|GENERIC_WRITE|DELETE,0,nullptr,
                CREATE_NEW,FILE_ATTRIBUTE_TEMPORARY|FILE_FLAG_DELETE_ON_CLOSE|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
            Require(file_!=INVALID_HANDLE_VALUE);
        }
        if((writes_%128)==0){
            ULARGE_INTEGER available{};
            Require(GetDiskFreeSpaceExW(std::filesystem::path(fileName_).parent_path().c_str(),
                &available,nullptr,nullptr)&&available.QuadPart>128ull*1024*1024);
        }
        Require(p.used<=PageSize);
        std::array<unsigned char,PageSize> bytes{};
        size_t off=4;
        auto put=[&](const void* v,size_t n){
            Require(off+n<=bytes.size());memcpy(bytes.data()+off,v,n);off+=n;
        };
        const uint32_t leaf=p.leaf?1:0,used=static_cast<uint32_t>(p.used);
        put(&p.number,8);put(&leaf,4);put(&used,4);
        for(const auto& item:p.items){
            auto n=static_cast<uint16_t>(item.key.size());
            put(&n,2);put(item.key.data(),n);put(&item.version,8);
            if(p.leaf){put(item.generation.data(),40);put(&item.state,1);put(&item.physical,4);}
        }
        Require(off==p.used);
        const auto crc=Crc32(bytes.data()+4,PageSize-4);memcpy(bytes.data(),&crc,4);
        Seek(p.number);
        DWORD done=0;
        Require(WriteFile(file_,bytes.data(),PageSize,&done,nullptr)&&done==PageSize);
        ++writes_;
    }
    void Load(Page& p){
        std::array<unsigned char,PageSize> bytes;
        Seek(p.number);
        DWORD done=0;
        Require(ReadFile(file_,bytes.data(),PageSize,&done,nullptr)&&done==PageSize);
        ++reads_;
        uint32_t crc=0,leaf=0,used=0;uint64_t number=0;
        memcpy(&crc,bytes.data(),4);
        Require(crc==Crc32(bytes.data()+4,PageSize-4));
        size_t off=4;
        auto get=[&](void* v,size_t n){
            Require(off+n<=bytes.size());memcpy(v,bytes.data()+off,n);off+=n;
        };
        get(&number,8);get(&leaf,4);get(&used,4);
        Require(number==p.number&&leaf<=1&&used<=PageSize&&used>Header);
        p.leaf=leaf!=0;p.used=used;p.dirty=false;
        while(off<used){
            Record item;uint16_t n;
            get(&n,2);Require(n<=4096);item.key.resize(n);
            get(item.key.data(),n);get(&item.version,8);
            if(p.leaf){
                get(item.generation.data(),40);get(&item.state,1);get(&item.physical,4);
                Require(item.state<=Skipped&&!item.key.empty());
            }else Require(item.version&&item.version<=pageCount_);
            Require(p.items.empty()||p.items.back().key<item.key);
            p.items.push_back(std::move(item));
        }
        Require(off==used);
    }
    Page& Get(uint64_t number=0){
        if(number){
            auto found=resident_.find(number);
            if(found!=resident_.end()){
                cache_.splice(cache_.begin(),cache_,found->second);return cache_.front();
            }
        }
        if(cache_.size()>=CachePages+bonus_&&!Grow()){
            if(cache_.back().dirty)Store(cache_.back());
            resident_.erase(cache_.back().number);cache_.pop_back();
        }
        cache_.emplace_front();
        auto& page=cache_.front();page.number=number?number:++pageCount_;
        resident_.emplace(page.number,cache_.begin());
        if(number)Load(page);
        return page;
    }
    void Split(Page& node,std::vector<uint64_t>& parents){
        // Get() keeps the most recently visited node resident.
        auto& right=Get();
        right.leaf=node.leaf;
        size_t pos=0,left=Header;
        while(left<node.used/2)left+=node.Bytes(node.items.at(pos++));
        Require(pos<node.items.size());
        right.items.assign(std::make_move_iterator(node.items.begin()+pos),
                           std::make_move_iterator(node.items.end()));
        right.used+=node.used-left;
        node.used=left;node.items.resize(pos);node.dirty=true;
        Record separator;separator.key=right.items.front().key;separator.version=right.number;
        if(parents.empty()){
            Record lowest;lowest.version=node.number;
            auto& top=Get();top.leaf=false;root_=top.number;
            top.used+=top.Bytes(lowest)+top.Bytes(separator);
            top.items.push_back(std::move(lowest));top.items.push_back(std::move(separator));
        }else{
            auto& parent=Get(parents.back());parents.pop_back();
            parent.used+=parent.Bytes(separator);parent.dirty=true;
            parent.items.insert(parent.Lower(separator.key),std::move(separator));
            if(parent.used>PageSize)Split(parent,parents);
        }
    }
    static std::string Key(const std::string& path){
        auto w=Utf8ToWide(path);
        Require(!w.empty());
        std::replace(w.begin(),w.end(),L'/',L'\\');
        std::wstring upper(w.size()*3,L'\0');
        int n=LCMapStringW(LOCALE_INVARIANT,LCMAP_UPPERCASE,w.data(),static_cast<int>(w.size()),
                           upper.data(),static_cast<int>(upper.size()));
        Require(n>0);upper.resize(n);
        auto key=WideToUtf8(upper);Require(!key.empty()&&key.size()<=4096);
        return key;
    }
    void Transition(Record& r,State next){
        counts_.total-=r.state!=Removed;
        counts_.copied-=r.state==Verified||r.state==Updated;
        counts_.updated-=r.state==Updated;
        r.state=next;
        counts_.total+=next!=Removed;
        counts_.copied+=next==Verified||next==Updated;
        counts_.updated+=next==Updated;
    }
    enum Action { Inventory, Change, Remove, Finish, Skip, Expire };
    void Apply(const std::string& path,const std::string& id,Action op,uint64_t cutoff,bool changed,uint32_t physical){
        Require(op==Expire||id.size()==40);
        auto k=Key(path);
        std::vector<uint64_t> parents;
        if(!root_)root_=Get().number;
        auto number=root_;
        for(;;){
            auto& node=Get(number);
            auto it=node.Lower(k);
            if(!node.leaf){
                Require(parents.size()<20);
                parents.push_back(node.number);
                if(it==node.items.end()||it->key!=k){Require(it!=node.items.begin());--it;}
                number=it->version;continue;
            }
            if(it==node.items.end()||it->key!=k){
                if(op!=Inventory&&op!=Change)return;
                Record item;item.key=std::move(k);
                node.used+=node.Bytes(item);
                it=node.items.insert(it,std::move(item));
            }else if(op==Inventory)return; // a late snapshot must not supersede a live change
            if(op==Inventory||op==Change){
                it->version=++serial_;
                memcpy(it->generation.data(),id.data(),40);
                Transition(*it,Pending);
            }else if(op==Expire){
                if((it->state!=Verified&&it->state!=Updated)||it->physical!=physical)return;
                it->version=++serial_;
                Transition(*it,Skipped);
            }else{
                if(!it->Matches(id)||it->version>cutoff||it->state==Removed)return;
                if(op==Remove)Transition(*it,Removed);
                else if(it->state==Pending){
                    it->physical=physical;
                    Transition(*it,op==Skip?Skipped:changed?Updated:Verified);
                }
                else return;
            }
            node.dirty=true;
            if(node.used>PageSize)Split(node,parents);
            return;
        }
    }
    void Update(const std::string& path,const std::string& id,Action op,uint64_t cutoff=UINT64_MAX,bool changed=false,uint32_t physical=0)noexcept{
        if(!healthy_)return;
        try{Apply(path,id,op,cutoff,changed,physical);}
        catch(...){healthy_=false;Close();}
    }
public:
    explicit DistinctProgress(size_t maxBonus=PerSourceBonus):maxBonus_((std::min)(PerSourceBonus,maxBonus)){}
    DistinctProgress(const DistinctProgress&)=delete;
    ~DistinctProgress(){Close();}
    void Open(const std::filesystem::path& path)noexcept{
        // Never carry verified entries or page addresses into a replacement snapshot.
        Close();
        // A late ticket from a previous inventory cannot validate the replacement.
        ++serial_;
        root_=pageCount_=writes_=reads_=0;
        counts_={0,0,true,true,0};
        healthy_=true;
        try{fileName_=path.wstring()+L".counts";}catch(...){healthy_=false;}
    }
    void Close()noexcept{
        resident_.clear();cache_.clear();
        if(bonus_){borrowed_.fetch_sub(bonus_);bonus_=0;}
        if(file_!=INVALID_HANDLE_VALUE){CloseHandle(file_);file_=INVALID_HANDLE_VALUE;}
    }
    uint64_t Ticket()const noexcept{return serial_;}
    uint64_t PageWrites()const noexcept{return writes_;}
    uint64_t PageReads()const noexcept{return reads_;}
    bool Healthy()const noexcept{return healthy_;}
    HostFileProgress Snapshot(bool complete)const noexcept{
        if(!healthy_)return {};
        auto result=counts_;result.partial=!complete;return result;
    }
    void Discover(const std::string& p,const std::string& id)noexcept{Update(p,id,Inventory);}
    void Dirty(const std::string& p,const std::string& id)noexcept{Update(p,id,Change);}
    void Erase(const std::string& p,const std::string& id,uint64_t t=UINT64_MAX)noexcept{Update(p,id,Remove,t);}
    void VerifiedAt(const std::string& p,const std::string& id,uint64_t t,bool changed,uint32_t physical=0)noexcept{Update(p,id,Finish,t,changed,physical);}
    void Expired(const std::string& p,uint32_t physical)noexcept{Update(p,{},Expire,0,false,physical);}
    void Invalidate()noexcept{healthy_=false;Close();}
    void PolicySkip(const std::string& p,const std::string& id,uint64_t t)noexcept{Update(p,id,Skip,t);}
};
} // namespace fsyn
