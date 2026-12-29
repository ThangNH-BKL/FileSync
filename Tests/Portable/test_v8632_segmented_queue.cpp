#include "../../Common/SegmentedEventLog.h"
#include "../../Common/SessionActivity.h"
#include <cassert>
#include <iostream>
#include <set>
#include <thread>
#include <fstream>
#include <cstdlib>
#ifndef _WIN32
#include <sys/wait.h>
#endif
using namespace fsyn;
using namespace std::chrono;
namespace fs=std::filesystem;
using Q=SegmentedEventLog;
static FileEventMsg Event(std::string name,int64_t mtime=1){FileEventMsg ev{};ev.action=FileAction::Modified;ev.relPath=std::move(name);ev.size=100;ev.mtimeNs=mtime;return ev;}
template<class F> static void Wait(F fn,int seconds=60){const auto end=steady_clock::now()+std::chrono::seconds(seconds);while(!fn()){if(steady_clock::now()>=end){std::cerr<<"TIMEOUT\n";std::abort();}std::this_thread::sleep_for(milliseconds(2));}}
static void Put(Q& q,const FileEventMsg& e){Wait([&]{assert(q.Healthy());return q.Push(e);});}
static void Drained(Q& q,size_t expected){Wait([&]{auto s=q.GetStats();assert(s.healthy);return s.mailbox==0&&s.pending==expected;});}
static Q::Item Take(Q& q){std::vector<Q::Item> b;Wait([&]{assert(q.Healthy());b=q.UnsentBatch(1);return !b.empty();});return b.front();}
static void Ack(Q& q,const Q::Item& i){const std::string id(40,'a');q.MarkSent(i.seq,id);assert(q.CaptureSentThrough(i.event.relPath)==i.seq);assert(q.AckCommittedThrough(i.event.relPath,i.seq));}
static fs::path NewRoot(const char* name){auto root=fs::temp_directory_path()/(std::string("fsync8632_")+name+"_"+std::to_string(steady_clock::now().time_since_epoch().count()));assert(fs::create_directory(root));return root;}
static fs::path Store(const fs::path& p){return fs::path(p.wstring()+L".seg32");}
static fs::path FirstSegment(const fs::path& p){for(const auto& f:fs::directory_iterator(Store(p)))if(f.path().extension()==".seg")return f.path();std::abort();}
static void InterruptedImportAndDeferral(){
    auto root=NewRoot("retry_import"),path=root/"legacy.wal";
    {DurableEventLog legacy(path);assert(legacy.Open() && legacy.Push(Event("locked.csv")));}
    Q::Options opt;opt.minFree=UINT64_MAX;
    {Q q(path,opt);assert(!q.Open());}
    assert(fs::exists(path.string()+".seg32.importing"));
    {Q q(path);assert(q.Open()&&q.Size()==1&&q.RecoveredTail());q.EnableDelivery();
     auto item=Take(q);
     const auto& key=item.event.relPath;assert(key=="locked.csv");
     q.MarkSent(item.seq,std::string(40,'a'));
     assert(q.DeferSent(key,item.seq+1) && q.CaptureSentThrough(key)==item.seq);
     assert(q.DeferSent(key,item.seq));Wait([&]{return q.GetStats().deferred==1;});
     assert(q.AckCommittedThrough(key,item.seq)&&q.Size()==1);
     Put(q,Event("other.csv"));auto later=Take(q);assert(later.event.relPath=="other.csv");
     Ack(q,later);Drained(q,1);q.Stop();}
    {Q q(path);assert(q.Open() && q.Size()==1 && q.GetStats().deferred==1);}
    {DurableEventLog legacy(path);assert(legacy.Open() && legacy.Size()==1);}
    const auto orphan=root/"orphan.wal";
    const auto tmp=fs::path(orphan.string()+".seg32.importing");
    fs::create_directory(tmp);{std::ofstream f(tmp/"1.seg");f<<"preserve";}
    {Q q(orphan);assert(!q.Open() && fs::exists(tmp/"1.seg"));}
    fs::remove_all(root);
    std::cout<<"PASS interrupted legacy import, exact-sequence deferral, stale ACK, orphan preservation\n";
}
static void Basic(){
    auto root=NewRoot("basic"),path=root/"legacy.wal";
    {DurableEventLog old(path);assert(old.Open());assert(old.Push(Event("same.raw",100)));assert(old.Push(Event("locked.raw")));}
    uint64_t first=0,locked=0;
    {Q q(path);assert(q.Open());Drained(q,2);q.EnableDelivery();auto a=Take(q);assert(a.event.relPath=="same.raw");first=a.seq;
     const std::string id(40,'a');q.MarkSent(a.seq,id);assert(q.CaptureSentThrough(a.event.relPath)==a.seq);
     Put(q,Event("same.raw",200));Drained(q,3);auto b=Take(q);assert(b.event.relPath=="locked.raw");locked=b.seq;assert(q.Defer(b.seq));
     assert(q.AckCommittedThrough(a.event.relPath,a.seq));Drained(q,2);auto c=Take(q);assert(c.event.relPath=="same.raw"&&c.event.mtimeNs==200&&c.seq!=first);
     q.MarkSent(c.seq,id);assert(q.AckCommittedThrough(c.event.relPath,first));assert(q.Size()==2);q.ResetInflight();q.Stop();}
    {Q q(path);assert(q.Open());auto s=q.GetStats();assert(s.pending==2&&s.deferred==1&&s.retries==1);q.EnableDelivery();auto a=Take(q);assert(a.event.mtimeNs==200&&a.seq!=first);Ack(q,a);Drained(q,1);q.Stop();}
    // Legacy backup is unchanged; no accidental migration a second time.
    {DurableEventLog old(path);assert(old.Open()&&old.Size()==2);}
    {Q q(path);assert(q.Open());assert(q.Size()==1);q.EnableDelivery();assert(q.UnsentBatch(32).empty());auto a=Take(q);assert(a.seq==locked&&a.attempts==1&&a.due>=a.first);Ack(q,a);Drained(q,0);assert(q.GetStats().reclaimed>=1);q.Stop();}
    fs::remove_all(root);std::cout<<"PASS legacy import, exact sequence ACK, later generation, persisted retry+age, reconnect, reclaim\n";
}
static void Faults(){
    auto root=NewRoot("faults"),path=root/"events.wal";
    {Q q(path);assert(q.Open());Put(q,Event("one.xml"));Put(q,Event("two.xml"));Drained(q,2);q.Stop();}
    auto seg=FirstSegment(path);const auto good=fs::file_size(seg);
    {std::ofstream out(seg,std::ios::binary|std::ios::app);out.write("A\x01\x00",3);}
    {Q q(path);assert(q.Open()&&q.RecoveredTail()&&q.Size()==2);q.Stop();}assert(fs::file_size(seg)==good);
    auto orphan=fs::path(seg.wstring()+L".writing");fs::copy_file(seg,orphan);
    {Q q(path);assert(q.Open()&&q.RecoveredTail()&&q.Size()==2);q.Stop();}assert(!fs::exists(orphan));
    {std::fstream f(seg,std::ios::binary|std::ios::in|std::ios::out);f.seekg(37);char ch=0;f.get(ch);f.seekp(37);f.put(char(ch^1));}
    {Q q(path);assert(!q.Open());}assert(fs::file_size(seg)==good);
    fs::remove_all(root);std::cout<<"PASS torn tail recovery, complete CRC corruption fail-closed\n";
}
static void Pressure(){
    auto root=NewRoot("pressure"),path=root/"events.wal";Q::Options opt;opt.maxPending=64;
    {Q q(path,opt);assert(q.Open());for(int i=0;i<64;++i)Put(q,Event("f"+std::to_string(i)));Drained(q,64);assert(!q.Push(Event("overflow")));assert(q.NeedsReconciliation());assert(!q.ConsumeReconcileReady());q.EnableDelivery();
     for(int i=0;i<64;++i){Ack(q,Take(q));}Drained(q,0);assert(q.ConsumeReconcileReady());assert(!q.ConsumeReconcileReady());q.Stop();}
    Q::Options low;low.minFree=UINT64_MAX/2;
    {Q q(root/"low.wal",low);assert(q.Open());assert(q.Push(Event("low.xml")));Wait([&]{return q.GetStats().pressure;});assert(q.Healthy()&&q.NeedsReconciliation());assert(!q.ConsumeReconcileReady());assert(!q.Push(Event("more.xml")));q.Stop();}
    fs::remove_all(root);std::cout<<"PASS count limit, disk reserve, pressure recovery, controlled reconciliation\n";
}
static void Reclaim(){
    auto root=NewRoot("compact"),path=root/"events.wal";Q q(path);assert(q.Open());
    const size_t n=Q::kSegmentRecords*3;
    for(size_t i=0;i<n;++i){Put(q,Event("path/"+std::to_string(i)+".xml"));}Drained(q,n);const auto before=q.GetStats();assert(before.segments==3);
    q.EnableDelivery();uint64_t held=0;std::set<uint64_t> seen;
    while(seen.size()<n){auto b=q.UnsentBatch(32);if(b.empty()){std::this_thread::sleep_for(milliseconds(2));assert(q.Healthy());continue;}
        for(const auto& i:b){assert(seen.insert(i.seq).second);if(!held){held=i.seq;q.MarkSent(i.seq,std::string(40,'a'));}else Ack(q,i);}}
    Drained(q,1);auto after=q.GetStats();assert(after.reclaimed>=2&&after.compactions>=1&&after.bytes<before.bytes/4);
    q.ResetInflight();q.EnableDelivery();auto last=Take(q);assert(last.seq==held);Ack(q,last);Drained(q,0);assert(q.GetStats().segments==0);q.Stop();
    fs::remove_all(root);std::cout<<"PASS selective compaction, pinned record, segment reclamation, bounded hot window\n";
}
static void Scale(size_t n){
    auto root=NewRoot("scale"),path=root/"events.wal";const auto begin=steady_clock::now();uint64_t bytes=0,flush=0;
    {Q q(path);assert(q.Open());for(size_t i=0;i<n;++i)Put(q,Event("Project\\Images\\2026\\12\\"+std::to_string(i)+"_AwbLsc.raw"+std::string(120,'x')));Drained(q,n);auto s=q.GetStats();bytes=s.bytes;flush=s.flushes;assert(s.pending==n&&s.hot==0&&s.mailbox==0&&s.segments==(n+Q::kSegmentRecords-1)/Q::kSegmentRecords);assert(s.flushes<n/8);if(n==Q::kMaxPending)assert(!q.Push(Event("over_capacity")));q.Stop();}
    const auto inserted=steady_clock::now();
    {Q q(path);assert(q.Open()&&q.Size()==n);auto t=q.GetStats();assert(t.bytes==bytes);q.EnableDelivery();Wait([&]{return q.GetStats().hot==Q::kHot;});assert(q.GetStats().hot<=Q::kHot);auto first=Take(q);q.MarkSent(first.seq,std::string(40,'a'));q.ResetInflight();q.EnableDelivery();auto again=Take(q);assert(again.seq==first.seq);Ack(q,again);Drained(q,n-1);q.Stop();}
    std::cout<<"PASS scale pending="<<n<<" bytes="<<bytes<<" flushes="<<flush<<" insert_ms="<<duration_cast<milliseconds>(inserted-begin).count()<<" total_ms="<<duration_cast<milliseconds>(steady_clock::now()-begin).count()<<"\n";
    fs::remove_all(root);
}
static void Concurrent(){
    auto root=NewRoot("concurrent"),path=root/"events.wal";Q q(path);assert(q.Open());q.EnableDelivery();
    constexpr size_t n=4096;std::vector<std::thread> producers;
    for(size_t t=0;t<4;++t)producers.emplace_back([&,t]{for(size_t i=0;i<n/4;++i)Put(q,Event("p"+std::to_string(t)+"/"+std::to_string(i)));});
    std::set<std::string> seen;while(seen.size()<n){auto b=q.UnsentBatch(32);if(b.empty()){assert(q.Healthy());std::this_thread::sleep_for(milliseconds(2));continue;}for(const auto& i:b){assert(seen.insert(i.event.relPath).second);Ack(q,i);}}
    for(auto& t:producers){t.join();}Drained(q,0);assert(q.GetStats().segments==0);q.Stop();fs::remove_all(root);std::cout<<"PASS four concurrent producers and ACK consumer\n";
}
static void Quota(){
    auto root=NewRoot("quota"),path=root/"events.wal";Q::Options opt;opt.maxBytes=32ull*1024*1024;
    Q q(path,opt);assert(q.Open());size_t n=0;
    while(!q.GetStats().pressure&&n<22000){if(q.Push(Event(std::to_string(n)+std::string(900,'x'))))++n;else std::this_thread::sleep_for(milliseconds(1));assert(q.Healthy());}
    Wait([&]{return q.GetStats().mailbox==0;});auto s=q.GetStats();assert(s.pressure&&s.bytes<=opt.maxBytes-Q::kSegmentBytes&&s.pending>0&&s.pending<n&&s.rejected>0);q.Stop();
    {Q r(path,opt);assert(r.Open()&&r.Size()==s.pending);r.Stop();}fs::remove_all(root);std::cout<<"PASS byte quota with long paths, retained accepted durable records\n";
}
#ifndef _WIN32
static void AbruptExit(){
    auto root=NewRoot("crash"),path=root/"events.wal";pid_t child=fork();assert(child>=0);
    if(child==0){Q q(path);assert(q.Open());for(size_t i=0;i<300;++i){Put(q,Event("crash/"+std::to_string(i)));}Drained(q,300);std::_Exit(0);}
    int status=0;assert(waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==0);
    child=fork();assert(child>=0);if(child==0){Q q(path);assert(q.Open()&&q.Size()==300);q.EnableDelivery();for(size_t i=0;i<100;++i){Ack(q,Take(q));}Drained(q,200);std::_Exit(0);}
    assert(waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==0);
    {Q q(path);assert(q.Open()&&q.Size()==200);q.Stop();}fs::remove_all(root);std::cout<<"PASS abrupt process exit after durable event and ACK batches\n";
}
#endif
static void Heartbeat(){SessionActivity a(1000);for(uint64_t t=6000;t<3600000;t+=5000){a.Received(t);a.Sent(t);assert(!a.ReceiveIdleExpired(t,60000));}assert(a.ReceiveIdleExpired(3660000,60000));std::cout<<"PASS simulated 1h live heartbeat; real RX silence still expires\n";}
int main(int argc,char** argv){if(argc>1){Scale(std::stoull(argv[1]));return 0;}InterruptedImportAndDeferral();Faults();Pressure();Reclaim();Concurrent();Quota();
#ifndef _WIN32
AbruptExit();
#endif
Basic();Heartbeat();Scale(20000);}
