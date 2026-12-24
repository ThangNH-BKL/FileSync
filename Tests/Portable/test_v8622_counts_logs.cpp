#include "../../Common/ClientPresence.h"
#include "../../Common/CompactSyncLog.h"
#include "../../FileServer/HostReport.h"
#include <cassert>
#include <iostream>
using namespace fsyn;
int main(){
 ClientPresence p;
 auto paused=[](const std::string& k){return k=="paused";};
 p.RememberOffline("offline","10.0.0.5", "D:\\Source");
 p.ReconcileDetailed({{"a","10.0.0.1","D:\\Source",HostSyncState::Done},
 {"b","10.0.0.2","E:\\Source",HostSyncState::Syncing},
 {"error","10.0.0.3","D:\\Source",HostSyncState::Error},
 {"paused","10.0.0.4","D:\\Source",HostSyncState::Done}});
 auto c=p.CountSync(paused);assert(c.done==1 && c.syncing==1 && c.error==1 && c.paused==1 && c.offline==1 && c.NotDone()==4 && c.Total()==5);
 p.SortForDisplay(paused);assert(p.CountSync(paused).Total()==5);
 p.ReconcileDetailed({{"a","10.0.0.1","D:\\Source",HostSyncState::Done},{"a","10.0.0.1","D:\\Source",HostSyncState::Syncing}});
 c=p.CountSync(paused);assert(c.done==0 && c.syncing==1 && c.NotDone()==5);
 p.Clear();assert(p.CountSync(paused).Total()==0);
 ClientPresence relocated;
 ClientConnectionInfo previous{"192.168.0.97\\ABC","192.168.0.97","D:\\Source"};
 previous.relocatedRoot="D:\\Source";
 previous.files={120,120,true,false,120};
 relocated.ReconcileDetailed({previous});
 relocated.ReconcileDetailed({},{{previous,1796960000}});
 auto current=previous;
 current.relocatedRoot="D:\\Source\\TEST";
 current.files={7,2,true,true,2};
 relocated.ReconcileDetailed({current});
 const auto& entry=relocated.Entries().front();
 assert(entry.files.total==7&&entry.files.copied==2&&entry.files.partial);
 assert(!entry.lastOffline.known&&entry.relocatedRoot=="D:\\Source\\TEST");
 host_report::Counts processed;processed.Add(entry.files);
 assert(processed.copied==2&&processed.total==7);
 TransferProgress skips,otherSkips;
 skips.RecordSkip(TransferProgress::SkipReason::ClientDeletedBeforeTransfer);
 otherSkips.RecordSkip(TransferProgress::SkipReason::ClientDeletedDuringTransfer);
 otherSkips.RecordSkip(TransferProgress::SkipReason::RetentionPolicy);
 skips.Accumulate(otherSkips);
 assert(skips.skipped==3&&skips.skippedClientBeforeTransfer==1);
 assert(skips.skippedClientDuringTransfer==1&&skips.skippedByRetentionPolicy==1);
 using namespace compact_log;
 auto ctx=Context("192.168.0.97","D:\\Project Name");
 assert(ctx=="ip=192.168.0.97 root=\"D:\\Project Name\" | ");
 assert(Context("","")=="ip=? | ");
 assert(Start("Data\\A.xml",1024)=="START \"Data\\A.xml\" bytes=1024");
 assert(Done("Data\\A.xml",1024,12)=="DONE \"Data\\A.xml\" bytes=1024 SHA256=PASS bytes_r=12");
 assert(Quote("a\nb\r\tc\"").find('\n')==std::string::npos);
 assert(Quote("a\"b")=="\"a\"\"b\"");
 std::vector<ClientConnectionInfo> live;for(int i=0;i<512;++i)live.push_back({std::to_string(i),"10.0.0.1","D:\\Source",i%2?HostSyncState::Done:HostSyncState::Syncing});
 p.ReconcileDetailed(live);c=p.CountSync(paused);assert(c.done==256 && c.NotDone()==256 && c.Total()==512);
 std::cout<<"PASS V8622 counts, transitions, 512 hosts, contextual compact log formatting\n";
}
