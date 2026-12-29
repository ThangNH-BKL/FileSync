#include "../../Common/DirectorySync.h"
#include "../../Common/ByteRangeDelta.h"
#include <cassert>
#include <iostream>
#include <map>
#include <thread>

using namespace fsyn;
using namespace fsyn::directory_sync;
using namespace std::chrono_literals;
int main() {
    // More than the old 128-level limit. The server receives original
    // spelling, including the root, and applies the leaf first in small slices.
    Manifest server;
    std::vector<std::string> tree{""};
    for (int i=0;i<180;++i) tree.push_back(tree.back()+(i?"\\":"")+"Ab");
    for (size_t i=0;i<tree.size();++i) server.Record(tree[i],{10+i,20+i},true);
    std::vector<std::string> order;
    auto apply=[&](const std::string& s,SourceFileTimes t) {
        size_t i=tree.size()-order.size()-1;
        assert(tree[i]==s && t.created==10+i && t.written==20+i);
        order.push_back(s);return true;
    };
    while(server.PendingWork())server.Drain(7,apply);
    assert(order.size()==tree.size() && !server.Failed() && order.back().empty());
    order.clear();
    server.Mark(tree.back()); // a later file publish invalidates ancestors
    server.Drain(1000,apply);
    assert(order.size()==tree.size());

    // A selected empty subtree materializes its parents, not siblings.
    Manifest filtered;
    filtered.Record("",{5,6},true);
    filtered.Record("Skip",{1,1},false);
    filtered.Record("Data",{1,2},false);
    filtered.Record("Data\\Keep",{3,4},true);
    filtered.Record("Data\\Keep",{7,8},true);
    order.clear();
    filtered.Drain(10,[&](const auto& p,const auto& t){
        order.push_back(p);if(p=="Data\\Keep")assert(t.created==7 && t.written==8);
        return p!="Data\\Keep";
    });
    assert((order==std::vector<std::string>{"Data\\Keep","Data",""}));
    assert(filtered.Failed() && !filtered.PendingWork());
    filtered.Retry();size_t applied=0;
    filtered.Drain(10,[&](const auto&,const auto&){++applied;return true;});
    assert(!filtered.Failed() && !filtered.PendingWork() && applied==3);

    Manifest live;
    live.Record("Parent\\Keep",{3,4},true);
    live.Record("Parent",{2,3},false); // selection arrived before its parent
    live.Record("",{1,2},true);
    order.clear();
    live.Drain(10,[&](const auto& p,const auto&){order.push_back(p);return true;});
    assert((order==std::vector<std::string>{"Parent\\Keep","Parent",""}));

    Changes changes;
    auto start=std::chrono::steady_clock::now();
    assert(changes.Mark("Data\\A",start));
    assert(changes.Take(start+499ms).empty());
    assert(changes.Mark("Data\\B",start+400ms));
    auto first=changes.Take(start+500ms);
    assert(first.size()==4 && first.back().empty() && !changes.Pending());
    assert(changes.Mark("Data\\A",start+500ms));
    assert(changes.Take(start+1s).size()==3);
    std::thread a([&]{for(int i=0;i<800;++i)assert(changes.Mark("A\\"+std::to_string(i),start));});
    std::thread b([&]{for(int i=0;i<800;++i)assert(changes.Mark("B\\"+std::to_string(i),start));});
    a.join();b.join();
    size_t total=0;
    while(changes.Pending()){auto part=changes.Take(start+1s);assert(!part.empty()&&part.size()<=48);total+=part.size();}
    assert(total==1603);
    assert(!NeedsLiteralStream(260000ULL*1048576,1048576));
    assert( NeedsLiteralStream(260000ULL*1048576+1,1048576));
    for(auto length : std::vector<uint64_t>{0,1,65535,65536,65537,131072000001ULL}){
        uint64_t pos=0,count=0;
        ByteOp op;
        while(NextLiteral(length,pos,op)){
            assert(op.kind==ByteOp::Literal && op.destination==count && op.length<=65536 && op.length>0);
            count+=op.length;
        }
        assert(pos==length && count==length);
    }
    uint64_t end=UINT64_MAX-1;
    ByteOp last{};
    assert(NextLiteral(UINT64_MAX,end,last) && last.length==1 && !NextLiteral(UINT64_MAX,end,last));
    std::cout<<"PASS root, 180 levels, empty selection, metadata retry, concurrent changes, large literal stream\n";
}
