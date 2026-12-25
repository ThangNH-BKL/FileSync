// Compiled with ServerEngine, including the loopback validation build.
#include "OfflineInventory.h"
#include <winioctl.h>
#include <set>
#include <sstream>
#include <cmath>
namespace fsyn::inventory {
namespace {
namespace fs=std::filesystem;
namespace layout=server_layout_binding;
class Disk {
    UniqueHandle handle_;
    DISK_PERFORMANCE prev_{};
    bool valid_=false;
public:
    explicit Disk(const std::wstring& root){
        wchar_t mount[MAX_PATH]{},name[MAX_PATH]{};
        if(!GetVolumePathNameW(root.c_str(),mount,MAX_PATH)||
           !GetVolumeNameForVolumeMountPointW(mount,name,MAX_PATH))return;
        const auto len=wcslen(name);
        if(!len||name[len-1]!=L'\\')return;
        name[len-1]=0;
        auto h=CreateFileW(name,0,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                           nullptr,OPEN_EXISTING,0,nullptr);
        if(h!=INVALID_HANDLE_VALUE)handle_.reset(h);
    }
    Load Sample(){
        Load v;
        DISK_PERFORMANCE p{};DWORD bytes=0;
        if(!handle_||!DeviceIoControl(handle_.get(),IOCTL_DISK_PERFORMANCE,nullptr,0,&p,sizeof(p),&bytes,nullptr)
           ||bytes<sizeof(p)){valid_=false;return v;}
        const auto prev=prev_;prev_=p;
        if(!valid_){valid_=true;return v;}
        const auto elapsed=p.QueryTime.QuadPart-prev.QueryTime.QuadPart;
        const auto idle=p.IdleTime.QuadPart-prev.IdleTime.QuadPart;
        if(elapsed<=0||idle<0||idle>elapsed+elapsed/20)return v;
        v.measured=true;
        v.busy=(std::max)(0.,100.-100.*idle/elapsed);
        v.queue=p.QueueDepth;
        auto latency=[](auto t,auto old,DWORD n){return n&&t>old?(t-old)/(10000.*n):0.;};
        v.latencyMs=(std::max)(latency(p.ReadTime.QuadPart,prev.ReadTime.QuadPart,p.ReadCount-prev.ReadCount),
                               latency(p.WriteTime.QuadPart,prev.WriteTime.QuadPart,p.WriteCount-prev.WriteCount));
        return v;
    }
};
std::string Fingerprint(HANDLE h){
    BY_HANDLE_FILE_INFORMATION f{};
    if(!GetFileInformationByHandle(h,&f))return {};
    return std::to_string(f.dwVolumeSerialNumber)+"-"+std::to_string(f.nFileIndexHigh)+"-"+
        std::to_string(f.nFileIndexLow)+"-"+std::to_string(retention::Ticks(f.ftCreationTime))+"-"+
        std::to_string(retention::Ticks(f.ftLastWriteTime));
}
std::string Cache(const std::string& key,const std::string& source,const std::string& stamp,uint64_t count,bool plain){
    auto body=std::to_string(count)+" "+std::to_string(int(plain))+" "+stamp;
    auto signedData=key+"\n"+source+"\n"+body;
    return body+" "+std::to_string(Crc32(reinterpret_cast<const uint8_t*>(signedData.data()),signedData.size()));
}
struct Failed {const char* why;};
struct Interrupted {};
struct Walker {
    std::wstring root,client;
    ShardedBaselineIndex shards;
    std::function<void()> pace;
    uint64_t count=0,unknown=0;
    bool plain=true;
    Walker(const std::wstring& r,const std::wstring& c,const fs::path& metadata,std::function<void()> fn)
        :root(r),client(c),shards(metadata),pace(std::move(fn)){}
    bool Proven(const std::wstring& file){
        uint64_t stamp=0;
        auto status=retention::ReadReceipt(file,stamp);
        if(status==retention::ReceiptStatus::Present)return true;
        if(status==retention::ReceiptStatus::Error)return false;
        bool mapped=false;
        return FileVersionStore::InspectMapping(root,client,file,0,shards,mapped)&&mapped;
    }
    void Walk(const fs::path& dir,unsigned depth=0){
        if(depth>256)throw Failed{"Inventory path too deep"};
        WIN32_FIND_DATAW fd{};
        retention::FindGuard find{FindFirstFileW((dir/L"*").c_str(),&fd)};
        if(find.h==INVALID_HANDLE_VALUE){
            if(GetLastError()==ERROR_FILE_NOT_FOUND)return;
            throw Failed{"Cannot read inventory"};
        }
        // Only exceptional numbered groups without a primary need memory.
        std::set<std::wstring> counted;
        do {
            const std::wstring name=fd.cFileName;
            if(name==L"."||name==L"..")continue;
            pace();
            const auto a=fd.dwFileAttributes;
            if(retention::PrivateName(name)||!server_data_layout::SafeComponent(name)||
               (a&FILE_ATTRIBUTE_REPARSE_POINT))continue;
            auto item=dir/name;
            if(a&FILE_ATTRIBUTE_DIRECTORY){
                auto pin=retention::PinDirectory(item);
                if(!pin)throw Failed{"Inventory folder inaccessible"};
                Walk(item,depth+1);continue;
            }
            if(IsClientDeletedFileName(name))continue;
            if(a&(FILE_ATTRIBUTE_OFFLINE|FILE_ATTRIBUTE_DEVICE|FILE_ATTRIBUTE_SYSTEM)){++unknown;continue;}
            const auto file=item.wstring();
            std::wstring primary;uint32_t number=0;
            if(retention_history::NumberedSource(file,primary,number)){
                plain=false;
                bool version=false;
                if(!FileVersionStore::InspectMapping(root,client,primary,number,shards,version)){
                    ++unknown;continue;
                }
                if(version){
                    bool direct=false;
                    if(!FileVersionStore::InspectMapping(root,client,file,0,shards,direct)||direct){
                        ++unknown;continue;
                    }
                    const auto attributes=GetFileAttributesW(primary.c_str());
                    if(attributes!=INVALID_FILE_ATTRIBUTES){
                        if(attributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))++unknown;
                        continue;
                    }
                    if(GetLastError()!=ERROR_FILE_NOT_FOUND){++unknown;continue;}
                    for(auto& ch:primary)ch=static_cast<wchar_t>(std::towlower(ch));
                    if(counted.size()>=65536)throw Failed{"Too many version groups"};
                    if(counted.insert(primary).second)++count;
                    continue;
                }
            }
            if(Proven(file))++count;else ++unknown;
        }while(FindNextFileW(find.h,&fd));
        if(GetLastError()!=ERROR_NO_MORE_FILES)throw Failed{"Incomplete directory scan"};
    }
};
}
std::string Coordinator::Fold(std::string key){
    for(auto& c:key)if(c>='A'&&c<='Z')c+='a'-'A';
    return key;
}
void Coordinator::Queue(Slot& s,bool replace){
    if(s.online)return;
    ++s.generation;s.view.cache.clear();
    if(!s.queued){pending_.push_back(Fold(s.key));s.queued=true;}
    if(replace){s.view={};s.view.replacing=true;s.saved.clear();}
    s.view.note=sweep_?"Waiting for Retention":"Inventory pending";
    changed_.notify_one();
}
void Coordinator::Register(const std::string& key,const std::string& source,bool known,
                           const std::string& saved,bool manual){
    if(key.empty())return;
    std::lock_guard<std::mutex> guard(mu_);
    auto& slot=slots_[Fold(key)];
    if(slot.online)return;
    if(!manual&&slot.source==source&&!slot.key.empty())return;
    const auto sep=key.find('\\');
    std::wstring rel;
    slot.key=key;slot.source=source;
    if(sep==std::string::npos||!server_data_layout::SafeComponent(Utf8ToWide(key.substr(sep+1)))||
       !server_data_layout::DataRelative(key.substr(0,sep),Utf8ToWide(source),rel)){
        slot.view.note="Check source binding";return;
    }
    slot.physical=(fs::path(root_)/rel).wstring();
    slot.manual=manual;slot.saved.clear();
    if(manual||!known||!saved.empty())Queue(slot,!manual&&known);
    if(!manual&&!saved.empty()&&saved!="RECOUNT")slot.saved=saved;
}
View Coordinator::Get(const std::string& key)const{
    std::lock_guard<std::mutex> guard(mu_);
    auto it=slots_.find(Fold(key));
    return it==slots_.end()?View{}:it->second.view;
}
void Coordinator::Connection(const std::string& key,bool online){
    std::lock_guard<std::mutex> guard(mu_);
    auto& s=slots_[Fold(key)];
    s.live.reset();s.online=online;++s.generation;s.connectedEpoch=sweepEpoch_;
    if(online){s.saved.clear();s.view={};s.queued=false;s.source.clear();s.plain=false;}
    changed_.notify_one();
}
void Coordinator::Sweep(bool active){
    std::lock_guard<std::mutex> guard(mu_);
    sweep_=active;if(active)++sweepEpoch_;
    changed_.notify_one();
}
// Reuse the complete Retention walk only when it comes from the same offline
// epoch. The worker still validates the binding, directory ID and cache CRC.
void Coordinator::Offer(const std::wstring& root,void* pinned,uint64_t count){
    const auto stamp=Fingerprint(pinned);
    if(stamp.empty())return;
    std::lock_guard<std::mutex> guard(mu_);
    for(auto& p:slots_){
        auto& s=p.second;
        if(!sweep_||s.online||s.connectedEpoch==sweepEpoch_||!layout::EqualPath(s.physical,root))continue;
        if(!s.queued&&!s.view.replacing)break;
        Queue(s,false);
        s.saved=Cache(s.key,s.source,stamp,count,true);
        break;
    }
}
void Coordinator::Deleted(const std::wstring& root,const std::wstring& path){
    std::lock_guard<std::mutex> guard(mu_);
    for(auto& pair:slots_){
        auto& s=pair.second;
        if(!layout::EqualPath(root,s.physical))continue;
        if(s.online){
            if(auto live=s.live.lock()){
                std::lock_guard<std::mutex> lock(live->mu);
                if(live->paths.size()>=8192)live->overflow=true;
                else live->paths.push_back(path);
                live->ready=true;
            }
            continue;
        }
        std::wstring logical;uint32_t index=0;
        if(!s.queued&&!s.manual&&s.plain&&s.view.files.known&&!s.view.uncertain&&s.view.files.copied&&
           !retention_history::NumberedSource(path,logical,index)){
            // A complete, unambiguous server inventory counts every managed
            // candidate once. No disk or registry writes in this callback.
            --s.view.files.total;--s.view.files.copied;s.view.cache.clear();
            s.view.note="Server inventory";
        }else if(!s.queued||!s.saved.empty()){
            Queue(s,true);
        }
        break;
    }
}

