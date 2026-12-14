#include "../../Common/ClientReportPolicy.h"
#include "../../Common/LogFolderPolicy.h"
#include "../../Common/GlobalTransferControl.h"
#include <cassert>
#include <iostream>
int main(){
 using namespace fsyn;using namespace client_report;
 static_assert(kVersion==14 && static_cast<unsigned>(MsgType::CLIENT_REPORT_ACK)==33);
 assert(Ready(true,true,false,false));assert(!Ready(false,true,false,false));
 assert(!Ready(true,false,false,false));assert(!Ready(true,true,true,false));assert(!Ready(true,true,false,true));
 assert(ClientReady(0,0,0,false,false));assert(!ClientReady(1,0,0,false,false));
 assert(!ClientReady(0,1,0,false,false));assert(!ClientReady(0,0,1,false,false));
 assert(!ClientReady(0,0,0,true,false));assert(!ClientReady(0,0,0,false,true));
 assert(!CanAppend(0,0));assert(!CanAppend(0,kChunkBytes+1));assert(!CanAppend(kMaxBytes,1));
 assert(!CanAppend(UINT64_MAX,1));assert(CanAppend(kMaxBytes-1,1));
 uint64_t n=0;while(n<kMaxBytes){assert(CanAppend(n,kChunkBytes));n+=kChunkBytes;}assert(n==kMaxBytes);
 assert(log_folder::ExcludedFile(L"D:\\a\\LOGS\\b.log"));assert(log_folder::ExcludedDirectory("D:/Logs/"));
 assert(log_folder::ExcludedFile("CLIENT_CONN.LOG.OLD"));assert(log_folder::ExcludedFile("a/client_conn.log. "));
 assert(!log_folder::ExcludedFile("other.log"));assert(!log_folder::ExcludedFile("NG_logs/a.log"));
 assert(!log_folder::ExcludedFile("Logs"));
 FileEventMsg e{};e.action=FileAction::Renamed;e.relPath="Logs/a.txt";e.newRelPath="Data/a.txt";
 assert(log_folder::NormalizeEvent(e)&&e.action==FileAction::Created&&e.relPath=="Data/a.txt");
 GlobalTransferControl gate(2);int a=0,b=0;
 assert(gate.TryEnterReport());assert(!gate.TryEnterReport());
 assert(gate.TryEnter(&a));assert(!gate.TryEnter(&b));
 gate.LeaveReport();assert(!gate.TryEnterReport());assert(gate.TryEnter(&b));
 gate.Leave(&a);gate.Leave(&b);assert(gate.TryEnterReport());gate.LeaveReport();assert(gate.Active()==0);
 std::cout<<"PASS V8628 report bounds, readiness and Log/Logs/live diagnostic exclusion\n";
}
