#include "../../FileServer/SourceNoteHistory.h"
#include "../../Common/UiHostRootScope.h"
#include <cstdlib>
#include <iostream>

using namespace fsyn;
#define CHECK(expr) do { if (!(expr)) { std::cerr << "FAIL at line " << __LINE__ << std::endl; return 1; } } while(0)
int main() {
    using namespace fsyn::source_notes;
    SourceNote n;
    n.hostKey="127.0.0.1\\nodeA"; n.ip="127.0.0.1"; n.watchRoot="D:\\Data\\A";
    n.when=100; n.sourceId=std::string(64,'a'); n.error=5;
    n.code="ACCESS_DENIED"; n.action="RETRYING"; n.detail=u8"Không thể đọc dữ liệu\r\nx";
    Book b;
    CHECK(b.Accept(n));
    CHECK(b.Find(n.hostKey)->front().Summary()=="Access denied (5) | RETRYING");
    auto stale=n; stale.when=99; stale.code="HEALTHY"; stale.action="RECOVERED"; stale.error=0;
    stale.confirmedInventory=true;
    CHECK(!b.Accept(stale));
    auto other=n; other.hostKey="127.0.0.1\\nodeB"; other.watchRoot="E:\\Data\\B";
    other.sourceId=std::string(64,'b'); other.code="SOURCE_MISSING"; other.error=3;
    CHECK(b.Accept(other));
    n.when=105; n.attempts=3;
    CHECK(b.Accept(n));
    CHECK(b.Find(n.hostKey)->front().count==2 && b.Find(n.hostKey)->front().first==100);
    auto closed=n;closed.code="CONNECTION_LOST";closed.action="OFFLINE";closed.when=106;
    CHECK(!b.Accept(closed));
    CHECK(b.Find(n.hostKey)->front().note.code=="ACCESS_DENIED");
    n.when=107;n.action="AUTO PAUSED";n.attempts=5;
    CHECK(b.Accept(n));
    CHECK(b.Find(n.hostKey)->front().Summary()=="Access denied (5) x5 | AUTO PAUSED");
    auto moved=n; moved.code="MOVED"; moved.when=120; moved.action="INFO";
    moved.detail="E:\\New Folder\\a";moved.error=0;moved.attempts=0;
    auto ready=moved;ready.code="READY";
    CHECK(!b.Accept(ready));
    CHECK(b.Accept(moved));
    CHECK(b.Find(n.hostKey)->front().note.action=="AUTO PAUSED");
    auto delayed=moved;delayed.when=123;delayed.action="RECOVERED";
    CHECK(!b.Accept(delayed));
    for(const auto* code:{"CONNECTION_LOST","TRANSFER_ERROR","SNAPSHOT_ERROR",
                           "VERIFY_TIMEOUT","HEARTBEAT_TIMEOUT","HOST_BUSY","NOT_READY"}){
        auto noise=closed;noise.code=code;noise.error=0;noise.when=123;
        CHECK(!b.Accept(noise));
    }
    CHECK(b.Find(n.hostKey)->front().note.code=="ACCESS_DENIED");
    CHECK(b.Find(n.hostKey)->at(1).Summary()=="Path change reported");
    auto good=moved; good.code="HEALTHY";good.when=125;good.action="RECOVERED";
    CHECK(!b.Accept(good)); // A wire report cannot claim a completed inventory.
    auto fake=good;fake.code="SYNC_COMPLETE";
    CHECK(!b.Accept(fake));
    fake.action="SUCCESS";CHECK(!b.Accept(fake));
    fake.action="BLOCKED";CHECK(Label(fake)=="Client diagnostic");
    CHECK(!b.Find(n.hostKey)->front().resolved);
    good.confirmedInventory=true;
    CHECK(b.Accept(good) && !b.Accept(good));
    CHECK(!b.Accept(moved));
    auto h=b.Find("127.0.0.1\\NODEA");
    CHECK(h && h->size()==3 && h->front().resolved==125);
    CHECK(h->front().note.detail==moved.detail && h->front().Summary()=="Path change reported");
    delayed.when=126;
    CHECK(!b.Accept(delayed));
    closed.when=127;
    CHECK(b.Accept(closed));
    delayed.when=128;
    CHECK(!b.Accept(delayed) && b.Find(n.hostKey)->front().note.code=="CONNECTION_LOST");
    auto fresh=delayed;fresh.detail="E:\\Another folder";
    CHECK(b.Accept(fresh) && b.Find(n.hostKey)->front().note.code=="CONNECTION_LOST");
    CHECK(b.Find(other.hostKey)->front().resolved==0);

    SourceNote orphan=other;
    orphan.hostKey="";orphan.watchRoot="D:\\Data\\A\\child";orphan.action="BLOCKED";
    orphan.code="OVERLAP";orphan.when=150;
    const auto display="!"+Key(orphan);
    CHECK(b.Accept(orphan) && Diagnostic(display) && !HostKeyPolicy::Valid(display));
    CHECK(!b.Find("127.0.0.1\\nodeC") && b.Find(display));
    auto generic=orphan;generic.code="HANDSHAKE_ERROR";generic.action="RETRYING";
    generic.sourceId.clear();
    CHECK(!b.Accept(generic));
    auto sibling=orphan;sibling.ip="127.0.0.2";
    CHECK(b.Accept(sibling));
    auto newgood=orphan;newgood.hostKey="127.0.0.1\\nodeC";newgood.code="HEALTHY";
    newgood.sourceId.clear(); // A successful HELLO/DONE has no service ID.
    newgood.watchRoot="d:/data/A/child/";
    newgood.action="RECOVERED";newgood.error=0;newgood.confirmedInventory=true;
    newgood.when=149;
    CHECK(!b.Accept(newgood) && b.Find(display));
    newgood.when=151;
    CHECK(b.Accept(newgood) && !b.Find(display));
    CHECK(b.Find(newgood.hostKey)->front().note.code=="OVERLAP");
    CHECK(b.Find(newgood.hostKey)->front().resolved==151);
    CHECK(b.Find(newgood.hostKey)->front().note.sourceId==orphan.sourceId);
    CHECK(b.Find("!"+Key(sibling))->front().resolved==0);
    auto invalid=other;invalid.ip="127.0.0.2";CHECK(!b.Accept(invalid));
    invalid=orphan;invalid.watchRoot.clear();CHECK(!b.Accept(invalid));
    invalid=newgood;invalid.hostKey.clear();CHECK(!b.Accept(invalid));
    invalid=other;invalid.action="BLOCKED\r\nHEALTHY";CHECK(!b.Accept(invalid));
    invalid=other;invalid.sourceId[1]='|';CHECK(!b.Accept(invalid));
    invalid=other;invalid.code="MOVED|RECOVERED";CHECK(!b.Accept(invalid));
    invalid=other;invalid.hostKey=display;CHECK(!b.Accept(invalid));
    CHECK(b.Find(other.hostKey)->front().count==1 && b.Find(other.hostKey)->front().resolved==0);
    auto prior=orphan;prior.when=160;prior.watchRoot="D:\\Data\\Second";
    auto bound=prior;bound.hostKey="127.0.0.1\\real";bound.when=161;bound.code="MOVED";
    bound.action="RECOVERED";bound.error=0;
    CHECK(b.Accept(prior) && b.Accept(bound));
    bound.when=162;bound.code="HEALTHY";bound.sourceId.clear();bound.confirmedInventory=true;
    CHECK(b.Accept(bound));
    CHECK(!b.Find("!"+Key(prior)) && b.Find(bound.hostKey)->size()==2);
    CHECK(b.Find(bound.hostKey)->at(1).note.code=="OVERLAP");
    invalid=other;invalid.detail.assign(4097,'x');CHECK(!b.Accept(invalid));
    invalid=other;invalid.watchRoot="D:\\path|id";CHECK(!b.Accept(invalid));
    for(unsigned i=1;i<=100;++i){
        auto p=n;p.when=200+i;p.hostKey="127.0.0.1\\source"+std::to_string(i);
        for(unsigned j=0;j<8;++j){p.error=j;CHECK(b.Accept(p));}
        CHECK(b.Find(p.hostKey)->size()==Depth);
    }
    bool truncated=false;
    const auto saved=b.Save(truncated);
    CHECK(!truncated);
    Book loaded;
    CHECK(loaded.Load(saved));
    CHECK(loaded.Save(truncated)==saved);
    CHECK(loaded.Find(other.hostKey)->front().note.detail==other.detail);
    CHECK(loaded.Find(n.hostKey)->front().note.code=="CONNECTION_LOST");
    CHECK(loaded.Find(n.hostKey)->at(1).note.detail==fresh.detail);
    CHECK(!loaded.Load(saved.substr(0,saved.size()-1)));
    CHECK(!loaded.Load("FSNOTE1 99999999999999999999999999999"));
    CHECK(!loaded.Load("invalid"));
    CHECK(loaded.Save(truncated)==saved);
    CHECK(loaded.Forget(n.hostKey) && !loaded.Find(n.hostKey));
    CHECK(loaded.Find(other.hostKey));
    CHECK(ui_host_root_scope::ProfileSection(L"D:\\Data")!=ui_host_root_scope::ProfileSection(L"E:\\Data"));
    std::cout<<"PASS NOTE grouping, late READY/MOVED, failed attempts, DONE-only recovery, unbound overlap, diagnostic-only keys, 100 sources, persistence and corruption\n";
}
