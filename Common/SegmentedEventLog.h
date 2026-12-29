#pragma once
#include "LogFolderPolicy.h"
// V8.6.32: bounded disk-backed change-intent queue. The segment is its own
// authoritative E/A/D journal, so reclamation has no cross-file ACK dependency.
// Only the actor performs disk I/O. Network/watcher threads use a bounded
// mailbox and a hot window. Accepted mailbox entries are NOT durable until
// the actor flushes them; mandatory reconnect/startup inventory reconciles gaps.
#include "DurableEventLog.h"
#include "SafeDeferredSyncPolicy.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <thread>
#include <unordered_map>
#include <utility>
#include <stdexcept>
namespace fsyn {
class SegmentedEventLog {
    using Path=std::filesystem::path;
    using Legacy=DurableEventLog;
    using Clock=std::chrono::steady_clock;
public:
    static constexpr size_t kMaxPending=1000000, kSegmentRecords=2048, kHot=2048, kMailbox=2048, kMaxSegments=8192;
    static constexpr uint64_t kSegmentBytes=16ull*1024*1024, kMaxLogBytes=1024ull*1024*1024, kMailboxBytes=4ull*1024*1024, kBatchBytes=256ull*1024;
    struct Options {size_t maxPending=kMaxPending;uint64_t maxBytes=kMaxLogBytes;uint64_t minFree=512ull*1024*1024;};
    struct Item {uint64_t seq=0;FileEventMsg event{};uint64_t first=0,due=0;uint32_t attempts=0;};
    struct Stats {uint64_t pending=0,bytes=0,deferred=0,oldestSeconds=0,retries=0,flushes=0,records=0,reclaimed=0,compactions=0,rejected=0,hot=0,mailbox=0,segments=0;bool healthy=true,pressure=false;uint64_t diskFree=0,diskReserve=0;bool diskKnown=false;};
    explicit SegmentedEventLog(Path legacy):SegmentedEventLog(std::move(legacy),Options{}){}
    SegmentedEventLog(Path legacy,Options opt):legacy_(std::move(legacy)),dir_(legacy_.wstring()+L".seg32"),opt_(opt){}
    ~SegmentedEventLog(){Stop();}
    SegmentedEventLog(const SegmentedEventLog&)=delete;
    SegmentedEventLog& operator=(const SegmentedEventLog&)=delete;
    static uint64_t Now(){const auto n=std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();return n>0?static_cast<uint64_t>(n):1;}
    bool Open(){
        if(openedOnce_||worker_.joinable()||!opt_.maxPending||opt_.maxPending>kMaxPending||opt_.maxBytes<2*kSegmentBytes||opt_.maxBytes>kMaxLogBytes)return false;
        openedOnce_=true;
        try{
            std::error_code ec;std::filesystem::create_directories(dir_.parent_path(),ec);if(ec)return false;
            const bool exists=std::filesystem::exists(dir_,ec);if(ec)return false;
            if(!exists&&!Import())return false;
            if(!Ordinary(dir_,true))return false;
            if(!Ordinary(dir_/"FORMAT",false))return false;
            std::ifstream marker(dir_/"FORMAT",std::ios::binary);char sig[8]{};
            if(!marker.read(sig,8)||std::string(sig,8)!="FSYNQ032"||marker.peek()!=std::char_traits<char>::eof())return false;
            marker.close();
            for(auto it=std::filesystem::directory_iterator(dir_,ec);!ec&&it!=std::filesystem::directory_iterator();it.increment(ec)){
                if(it->path().extension()!=".seg")continue;
                if(!Ordinary(it->path(),false))return false;
                const auto name=it->path().stem().string();size_t used=0;const auto id=std::stoull(name,&used);
                if(!id||id>UINT32_MAX||used!=name.size()||std::to_string(id)!=name||summaries_.size()>=kMaxSegments)return false;
                Segment s;if(!ReadSegment(static_cast<uint32_t>(id),s))return false;
                PublishSegment(s);nextId_=(std::max)(nextId_,static_cast<uint64_t>(id)+1);
            }
            if(ec||total_>opt_.maxPending||bytes_>opt_.maxBytes)return false;
            // Unpublished temp from an interrupted append/compaction is not an
            // authoritative segment. Keep unknown files; only reclaim our exact
            // private filename after all published segments pass CRC checks.
            for(auto it=std::filesystem::directory_iterator(dir_,ec);!ec&&it!=std::filesystem::directory_iterator();it.increment(ec)){
                const auto p=it->path();if(p.extension()!=".writing"||p.stem().extension()!=".seg")continue;
                const auto name=p.stem().stem().string();if(name.empty()||name.find_first_not_of("0123456789")!=std::string::npos)continue;
                if(!Ordinary(p,false)||!std::filesystem::remove(p,ec)||ec)return false;
                recovered_.store(true);
            }
            if(ec||!SyncDir(dir_))return false;
            // After restart never append to an old segment; IDs remain unique
            // while any segment survives. Session sent state is never persisted.
            active_=0;cache_.reset();other_.reset();
            std::vector<uint32_t> empty;for(const auto& kv:summaries_)if(!kv.second.count)empty.push_back(kv.first);
            for(auto id:empty){auto* seg=Load(id);if(!seg||!Reclaim(*seg))return false;}
            PublishStats();healthy_.store(true);
            worker_=std::thread([this]{Run();});return true;
        }catch(...){healthy_.store(false);return false;}
    }
    void Stop(){
        {std::lock_guard<std::mutex> lock(mu_);stopping_=true;delivery_=false;}
        cv_.notify_all();if(worker_.joinable())worker_.join();
    }
    bool RecoveredTail()const{return recovered_.load();}
    bool Healthy()const{return healthy_.load();}
    void RequireReconciliation(){reconcile_.store(true);}
    // Only request a replacement inventory after capacity pressure clears;
    // a permanently failed queue is surfaced, not used to spin reconnects.
    bool ConsumeReconcileReady(){
        std::lock_guard<std::mutex> lock(mu_);
        if(!healthy_.load()||pressure_.load()||stats_.pending>(std::min)(uint64_t(128),static_cast<uint64_t>(opt_.maxPending/2))||staged_||!jobs_.empty()||!hot_.empty())return false;
        return reconcile_.exchange(false);
    }
    bool NeedsReconciliation()const{return reconcile_.load();}
    void BeginInventory(){reconcile_.exchange(false); /* new notifications after this point still set the flag */}
    bool Push(const FileEventMsg& ev){return Add(ev,0,0);}
    bool EnsureDeferred(const FileEventMsg& ev){
        std::lock_guard<std::mutex> lock(mu_);
        const auto& path=Target(ev);auto p=paths_.find(path);
        if(p!=paths_.end()){
            auto it=hot_.find(p->second);
            if(it!=hot_.end()&&it->second.phase!=Phase::Retiring)return DeferLocked(it);
        }
        if(deferredStaged_.count(path))return true;
        const auto cooldown=cooldowns_.find(path);if(cooldown!=cooldowns_.end()&&cooldown->second>Now())return true;
        return AddLocked(ev,Now()+safe_defer::RetrySeconds(1),1);
    }
    // A FILE_DEFERRED is not a commit. Keep the exact generation on disk,
    // but release the bounded delivery slot so unrelated paths can progress.
    bool DeferSent(const std::string& path,uint64_t through){
        std::lock_guard<std::mutex> lock(mu_);
        auto it=FindPath(path);
        if(!through||it==hot_.end()||it->first!=through||it->second.phase!=Phase::Sent)return true;
        return DeferLocked(it);
    }
    bool Defer(uint64_t seq){std::lock_guard<std::mutex> lock(mu_);auto it=hot_.find(seq);return it!=hot_.end()&&DeferLocked(it);}
    void ResetInflight(){
        std::lock_guard<std::mutex> lock(mu_);delivery_=false;ready_.clear();readyAge_.clear();readyRetry_.clear();
        for(auto it=hot_.begin();it!=hot_.end();){if(it->second.phase==Phase::Retiring)++it;else{paths_.erase(Target(it->second.item.event));it=hot_.erase(it);}}
        rescan_.store(true);cv_.notify_one();
    }
    void EnableDelivery(){std::lock_guard<std::mutex> lock(mu_);delivery_=true;rescan_.store(true);cv_.notify_one();}
    std::vector<Item> UnsentBatch(size_t maxCount){
        std::lock_guard<std::mutex> lock(mu_);std::vector<Item> out;
        if(!delivery_||!healthy_.load())return out;
        maxCount=(std::min)(maxCount,size_t(32));out.reserve(maxCount);
        while(out.size()<maxCount&&!ready_.empty()){
            const auto now=Now();uint64_t seq=*ready_.begin();
            if(!readyRetry_.empty()&&sendTurns_%4==0)seq=readyRetry_.begin()->second;
            else if(!readyAge_.empty()&&now>=readyAge_.begin()->first&&now-readyAge_.begin()->first>=300)seq=readyAge_.begin()->second;
            auto& h=hot_.at(seq);EraseReady(h.item);++sendTurns_;
            h.phase=Phase::Offered;out.push_back(h.item);
        }
        return out;
    }
    void MarkSent(uint64_t seq,const std::string& identity){
        std::lock_guard<std::mutex> lock(mu_);auto it=hot_.find(seq);
        if(it!=hot_.end()&&it->second.phase==Phase::Offered){it->second.phase=Phase::Sent;it->second.identity=identity;}
    }
    uint64_t CaptureSentThrough(const std::string& path)const{
        std::lock_guard<std::mutex> lock(mu_);auto it=FindPath(path);
        return it!=hot_.end()&&it->second.phase==Phase::Sent&&!it->second.identity.empty()?it->first:0;
    }
    bool AckCommittedThrough(const std::string& path,uint64_t through){
        std::lock_guard<std::mutex> lock(mu_);auto it=FindPath(path);
        if(it==hot_.end()||it->second.phase!=Phase::Sent||!through||it->first!=through||it->second.identity.empty())return true;
        return RetireLocked(it,'A',0,0);
    }
    bool AckSkippedGeneration(const std::string& path,const std::string& id,bool* removed=nullptr){
        std::lock_guard<std::mutex> lock(mu_);if(removed)*removed=false;if(id.size()!=40)return false;
        auto it=FindPath(path);if(it==hot_.end()||it->second.phase!=Phase::Sent||it->second.identity!=id)return true;
        if(!RetireLocked(it,'A',0,0))return false;
        if(removed)*removed=true;
        return true;
    }
    bool AckArchived(const FileEventMsg& event) {
        std::lock_guard<std::mutex> lock(mu_);
        const auto it = FindPath(Target(event));
        if (it == hot_.end() || it->second.phase != Phase::Sent ||
            it->second.identity != event.instanceId) return true;
        return RetireLocked(it, 'A', 0, 0);
    }
    bool AckMissing(uint64_t seq){
        std::lock_guard<std::mutex> lock(mu_);auto it=hot_.find(seq);
        return it!=hot_.end()&&it->second.phase==Phase::Offered&&RetireLocked(it,'A',0,0);
    }
    size_t Size()const{std::lock_guard<std::mutex> lock(mu_);return static_cast<size_t>(stats_.pending)+staged_;}
    Stats GetStats()const{
        std::lock_guard<std::mutex> lock(mu_);auto s=stats_;s.pending+=staged_;s.hot=hot_.size();s.mailbox=staged_;
        s.healthy=healthy_.load();s.pressure=pressure_.load();s.rejected=rejected_.load();
        s.diskKnown=diskValid_&&Clock::now()-diskSampleAt_<std::chrono::seconds(180);
        if(s.diskKnown){s.diskFree=diskFree_;s.diskReserve=diskReserve_;}
        uint64_t first=oldest_;if(!jobs_.empty()&&jobs_.front().op=='E')first=first?(std::min)(first,jobs_.front().item.first):jobs_.front().item.first;
        const auto now=Now();s.oldestSeconds=first&&now>first?now-first:0;return s;
    }
private:
    enum class Phase {Ready,Offered,Sent,Retiring};
    struct Hot {Item item;Phase phase=Phase::Ready;std::string identity;};
    struct Job {char op='E';Item item;uint64_t charge=0;};
    struct Segment {uint32_t id=0,high=0;uint64_t bytes=0,dead=0;std::map<uint64_t,Item> live;};
    struct Summary {uint64_t bytes=0,count=0,deferred=0,oldest=0,retries=0;Clock::time_point scan{};};
    using HotMap=std::map<uint64_t,Hot>;
    static std::string Target(const FileEventMsg& e){return log_folder::EventQueueKey(e);}
    HotMap::iterator FindPath(const std::string& p){auto it=paths_.find(p);return it==paths_.end()?hot_.end():hot_.find(it->second);}
    HotMap::const_iterator FindPath(const std::string& p)const{auto it=paths_.find(p);return it==paths_.end()?hot_.end():hot_.find(it->second);}
    bool Add(const FileEventMsg& e,uint64_t due,uint32_t tries){std::lock_guard<std::mutex> lock(mu_);return AddLocked(e,due,tries);}
    bool AddLocked(const FileEventMsg& e,uint64_t due,uint32_t tries){
        const uint64_t charge=256ull+e.relPath.size()*2ull+e.newRelPath.size()*2ull+e.instanceId.size();
        const auto action=static_cast<unsigned>(e.action);
        if(stopping_||!healthy_.load()||action<1||action>4||e.relPath.empty()||e.relPath.size()>1024||e.newRelPath.size()>1024||e.instanceId.size()>40){
            reconcile_.store(true);++rejected_;return false;
        }
        // Only coalesce entries not yet handed to the writer. Never replace a
        // persisted/inflight sequence: a newer update needs its own ACK.
        auto prior=stageByPath_.find(Target(e));
        if(prior!=stageByPath_.end()){
            auto& j=*prior->second;if(stagedBytes_-j.charge+charge>kMailboxBytes){reconcile_.store(true);++rejected_;return false;}
            stagedBytes_=stagedBytes_-j.charge+charge;j.charge=charge;j.item.event=e;
            j.item.due=(std::max)(j.item.due,due);j.item.attempts=(std::max)(j.item.attempts,tries);
            if(j.item.attempts)deferredStaged_.insert(Target(e));
            return true;
        }
        if(stats_.pending+staged_>=opt_.maxPending)pressure_.store(true);
        if(pressure_.load()||staged_>=kMailbox||stagedBytes_+charge>kMailboxBytes){reconcile_.store(true);++rejected_;cv_.notify_one();return false;}
        jobs_.push_back({'E',{0,e,Now(),due,tries},charge});stageByPath_.emplace(Target(e),&jobs_.back());++staged_;stagedBytes_+=charge;
        if(tries)deferredStaged_.insert(Target(e));
        cv_.notify_one();return true;
    }
    void EraseReady(const Item& i){ready_.erase(i.seq);readyAge_.erase({i.first,i.seq});if(i.attempts)readyRetry_.erase({i.due,i.seq});}
    bool DeferLocked(HotMap::iterator it){
        if(it->second.phase==Phase::Retiring)return false;
        const auto tries=(std::min)(safe_defer::kMaxAttempts,it->second.item.attempts+1);
        return RetireLocked(it,'D',Now()+safe_defer::RetrySeconds(tries),tries);
    }
    bool RetireLocked(HotMap::iterator it,char op,uint64_t due,uint32_t tries){
        if(!healthy_.load()||stopping_||it->second.phase==Phase::Retiring)return false;
        Item item{};item.seq=it->first;item.due=due;item.attempts=tries;
        const auto& path=Target(it->second.item.event);
        if(op=='D'){
            if(cooldowns_.size()>=kHot&&!cooldowns_.count(path))cooldowns_.erase(cooldowns_.begin());
            cooldowns_[path]=due;
        }else cooldowns_.erase(path);
        jobs_.push_back({op,std::move(item),0});EraseReady(it->second.item);it->second.phase=Phase::Retiring;cv_.notify_one();return true;
    }
    static bool Ordinary(const Path& p,bool dir){
#ifdef _WIN32
        const DWORD a=GetFileAttributesW(p.c_str());return a!=INVALID_FILE_ATTRIBUTES&&!(a&FILE_ATTRIBUTE_REPARSE_POINT)&&bool(a&FILE_ATTRIBUTE_DIRECTORY)==dir;
#else
        std::error_code ec;const auto s=std::filesystem::symlink_status(p,ec);return !ec&&(dir?std::filesystem::is_directory(s):std::filesystem::is_regular_file(s));
#endif
    }
    static bool SyncDir(const Path& p){
#ifdef _WIN32
        (void)p;return true; // publication uses MoveFileExW WRITE_THROUGH
#else
        const int fd=open(p.c_str(),O_RDONLY|O_DIRECTORY);if(fd<0)return false;const bool ok=fsync(fd)==0;close(fd);return ok;
#endif
    }
    static bool Rename(const Path& from,const Path& to,bool replace){
#ifdef _WIN32
        return MoveFileExW(from.c_str(),to.c_str(),MOVEFILE_WRITE_THROUGH|(replace?MOVEFILE_REPLACE_EXISTING:0))!=FALSE;
#else
        std::error_code ec;if(!replace&&std::filesystem::exists(to,ec))return false;if(ec)return false;
        std::filesystem::rename(from,to,ec);return !ec&&SyncDir(to.parent_path());
#endif
    }
    static bool SyncFile(const Path& p){
#ifdef _WIN32
        HANDLE h=CreateFileW(p.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(h==INVALID_HANDLE_VALUE)return false;
        const bool ok=FlushFileBuffers(h)!=FALSE;CloseHandle(h);return ok;
#else
        const int fd=open(p.c_str(),O_WRONLY);if(fd<0)return false;const bool ok=fsync(fd)==0;close(fd);return ok;
#endif
    }
    Path Name(uint32_t id)const{return dir_/(std::to_string(id)+".seg");}
    static std::vector<uint8_t> Header(const Segment& s){
        const char sig[]="FSYNS032";std::vector<uint8_t> b(sig,sig+8);Legacy::Put32(b,s.id);Legacy::Put32(b,s.high);Legacy::Put32(b,Legacy::Crc(b.data(),b.size()));return b;
    }
    static std::vector<uint8_t> EventRecord(const Item& i){
        std::vector<uint8_t> b;Legacy::Put64(b,i.first);Legacy::Put64(b,i.due);Legacy::Put32(b,i.attempts);
        const auto e=Legacy::Encode(i.event);if(e.empty())return {};b.insert(b.end(),e.begin(),e.end());return Legacy::RecordBytes('E',i.seq,b);
    }
    static std::vector<uint8_t> ControlRecord(const Job& j){
        std::vector<uint8_t> b;if(j.op=='D'){Legacy::Put64(b,j.item.due);Legacy::Put32(b,j.item.attempts);}return Legacy::RecordBytes(j.op,j.item.seq,b);
    }
    bool ReadSegment(uint32_t id,Segment& s){
        s={};s.id=id;const auto file=Name(id);if(!Ordinary(file,false))return false;
        std::error_code ec;const auto size=std::filesystem::file_size(file,ec);if(ec||size<20||size>kSegmentBytes)return false;
        std::ifstream in(file,std::ios::binary);uint8_t hdr[20]{};
        if(!in.read(reinterpret_cast<char*>(hdr),20)||std::string(reinterpret_cast<char*>(hdr),8)!="FSYNS032"||Legacy::Read32(hdr+8)!=id||Legacy::Read32(hdr+16)!=Legacy::Crc(hdr,16))return false;
        s.high=Legacy::Read32(hdr+12);if(s.high>kSegmentRecords)return false;
        uint64_t valid=20,lastEvent=0;bool torn=false;
        while(valid<size){
            uint8_t h[17]{};if(!in.read(reinterpret_cast<char*>(h),17)){
                if(in.eof()&&!in.bad()&&in.gcount()>0&&(h[0]=='E'||h[0]=='A'||h[0]=='D')){torn=true;break;}return false;
            }
            const char op=char(h[0]);const auto seq=Legacy::Read64(h+1);const auto length=Legacy::Read32(h+9);
            const auto local=static_cast<uint32_t>(seq);
            if((seq>>32)!=id||!local||local>kSegmentRecords||length>8192||(op!='E'&&op!='A'&&op!='D')||(op=='A'&&length)||(op=='D'&&length!=12)||(op=='E'&&length<43))return false;
            std::vector<uint8_t> b(length);if(length&&!in.read(reinterpret_cast<char*>(b.data()),length)){if(in.eof()&&!in.bad()){torn=true;break;}return false;}
            std::vector<uint8_t> crc(h,h+13);crc.insert(crc.end(),b.begin(),b.end());if(Legacy::Crc(crc.data(),crc.size())!=Legacy::Read32(h+13))return false;
            if(op=='E'){
                Item i;i.seq=seq;i.first=Legacy::Read64(b.data());i.due=Legacy::Read64(b.data()+8);i.attempts=Legacy::Read32(b.data()+16);
                if(seq<=lastEvent||!i.first||i.attempts>safe_defer::kMaxAttempts||(!i.attempts&&i.due)||!Legacy::Decode(std::vector<uint8_t>(b.begin()+20,b.end()),i.event))return false;
                lastEvent=seq;s.high=(std::max)(s.high,local);if(!s.live.emplace(seq,std::move(i)).second)return false;
            }else{
                auto it=s.live.find(seq);if(it==s.live.end())return false;
                if(op=='A'){s.live.erase(it);++s.dead;}
                else{const auto due=Legacy::Read64(b.data());const auto tries=Legacy::Read32(b.data()+8);if(!due||!tries||tries>safe_defer::kMaxAttempts||tries<it->second.attempts)return false;it->second.due=due;it->second.attempts=tries;}
            }
            valid+=17ull+length;
        }
        in.close();if(torn){std::filesystem::resize_file(file,valid,ec);if(ec||!SyncFile(file))return false;recovered_.store(true);}
        s.bytes=valid;return true;
    }
    void PublishSegment(const Segment& s){
        auto& x=summaries_[s.id];total_-=x.count;bytes_-=x.bytes;x={};x.bytes=s.bytes;x.count=s.live.size();
        uint64_t earliest=0;bool ready=false;const auto now=Now();
        for(const auto& kv:s.live){const auto& i=kv.second;if(i.attempts)++x.deferred;x.retries+=i.attempts;if(!x.oldest||i.first<x.oldest)x.oldest=i.first;
            if(i.due<=now)ready=true;else earliest=earliest?(std::min)(earliest,i.due):i.due;}
        if(!ready&&earliest)x.scan=Clock::now()+std::chrono::seconds((std::min)(uint64_t(300),earliest-now));
        total_+=x.count;bytes_+=x.bytes;
    }
    Segment* Load(uint32_t id){
        if(cache_&&cache_->id==id)return cache_.get();
        if(other_&&other_->id==id){cache_.swap(other_);return cache_.get();}
        other_.reset(); // never decode a third segment, even transiently
        auto next=std::make_unique<Segment>();if(!ReadSegment(id,*next))return nullptr;other_=std::move(cache_);cache_=std::move(next);return cache_.get();
    }
    bool WriteNew(const Path& file,const std::vector<uint8_t>& data,bool replace){
        const auto tmp=Path(file.wstring()+L".writing");std::error_code ec;
        const auto status=std::filesystem::symlink_status(tmp,ec);
        if(ec&&ec!=std::errc::no_such_file_or_directory)return false;
        if(std::filesystem::exists(status)&&!Ordinary(tmp,false))return false;
        if(!Legacy::WriteSynced(tmp,data,false))return false;
        ++flushes_;return Rename(tmp,file,replace);
    }
    bool Append(Segment& s,const std::vector<uint8_t>& data,size_t records){
        if(data.empty()||s.bytes+data.size()>kSegmentBytes)return false;
        if(s.bytes){if(!Ordinary(Name(s.id),false)||!Legacy::WriteSynced(Name(s.id),data,true))return false;++flushes_;s.bytes+=data.size();}
        else{auto header=Header(s);header.insert(header.end(),data.begin(),data.end());if(!WriteNew(Name(s.id),header,false))return false;s.bytes=header.size();}
        records_+=records;PublishSegment(s);return true;
    }
    bool Compact(Segment& s){
        // A single bounded segment, not the entire queue. Publish replacement
        // only after flush; every surviving sequence and age remains identical.
        auto b=Header(s);for(const auto& kv:s.live){auto r=EventRecord(kv.second);if(r.empty())return false;b.insert(b.end(),r.begin(),r.end());}
        if(b.size()>kSegmentBytes||!WriteNew(Name(s.id),b,true))return false;
        s.bytes=b.size();s.dead=0;++compactions_;PublishSegment(s);return true;
    }
    bool Reclaim(Segment& s){
        if(!s.live.empty())return true;
        const auto id=s.id;std::error_code ec;if(!std::filesystem::remove(Name(id),ec)||ec)return false;
        if(!SyncDir(dir_))return false;
        bytes_-=s.bytes;summaries_.erase(id);if(active_==id)active_=0;++reclaimed_;cache_.reset();return true;
    }
    uint64_t DiskReserve(uint64_t capacity)const{
        return (std::max)(opt_.minFree,(std::min)(uint64_t(2ull*1024*1024*1024),capacity/20));
    }
    void SampleDisk(){
        const auto now=Clock::now();
        if(now<nextDiskSample_)return;
        nextDiskSample_=now+std::chrono::seconds(60);
        std::error_code ec;const auto sp=std::filesystem::space(dir_,ec);
        // No filesystem calls while holding the network-facing queue mutex.
        std::lock_guard<std::mutex> lock(mu_);
        diskValid_=!ec&&sp.capacity!=static_cast<uintmax_t>(-1)&&sp.available!=static_cast<uintmax_t>(-1);
        diskSampleAt_=Clock::now();
        diskFree_=diskValid_?static_cast<uint64_t>(sp.available):0;
        diskReserve_=diskValid_?DiskReserve(static_cast<uint64_t>(sp.capacity)):0;
        if(!diskReserve_)diskValid_=false;
    }
    bool SpaceFor(uint64_t n,bool control){
        std::error_code ec;const auto sp=std::filesystem::space(dir_,ec);if(ec)return false;
        const auto reserve=control?uint64_t(1024*1024):DiskReserve(static_cast<uint64_t>(sp.capacity));
        // Keep one segment of quota available for copy/replace and ACK traffic.
        return sp.available>=reserve&&n<=sp.available-reserve&&bytes_<=opt_.maxBytes&&n<=opt_.maxBytes-bytes_&&(control||bytes_+n<=opt_.maxBytes-kSegmentBytes);
    }
    uint64_t EventBudget(){
        std::error_code ec;const auto sp=std::filesystem::space(dir_,ec);if(ec)return 0;
        const auto reserve=DiskReserve(static_cast<uint64_t>(sp.capacity));
        if(sp.available<=reserve||bytes_>=opt_.maxBytes-kSegmentBytes)return 0;
        return (std::min)(static_cast<uint64_t>(sp.available-reserve),opt_.maxBytes-kSegmentBytes-bytes_);
    }
    void Reject(size_t n=1){rejected_.fetch_add(n);reconcile_.store(true);pressure_.store(true);}
    bool ApplyEvents(const std::vector<Job>& list,bool importing=false){
        size_t i=0;while(i<list.size()){
            if(active_&&summaries_.count(active_)&&!Load(active_))return false;
            if(!active_||!summaries_.count(active_)||cache_->high>=kSegmentRecords){
                if(nextId_>UINT32_MAX||summaries_.size()>=kMaxSegments){if(importing)return false;Reject(list.size()-i);return true;}
                other_=std::move(cache_);cache_=std::make_unique<Segment>();active_=static_cast<uint32_t>(nextId_++);cache_->id=active_;
            }
            auto& s=*cache_;std::vector<uint8_t> data;size_t n=0;
            const uint64_t budget=EventBudget();
            while(i<list.size()&&s.high<kSegmentRecords&&total_+n<opt_.maxPending){
                Item item=list[i].item;item.seq=(uint64_t(s.id)<<32)|(s.high+1);auto r=EventRecord(item);if(r.empty())return false;
                if(n&&data.size()+r.size()>kBatchBytes)break;
                if(data.size()+r.size()+(s.bytes?0:20)>budget){if(importing)return false;Reject();++i;continue;}
                ++s.high;s.live.emplace(item.seq,std::move(item));data.insert(data.end(),r.begin(),r.end());++i;++n;
            }
            if(n){if(!Append(s,data,n))return false;}
            if(i<list.size()&&total_>=opt_.maxPending){if(importing)return false;Reject(list.size()-i);return true;}
            if(s.high>=kSegmentRecords)active_=0;
        }return true;
    }
    bool ApplyControls(const std::vector<Job>& list){
        std::map<uint32_t,std::vector<const Job*>> groups;for(const auto& j:list)groups[static_cast<uint32_t>(j.item.seq>>32)].push_back(&j);
        for(const auto& group:groups){
            auto* s=Load(group.first);if(!s)return false;std::vector<uint8_t> data;
            if(s->bytes>=kSegmentBytes-kBatchBytes){if(!SpaceFor(kSegmentBytes,true)||!Compact(*s))return false;}
            for(const auto* j:group.second){auto it=s->live.find(j->item.seq);if(it==s->live.end())return false;
                auto r=ControlRecord(*j);data.insert(data.end(),r.begin(),r.end());
                if(j->op=='A'){s->live.erase(it);++s->dead;}else{it->second.due=j->item.due;it->second.attempts=j->item.attempts;}
            }
            if(!SpaceFor(data.size(),true)||!Append(*s,data,group.second.size()))return false;
            if(s->live.empty()){if(!Reclaim(*s))return false;}
            else if((s->bytes>=8ull*1024*1024||(s->dead>=512&&s->live.size()*3<=s->dead))&&SpaceFor(kSegmentBytes,true)){
                if(!Compact(*s))return false;
            }
            // No disk I/O under the network-facing lock. Retire only after
            // the exact ACK/defer record is flushed; replay on uncertain failure.
            std::lock_guard<std::mutex> lock(mu_);for(const auto* j:group.second){auto it=hot_.find(j->item.seq);if(it!=hot_.end()){paths_.erase(Target(it->second.item.event));hot_.erase(it);}}
        }return true;
    }
    void PublishStats(const std::vector<Job>* completed=nullptr){
        Stats s;s.pending=total_;s.bytes=bytes_;s.flushes=flushes_;s.records=records_;s.reclaimed=reclaimed_;s.compactions=compactions_;s.segments=summaries_.size();uint64_t oldest=0;
        for(const auto& kv:summaries_){const auto& x=kv.second;s.deferred+=x.deferred;s.retries+=x.retries;if(x.oldest&&(!oldest||x.oldest<oldest))oldest=x.oldest;}
        std::lock_guard<std::mutex> lock(mu_);stats_=s;oldest_=oldest;
        if(completed)for(const auto& j:*completed){--staged_;stagedBytes_-=j.charge;if(j.item.attempts)deferredStaged_.erase(Target(j.item.event));}
    }
    void Prefetch(){
        if(rescan_.exchange(false)){scanCursor_=0;for(auto& kv:summaries_)kv.second.scan={};}
        {std::lock_guard<std::mutex> lock(mu_);if(!delivery_||hot_.size()>=kHot||stopping_)return;}
        const auto tick=Clock::now();
        auto pick=summaries_.end();
        auto start=summaries_.lower_bound(scanCursor_);
        for(auto it=start;it!=summaries_.end();++it)if(it->second.count&&it->second.scan<=tick){pick=it;break;}
        if(pick==summaries_.end())for(auto it=summaries_.begin();it!=start;++it)if(it->second.count&&it->second.scan<=tick){pick=it;break;}
        if(pick==summaries_.end())return;
        scanCursor_=pick->first==UINT32_MAX?0:pick->first+1;
        auto* s=Load(pick->first);if(!s)throw std::runtime_error("segment read failed");
        const auto now=Now();uint64_t earliest=0;bool blocked=false;
        std::lock_guard<std::mutex> lock(mu_);if(!delivery_||stopping_)return;
        // Round-robin eligible segments; within each, alternate a due retry with ordinary
        // FIFO work. Ineligible/locked paths never consume hot slots.
        std::vector<const Item*> due,normal;due.reserve(s->live.size());normal.reserve(s->live.size());
        for(auto it=cooldowns_.begin();it!=cooldowns_.end();){if(it->second<=now)it=cooldowns_.erase(it);else ++it;}
        for(const auto& kv:s->live){const auto& i=kv.second;uint64_t dueAt=i.due;
            const auto cooldown=cooldowns_.find(Target(i.event));if(cooldown!=cooldowns_.end())dueAt=(std::max)(dueAt,cooldown->second);
            if(dueAt>now){earliest=earliest?(std::min)(earliest,dueAt):dueAt;continue;}
            if(hot_.count(i.seq)||paths_.count(Target(i.event))){blocked=true;continue;}
            (i.attempts?due:normal).push_back(&i);
        }
        std::sort(due.begin(),due.end(),[](const Item* a,const Item* b){return a->due!=b->due?a->due<b->due:a->seq<b->seq;});
        size_t a=0,b=0,offered=0;while((a<due.size()||b<normal.size())&&hot_.size()<kHot&&offered<128){
            const Item* i=(a<due.size()&&(b>=normal.size()||offered%4==0))?due[a++]:normal[b++];
            if(paths_.count(Target(i->event))){blocked=true;continue;}
            hot_.emplace(i->seq,Hot{*i,Phase::Ready,{}});paths_.emplace(Target(i->event),i->seq);ready_.insert(i->seq);
            readyAge_.insert({i->first,i->seq});if(i->attempts)readyRetry_.insert({i->due,i->seq});++offered;
        }
        if(a<due.size()||b<normal.size())pick->second.scan=tick;
        else if(blocked)pick->second.scan=tick+std::chrono::seconds(2);
        else if(earliest)pick->second.scan=tick+std::chrono::seconds((std::min)(uint64_t(300),earliest-now));
        else pick->second.scan=tick+std::chrono::seconds(2);
    }
    bool Import(){
        const Path final=dir_,tmp=Path(dir_.wstring()+L".importing");std::error_code ec;
        // Import never consumes the legacy WAL. A crash before the atomic
        // directory rename leaves only a private, unpublished copy. Preserve
        // it for diagnosis and rebuild from the authoritative WAL.
        if(std::filesystem::exists(tmp,ec)){
            if(ec||!Ordinary(tmp,true))return false;
            const bool legacyExists=std::filesystem::exists(legacy_,ec);
            if(ec||(legacyExists&&!Ordinary(legacy_,false)))return false;
            if(!legacyExists){
                // A fresh empty queue can only have written FORMAT. Never
                // abandon a segment when its authoritative WAL is missing.
                for(const auto& file:std::filesystem::directory_iterator(tmp))
                    if(file.path().filename()!="FORMAT"||!Ordinary(file.path(),false))return false;
            }
            const Path backup(tmp.wstring()+L".interrupted."+std::to_wstring(
                std::chrono::steady_clock::now().time_since_epoch().count()));
            if(!Rename(tmp,backup,false))return false;
            recovered_.store(true);
        }
        if(ec||!std::filesystem::create_directory(tmp,ec)||ec)return false;
        dir_=tmp;
        if(std::filesystem::exists(legacy_,ec)){
            if(ec||!Ordinary(legacy_,false))return false;
            Legacy legacy(legacy_);if(!legacy.Open())return false;
            const auto& old=legacy.pending_;std::vector<Job> batch;batch.reserve(256);
            for(const auto& i:old){batch.push_back({'E',{0,i.event,Now(),0,0},0});if(batch.size()==256){if(!ApplyEvents(batch,true))return false;batch.clear();}}
            if(!batch.empty()&&!ApplyEvents(batch,true))return false;
            if(legacy.RecoveredTail())recovered_.store(true);
        }else if(ec)return false;
        const char sig[]="FSYNQ032";if(!Legacy::WriteSynced(dir_/"FORMAT",std::vector<uint8_t>(sig,sig+8),false)||!SyncDir(dir_))return false;
        if(!Rename(tmp,final,false))return false;
        dir_=final;cache_.reset();other_.reset();summaries_.clear();total_=bytes_=0;active_=0;nextId_=1;return true;
    }
    void Run(){
        try{
#ifdef _WIN32
            SetThreadPriority(GetCurrentThread(),THREAD_MODE_BACKGROUND_BEGIN);
#endif
            for(;;){
                SampleDisk();
                std::vector<Job> batch;batch.reserve(256);
                {
                    std::unique_lock<std::mutex> lock(mu_);
                    if(!stopping_&&jobs_.empty()){
                        const bool prefetch=delivery_&&hot_.size()<kHot&&stats_.pending>hot_.size();
                        if(!prefetch&&!pressure_.load())cv_.wait_until(lock,nextDiskSample_,[&]{return stopping_||!jobs_.empty()||rescan_.load();});
                        else cv_.wait_for(lock,prefetch?std::chrono::milliseconds(100):std::chrono::milliseconds(1000));
                    }
                    if(!stopping_&&!jobs_.empty()&&jobs_.size()<256)cv_.wait_for(lock,std::chrono::milliseconds(100),[&]{return stopping_||jobs_.size()>=256;});
                    if(stopping_&&jobs_.empty())break;
                    uint64_t bytes=0;while(!jobs_.empty()&&batch.size()<256){const auto& ev=jobs_.front().item.event;const uint64_t encoded=jobs_.front().op=='E'?60ull+ev.relPath.size()+ev.newRelPath.size()+ev.instanceId.size():29ull;
                        if(!batch.empty()&&bytes+encoded>kBatchBytes)break;
                        bytes+=encoded;if(jobs_.front().op=='E')stageByPath_.erase(Target(jobs_.front().item.event));
                        batch.push_back(std::move(jobs_.front()));jobs_.pop_front();}
                }
                std::vector<Job> adds,controls;adds.reserve(batch.size());controls.reserve(batch.size());
                for(auto& j:batch)(j.op=='E'?adds:controls).push_back(std::move(j));
                if(!controls.empty()&&!ApplyControls(controls))throw std::runtime_error("ACK/defer journal failure");
                if(!adds.empty()&&!ApplyEvents(adds))throw std::runtime_error("event journal failure");
                if(!batch.empty())PublishStats(&adds);
                if(pressure_.load()&&total_<opt_.maxPending&&summaries_.size()<kMaxSegments&&SpaceFor(kBatchBytes,false))pressure_.store(false);
                Prefetch();
            }
#ifdef _WIN32
            SetThreadPriority(GetCurrentThread(),THREAD_MODE_BACKGROUND_END);
#endif
        }catch(...){healthy_.store(false);reconcile_.store(true);}
    }
    // Sample cache is independent of PublishStats; sample only on the WAL actor.
    Clock::time_point nextDiskSample_{},diskSampleAt_{};
    uint64_t diskFree_=0,diskReserve_=0;bool diskValid_=false;
    Path legacy_,dir_;Options opt_;
    mutable std::mutex mu_;std::condition_variable cv_;std::thread worker_;bool stopping_=false,delivery_=false,openedOnce_=false;
    std::deque<Job> jobs_;std::unordered_map<std::string,Job*> stageByPath_;std::unordered_map<std::string,uint64_t> cooldowns_;size_t staged_=0;uint64_t stagedBytes_=0;std::set<std::string> deferredStaged_;
    HotMap hot_;std::unordered_map<std::string,uint64_t> paths_;std::set<uint64_t> ready_;std::set<std::pair<uint64_t,uint64_t>> readyAge_,readyRetry_;uint64_t sendTurns_=0;Stats stats_{};uint64_t oldest_=0;
    std::atomic<bool> healthy_{false},pressure_{false},reconcile_{false},recovered_{false},rescan_{false};std::atomic<uint64_t> rejected_{0};
    // Actor-owned bounded segment directory and two decoded segment caches.
    std::map<uint32_t,Summary> summaries_;std::unique_ptr<Segment> cache_,other_;uint32_t active_=0,scanCursor_=0;uint64_t nextId_=1,total_=0,bytes_=0,records_=0,flushes_=0,reclaimed_=0,compactions_=0;
};
} // namespace fsyn
