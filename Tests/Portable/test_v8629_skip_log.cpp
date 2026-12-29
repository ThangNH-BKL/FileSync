#include "../../Common/LogFolderPolicy.h"
#include "../../Common/ExtensionFilter.h"
#include "../../Common/DurableEventLog.h"
#include <cassert>
#include <chrono>
#include <iostream>
using namespace fsyn;
using namespace fsyn::log_folder;
int main(){
    for(const auto* spec:{"*","","*.txt,*.log","*.log,*"}){
        ExtensionFilter filter;filter.Parse(spec);
        assert(filter.Accept("NG_log/a.LOG"));
        filter.SetSkipLog(true);
        for(const auto* p:{"a.log","a.LOG","a.LoG","dir/a.log","NG_log/a.log","a.log. ",".log","client_conn.log","client_conn.log.old","Logs/a.txt","Log/a.txt"})assert(!filter.Accept(p));
        for(const auto* p:{"a.txt","dir.log/a.txt","NG_log/a.txt"}){
            assert(filter.Accept(p));
        }
        assert(!ExcludedFile("a.log.old",true));assert(!ExcludedFile("a.log.txt",true));
        assert(!ExcludedFile("folder.log/data.xml",true));
        assert(!ExcludedDirectory("folder.log"));
        assert(ExcludedFile(L"a/\u65e5\u5fd7.LOG",true));
        ExtensionFilter copied=filter;assert(copied.SkipLog()&&!copied.Accept("file.log"));
        filter.SetSkipLog(false);assert(filter.Accept("NG_log/a.LOG"));
        assert(!filter.Accept("client_conn.log"));assert(!filter.Accept("Logs/x.txt"));
    }
    ExtensionFilter folders;folders.Parse("*.csv");
    assert(folders.SetFolderSpec("Keep") && folders.SetExclusionSpecs("Private","secret.csv"));
    assert(folders.AcceptDirectory("") && folders.AcceptDirectory("Ab\\Keep\\Empty"));
    assert(!folders.AcceptDirectory("Ab") && folders.AcceptDirectory("Ab",false));
    assert(!folders.AcceptDirectory("Ab\\Keep\\Private",false));
    assert(!folders.AcceptDirectory("Ab\\Keep\\Log")&&!folders.AcceptDirectory("Log\\Keep"));
    DirTimesMsg times;times.entries.push_back({"",{111,222}});
    times.entries.push_back({u8"Ab\\Keep\\Thư mục",{133000000000000001ULL,133000000000000002ULL}});
    std::vector<uint8_t> bytes;
    assert(Marshal(times,bytes));
    DirTimesMsg decoded;
    assert(Unmarshal(bytes.data(),uint32_t(bytes.size()),decoded) && decoded.entries.size()==2);
    assert(decoded.entries[0].relPath.empty() && decoded.entries[1].relPath==times.entries[1].relPath &&
        decoded.entries[1].times==times.entries[1].times);
    for(size_t p=0;p<bytes.size();++p)assert(!Unmarshal(bytes.data(),uint32_t(p),decoded));
    times.entries[0].times.created=0;
    assert(!Marshal(times,bytes));
    ExtensionFilter only;only.Parse("*.log");only.SetSkipLog(true);assert(!only.Accept("x.log")&&!only.Accept("x.txt"));
    FileEventMsg e{};e.action=FileAction::Renamed;e.relPath="a.LOG";e.newRelPath="a.xml";e.size=123;
    assert(NormalizeEvent(e,true)&&e.action==FileAction::Created&&e.relPath=="a.xml"&&e.newRelPath.empty()&&e.size==123);
    e.action=FileAction::Renamed;e.relPath="a.xml";e.newRelPath="a.log";assert(!NormalizeEvent(e,true));
    assert(NormalizeEvent(e,false));
    e.action=FileAction::Modified;e.relPath="a.log";e.newRelPath.clear();assert(!NormalizeEvent(e,true)&&NormalizeEvent(e,false));
    // Actual wire codec, both flag values, truncated/extended/invalid payloads.
    for(uint8_t flag:{uint8_t(0),uint8_t(1)}){
        HelloAckMsg a{};a.ok=1;a.serverTimeMs=123456789;a.skipLogFiles=flag;
        std::vector<uint8_t> wire;assert(Marshal(a,wire)&&wire.size()==13);
        HelloAckMsg b{};assert(Unmarshal(wire.data(),static_cast<uint32_t>(wire.size()),b));
        assert(b.ok==1&&b.serverTimeMs==a.serverTimeMs&&b.skipLogFiles==flag);
        assert(!Unmarshal(wire.data(),9,b));wire[9]=2;assert(!Unmarshal(wire.data(),13,b));
        wire[9]=flag;wire.push_back(0);assert(!Unmarshal(wire.data(),14,b));
    }
    HelloAckMsg bad{};bad.skipLogFiles=2;std::vector<uint8_t> wire;assert(!Marshal(bad,wire));
    // Replay the real durable queue with a previously accepted .log record.
    namespace fs=std::filesystem;
    const auto root=fs::temp_directory_path()/("fsync8629_"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    assert(fs::create_directory(root));
    {DurableEventLog q(root/"events.wal");assert(q.Open());FileEventMsg x{};x.action=FileAction::Modified;x.relPath="Data/atm.log";assert(q.Push(x));x.relPath="Data/keep.xml";assert(q.Push(x));}
    {DurableEventLog q(root/"events.wal");assert(q.Open());for(auto x:q.UnsentBatch(32))if(!NormalizeEvent(x.event,true))assert(q.AckMissing(x.seq));assert(q.Size()==1);}
    {DurableEventLog q(root/"events.wal");assert(q.Open());auto b=q.UnsentBatch(32);assert(b.size()==1&&b[0].event.relPath=="Data/keep.xml");}
    fs::remove_all(root);
    std::cout<<"PASS V8629 optional .log exclusion, All override, rename, WAL replay and actual HELLO_ACK wire codec\n";
}
