#include "../../Common/LogFolderPolicy.h"
#include "../../Common/ExtensionFilter.h"
#include "../../Common/DurableEventLog.h"
#include <cassert>
#include <chrono>
#include <iostream>
using namespace fsyn;
using namespace fsyn::log_folder;
int main() {
    for (auto path : {"Log/a.txt", "CAMERA_1\\Log\\2026\\11\\a.rtf", "a/lOG/b/c.xml",
         "LOG\\a", "a/Logs/b.xml", "a/lOgS/b.log", "client_conn.log", "x/CLIENT_CONN.LOG.OLD", "a\\Log. \\b.txt", "a//log//b.txt", "a\\Log\\"}) assert(ExcludedFile(path));
    for (auto path : {"NG_log/a.txt", "LogBackup/a.rtf", "catalog/a.log", 
         "a/Log.txt", "a/Log", "Log", "LOG.rtf", "a/My Log/b.txt"}) assert(!ExcludedFile(path));
    assert(ExcludedDirectory(L"D:\\Project\\Log"));
    assert(ExcludedDirectory(L"E:\\Log\\Release\\"));
    assert(!ExcludedDirectory(L"F:\\Project\\NG_log"));
    assert(DirectoryName(L"lOg")); assert(!DirectoryName(L"LogBackup"));
    assert(ExcludedFile(L"CAMERA_2\\Log\\\u65e5\u5fd7.rtf"));
    ExtensionFilter filter;
    for (const auto* spec : {"*", "", "*.rtf,*.txt,*.log", "*.xml,*"}) {
        filter.Parse(spec);
        assert(!filter.Accept("CAMERA_1/Log/2026/a.rtf"));
        assert(!filter.Accept("Log/a.txt"));
        assert(filter.Accept("NG_log/a.rtf"));
        assert(filter.Accept("LogBackup/a.log"));
        assert(filter.Accept("outside.txt"));
    }
    filter.Parse("*.rtf"); assert(!filter.Accept("outside.txt"));
    filter.Parse("*"); assert(filter.Accept("Log"));
    FileEventMsg event{};event.action=FileAction::Renamed;
    event.relPath="CAMERA_1/Log/a.rtf";event.newRelPath="NG_log/a.rtf";event.size=100;
    assert(NormalizeEvent(event));assert(event.action==FileAction::Created);
    assert(event.relPath=="NG_log/a.rtf" && event.newRelPath.empty() && event.size==100);
    event.action=FileAction::Renamed;event.relPath="Data/a.rtf";event.newRelPath="Data/LOG/a.rtf";
    assert(!NormalizeEvent(event));
    event.relPath="Log/a.rtf";event.newRelPath="Log/b.rtf";assert(!NormalizeEvent(event));
    event.action=FileAction::Modified;event.relPath="Log/a.rtf";event.newRelPath.clear();assert(!NormalizeEvent(event));
    event.action=FileAction::Renamed;event.relPath="Data/a.tmp";event.newRelPath="Data/a.rtf";
    assert(NormalizeEvent(event) && event.action==FileAction::Renamed);
    // Real persistent WAL replay: discard only excluded intent records,
    // preserve an eligible move out of Log and acknowledge its final path.
    namespace fs=std::filesystem;
    const auto root=fs::temp_directory_path()/("filesync_v8618_wal_"+
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    assert(fs::create_directory(root));
    const auto wal=root/"events.wal";
    {
        DurableEventLog queue(wal);assert(queue.Open());
        FileEventMsg e{};e.action=FileAction::Modified;e.relPath="Log/old.txt";
        assert(queue.Push(e));
        e.relPath="Logs/old.txt";assert(queue.Push(e));
        e.relPath="client_conn.log";assert(queue.Push(e));
        e.relPath="NG_log/keep.txt";assert(queue.Push(e));
        e.action=FileAction::Renamed;e.relPath="Log/move.txt";e.newRelPath="Data/move.txt";
        assert(queue.Push(e));
    }
    {
        DurableEventLog queue(wal);assert(queue.Open());
        for(auto entry:queue.UnsentBatch(32)) {
            if(!NormalizeEvent(entry.event)) assert(queue.AckMissing(entry.seq));
            else if(entry.event.relPath=="Data/move.txt") {
                queue.MarkSent(entry.seq);assert(queue.AckSentPath(entry.event.relPath));
            }
        }
        assert(queue.Size()==1);
    }
    {
        DurableEventLog queue(wal);assert(queue.Open());
        const auto batch=queue.UnsentBatch(32);
        assert(batch.size()==1 && batch[0].event.relPath=="NG_log/keep.txt");
    }
    fs::remove_all(root);
    // Simulate large watcher bursts: policy has no heap allocations for checks.
    unsigned accepted=0;
    for(unsigned i=0;i<1000000;++i) if(!ExcludedFile(i%2?"CAMERA_1/Log/a.txt":"NG_log/a.txt")) ++accepted;
    assert(accepted==500000);
    std::cout<<"PASS V8.6.18 Log folder policy, real extension filter, rename, WAL replay and burst tests\n";
}