void Coordinator::Scan(const Slot& job,uint64_t epoch,const std::atomic<bool>& stop,GlobalTransferControl& traffic){
    const auto id=Fold(job.key);
    auto current=[&]()->Slot&{
        auto& s=slots_.at(id);
        if(stop.load()||s.online||job.generation!=s.generation)throw Interrupted{};
        return s;
    };
    auto yieldToSweep=[&]{
        std::unique_lock<std::mutex> lock(mu_);
        auto& s=current();
        while(sweep_){
            s.view.note="Waiting for Retention";
            changed_.wait_for(lock,std::chrono::milliseconds(100));
            current(); // A deletion in this root invalidates only this job.
        }
        if(epoch!=sweepEpoch_){s.view.note="Counting files";epoch=sweepEpoch_;}
    };
    yieldToSweep();
    auto note=[&](const char* text){
        std::lock_guard<std::mutex> guard(mu_);
        current().view.note=text;
    };
    note("Checking inventory");
    const auto sep=job.key.find('\\');
    const auto ip=job.key.substr(0,sep);
    const auto binding=layout::BindingPath(root_,ip,job.key.substr(sep+1));
    std::wstring rel,source,expected;
    std::string error;
    if(layout::detail::InspectRoot(root_,error)!=layout::detail::RootState::Active||
       !layout::IsSafeExistingParent(binding,root_)||!layout::Read(binding,rel,source)||
       !server_data_layout::DataRelative(ip,source,expected)||!layout::EqualPath(expected,rel)||
       !layout::EqualPath(source,Utf8ToWide(job.source))||
       !layout::EqualPath((fs::path(root_)/expected).wstring(),job.physical))
        throw Failed{"Check source binding"};
    // A damaged/overlapping historical binding must not count a sibling twice.
    std::error_code ec;
    auto parent=fs::path(binding).parent_path();
    for(fs::directory_iterator it(parent,ec),end;!ec&&it!=end;it.increment(ec)){
        if(!layout::EqualPath(it->path().extension().wstring(),L".binding")||
           layout::EqualPath(it->path().wstring(),binding))continue;
        std::wstring other,watch,canonical;
        if(!layout::IsSafeExistingParent(it->path().wstring(),root_)||
           !layout::Read(it->path().wstring(),other,watch)||
           !server_data_layout::DataRelative(ip,watch,canonical)||
           !layout::EqualPath(other,canonical)||layout::OverlapsPath(expected,other))
            throw Failed{"Check overlapping bindings"};
    }
    if(ec)throw Failed{"Check source binding"};
    const auto meta=fs::path(root_)/L".fsync_state"/expected;
    if(!layout::IsSafeExistingParent((meta/L"baseline_v7").wstring(),root_)||
       !layout::IsSafeExistingParent((meta/L"versions").wstring(),root_)||
       !layout::HasOrdinaryPathSpelling(job.physical,root_))
        throw Failed{"Unsafe inventory path"};
    std::vector<UniqueHandle> pins;
    fs::path p;
    for(const auto& part:fs::path(job.physical)){
        p/=part;
        if(p==p.root_path()||p==p.root_name())continue;
        auto pin=retention::PinDirectory(p);
        if(!pin)throw Failed{"Check inventory access"};
        pins.push_back(std::move(pin));
    }
    if(pins.empty())throw Failed{"Missing inventory root"};
    auto stamp=Fingerprint(pins.back().get());
    if(stamp.empty())throw Failed{"Cannot identify folder"};
    auto publish=[&](uint64_t n,uint64_t uncertain,bool plain,const std::string& cache){
        std::lock_guard<std::mutex> guard(mu_);
        auto& s=current();
        s.saved.clear();s.manual=false;s.plain=plain;s.view.files={n,n,true,uncertain!=0,0};
        s.view.replacing=true;s.view.uncertain=uncertain;s.view.cache=cache;
        s.view.note="Server inventory";
        if(uncertain)s.view.note+=" | Unknown: "+std::to_string(uncertain);
    };
    if(!job.saved.empty()){
        uint64_t n=0;int plain=0;
        std::istringstream input(job.saved);
        if((input>>n>>plain)&&n<=(1ull<<48)&&job.saved==Cache(job.key,job.source,stamp,n,plain!=0)){
            publish(n,0,plain!=0,job.saved);return;
        }
    }
    // Maintain one pressure window for the whole worker, including small roots.
    thread_local std::unique_ptr<Disk> disk;
    thread_local Policy policy;
    thread_local Load load;
    thread_local uint64_t nextSample=0,nextBatch=0;
    thread_local unsigned credits=0;
    if(!sensor_&&!disk)disk=std::make_unique<Disk>(root_);
    bool waiting=false;
    auto pace=[&]{
        for(;;){
            yieldToSweep();
            const auto now=GetTickCount64();
            if(now>=nextSample){load=sensor_?sensor_():disk->Sample();nextSample=now+1000;credits=0;}
            if(credits){--credits;return;}
            load.slowFlush=traffic.SlowFlushRecently()||traffic.Status().mode==disk::Mode::Protect;
            load.active=traffic.Active();
            load.verifying=traffic.VerificationBusy();
            auto rate=policy.Rate(load,now);
            if(rate&&now>=nextBatch){
                // No catch-up bursts after a pause. <= 20 entries per batch.
                unsigned grant=(std::min)(20u,(std::max)(1u,rate/20));
                credits=grant-1;
                nextBatch=now+(1000*grant+rate-1)/rate;
                if(waiting){note("Counting files");waiting=false;}
                return;
            }
            if(!rate&&!waiting){note("Waiting for disk");waiting=true;}
            std::unique_lock<std::mutex> lock(mu_);
            current();
            changed_.wait_for(lock,std::chrono::milliseconds(rate?(std::min)(uint64_t(50),nextBatch-now):100));
        }
    };
    note("Counting files");
    pace();
    Walker walk(root_,job.physical,meta,pace);
    walk.Walk(job.physical);
    yieldToSweep();
    if(stamp!=Fingerprint(pins.back().get()))throw Failed{"Folder changed | Retry"};
    publish(walk.count,walk.unknown,walk.plain,walk.unknown?std::string{}:
        Cache(job.key,job.source,stamp,walk.count,walk.plain));
}
void Coordinator::Run(const std::atomic<bool>& stop,GlobalTransferControl& traffic){
    bool background=SetThreadPriority(GetCurrentThread(),THREAD_MODE_BACKGROUND_BEGIN)!=FALSE;
    if(!background)SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
    while(!stop.load()){
        Slot job;uint64_t epoch;
        {
            std::unique_lock<std::mutex> lock(mu_);
            changed_.wait_for(lock,std::chrono::milliseconds(120),[&]{return stop.load()||(!sweep_&&!pending_.empty());});
            if(stop.load())break;
            if(sweep_||pending_.empty())continue;
            auto it=slots_.find(pending_.front());pending_.pop_front();
            if(it==slots_.end()||!it->second.queued||it->second.online)continue;
            it->second.queued=false;
            job=it->second;epoch=sweepEpoch_;
        }
        const char* failure=nullptr;
        try{Scan(job,epoch,stop,traffic);}
        catch(Interrupted&){continue;}
        catch(Failed& e){failure=e.why;}
        catch(...){failure="Inventory failed | Retry";}
        if(failure){
            std::lock_guard<std::mutex> guard(mu_);
            auto& s=slots_.at(Fold(job.key));
            if(s.generation==job.generation&&!s.online){s.view.note=failure;s.view.cache.clear();}
        }
    }
    if(background)SetThreadPriority(GetCurrentThread(),THREAD_MODE_BACKGROUND_END);
}
} // namespace fsyn::inventory
