#include "../../Common/SourceHostIdentity.h"
#include "../../Common/ServerDataLayout.h"
#include "../../Common/ClientPresence.h"
#include "../../Common/UiClientTree.h"
#include "../../Common/UiMirroredTreeMapping.h"
#include <cassert>
#include <atomic>
#include <thread>
#include <iostream>
using namespace fsyn;
using namespace fsyn::source_host;
using namespace fsyn::server_data_layout;
static const std::string ip="107.120.26.197";
static const std::string legacy="1.WIDE_Only_Preview_260810";
static std::wstring Map(const std::wstring& source) {
    std::wstring p; assert(DataRelative(ip,source,p)); return p;
}
static Selection Choose(const std::vector<Record>& records,const std::wstring& path,const std::string& name) {
    // ASCII fixture case handling; Windows tests separately exercise ordinal Unicode.
    return Select(records,Map(path),name,[](const auto& a,const auto& b){return NormalizeComparable(a)==NormalizeComparable(b);},Overlaps);
}
int main() {
    const auto b7=std::wstring(L"D:\\NEWMODEL\\9.KSH5_TELE_OIS30_EVT1.1_MINI_BUILD7_261030\\1.WIDE_Only_Preview_260810");
    const auto b8=std::wstring(L"D:\\NEWMODEL\\9.KSH5_TELE_DUAL_OIS30_EVT1.1_MAIN_BUILD8_261119\\1.WIDE_Only_Preview_260810");
    const auto b9=std::wstring(L"E:\\NEWMODEL\\Release\\1.WIDE_Only_Preview_260810");
    const auto b10=std::wstring(L"D:\\NEWMODEL\\Other\\1.WIDE_Only_Preview_260810");
    const auto key8="src_"+std::string(64,'8'), key9="src_"+std::string(64,'9'), key10="src_"+std::string(64,'a');
    std::vector<Record> records{{legacy,Map(b7),b7}};
    auto a=Choose(records,b7,"unused");assert(a.match && a.match->name==legacy && !a.error);
    auto b=Choose(records,b8,key8);assert(!b.match && !b.error);records.push_back({key8,Map(b8),b8});
    auto c=Choose(records,b9,key9);assert(!c.match && !c.error);records.push_back({key9,Map(b9),b9});
    auto d=Choose(records,b10,key10);assert(!d.match && !d.error);records.push_back({key10,Map(b10),b10});
    for(const auto& r:records) {auto s=Choose(records,r.watchRoot,"ignored"); assert(s.match && s.match->name==r.name && !s.error);}
    auto alias=NormalizeComparable(b8);for(auto& ch:alias)if(ch==L'\\')ch=L'/';alias+=L'/';
    a=Choose(records,alias,"unused");assert(a.match && a.match->name==key8);
    assert(Choose(records,b8+L"\\Data","other").error);
    assert(Choose(records,L"D:\\NEWMODEL","parent").error);
    assert(!Choose(records,b8+L"_other","sibling").error);
    assert(Choose(records,L"F:\\New",key8).error);
    auto duplicate=records;duplicate.push_back({"duplicate",Map(b7),b7});
    assert(Choose(duplicate,b7,"ignored").error);
    std::vector<Record> full(kMaxBindingsPerIp,{"other",Map(L"Z:\\Data"),L"Z:\\Data"});
    assert(Choose(full,L"F:\\New","new").error);
    // Stable old admin key and independent new source policy/history.
    HostKeyPolicy pause,hidden,reloaded;
    assert(pause.SetPaused(ip+"\\"+legacy,true));assert(pause.IsPaused(ip+"\\"+legacy));
    assert(pause.IsPaused(ip+"\\1.wide_only_preview_260810"));
    assert(!pause.IsPaused(ip+"\\"+key8));
    reloaded.Deserialize(pause.Serialize());assert(reloaded.IsPaused(ip+"\\"+legacy));
    assert(hidden.SetPaused(ip+"\\"+key8,true));assert(!hidden.IsPaused(ip+"\\"+key9));
    assert(pause.SetPaused(ip+"\\1.wide_only_preview_260810",false));assert(!pause.IsPaused(ip+"\\"+legacy));
    ClientPresence presence;
    for(const auto& r:records) {
        const auto key=ip+"\\"+r.name;
        presence.RememberOffline(key,ip,"source");
        std::wstring logical;std::vector<std::wstring> tail;
        const auto wideKey=std::wstring(key.begin(),key.end());
        assert(ui_client_tree::SplitStoragePath(wideKey+L"\\Data\\A.xml",logical,tail));
        assert(logical==wideKey && tail.size()==2);
        auto tree=ui_mirrored_tree::Make(ip,r.watchRoot,r.relative);
        assert(!tree.storage.empty() && tree.storage.back()==r.relative);
    }
    assert(presence.Entries().size()==4);assert(presence.Forget(ip+"\\"+key8,ip));assert(presence.Entries().size()==3);
    // Concurrent lease: precisely one winner, even with different casing.
    std::atomic<unsigned> attempted{0},winners{0};std::vector<std::thread> threads;
    for(unsigned i=0;i<16;++i)threads.emplace_back([&,i]{SessionLease lease;
        if(lease.TryAcquire(ip+(i%2?"\\Release":"\\release")))++winners;
        ++attempted;while(attempted.load()!=16)std::this_thread::yield();
    });
    for(auto& t:threads)t.join();
    assert(winners==1);
    SessionLease first,second,third;assert(first.TryAcquire(ip+"\\"+legacy));assert(second.TryAcquire(ip+"\\"+key8));
    assert(!third.TryAcquire(ip+"\\"+legacy));first.Release();assert(third.TryAcquire(ip+"\\"+legacy));
    std::cout<<"PASS V8630 four sources, legacy alias, same-root reconnect, overlap, collision, limits, admin policy, tree, 16-thread lease\n";
}
