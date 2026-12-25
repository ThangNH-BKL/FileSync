#define FSYNC_LSM_TEST_MEMTABLE_LIMIT 3
#define NOMINMAX
#include <windows.h>
#include "ServerLsmBaselineIndex.h"
using namespace fsyn;
namespace fs=std::filesystem;
int main(){
    auto root=fs::temp_directory_path()/("ProofIndex-"+std::to_string(GetTickCount64()));
    if(!fs::create_directory(root))return 1;
    auto state=root/L".fsync_state"/L"retention_history_v8620"/L"records";
    std::string val;
    for(int pass=0;pass<3;pass++){
        ServerLsmBaselineIndex index(root,ServerLsmBaselineIndex::Namespace::LatestContent);
        std::string got;
        if(pass&&(!index.Find(state,L"same",got)||got!=val))return 2;
        for(int i=0;i<30;i++){
            val=std::string(40,char(i+pass*40));val[0]=0;
            if(!index.Reserve(state,L"same",val)||
               !index.Reserve(state,L"other1",val)||
               !index.Reserve(state,L"other2",val)||
               !index.Find(state,L"same",got)||got!=val)return 3;
            auto before=index.GetStats().walBytes;
            if(!index.Reserve(state,L"same",val)||before!=index.GetStats().walBytes)return 4;
        }
        val[5]='x';
        if(!index.Reserve(state,L"same",val))return 5;
    }
    ServerLsmBaselineIndex immutable(root);
    if(immutable.Reserve(state,L"same",val))return 6;
    std::puts("PASS latest exact bytes across compaction and replay, duplicate proof no WAL append, baseline immutable");
}
