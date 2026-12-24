// Deterministic failure injection. No services, registry keys or network.
namespace {
using namespace filesync_manager;
struct Trial {
    std::string sequence;
    char fault=' ';
    bool running=true,current=false,online=true,wasStopped=false;
    explicit Trial(bool active=true,bool managed=false):running(active),current(managed),online(active){}
    void Step(char phase){
        sequence+=phase;
        if(phase==fault)throw Problem{ERROR_WRITE_FAULT,L"injected"};
    }
    void Preflight(Request r){Step('p');TEST(r!=Request::NewSource||!running);}
    void Host(){Step('h');}
    void Revalidate(){Step('v');}
    void Backup(){Step('b');}
    void Drain(){TEST(online);Step('d');wasStopped=true;online=false;}
    void Commit(){TEST(!online);Step('c');}
    void Resume(){TEST(!online&&wasStopped);Step('r');online=true;}
    void Finish(){TEST(online==running);Step('f');}
    void Rollback(){Step('u');if(wasStopped)online=true;}
};
void ExerciseEnable(){
    for(bool active:{true,false}){
        Trial check(active);RunEnable(check,Request::Check);TEST(check.sequence=="p");
        Trial noop(active,true);RunEnable(noop,Request::Enable);TEST(noop.sequence=="phv");
        Trial ok(active);RunEnable(ok,Request::Enable);TEST(ok.sequence==(active?"phvbdcrf":"phvbcf"));
        for(auto c:ok.sequence){
            Trial x(active);x.fault=c;
            try{RunEnable(x,Request::Enable);TEST(false);}catch(const Problem& e){TEST(e.code==ERROR_WRITE_FAULT);}
            TEST(x.online==active);
            auto steps=ok.sequence.substr(0,ok.sequence.find(c)+1);
            TEST(x.sequence==(steps.find('b')==std::string::npos?steps:steps+"u"));
        }
    }
    Trial fresh(false);RunEnable(fresh,Request::NewSource);TEST(fresh.sequence=="phvbcf");
    HKEY k=(HKEY)(size_t)0x201,display=(HKEY)(size_t)0x202;
    EnableBackup backup{k,display};
    // Exercise the actual journal against exact-value simulated registry keys.
    for(bool managed:{false,true}){
        fake::values.clear();
        Set(k,L"Token",L"dummy");Set(k,L"WatchRoot",L"D:\\Data");
        Set(k,L"QueueDirectory",L"test_queue");SetNum(k,L"ManagerPending",0);
        Set(display,L"WatchRoot",L"D:\\Data");
        if(managed){
            Set(k,L"StableWatchRoot",L"D:\\Original");Set(k,L"ManagerScope",L"D:\\");
            Set(k,L"ManagerFolderId",Text(40,L'A'));Set(k,L"ManagerHash",Text(64,L'B'));
            SetNum(k,L"ManagerInFolder",1);SetNum(k,L"ManagerExpected",1);
            SetNum(k,L"ManagerById",0);SetNum(k,L"ManagerEnabled",1);SetNum(display,L"ManagerById",0);
        }
        auto previous=fake::values;
        for(int fault=0;fault<=11;++fault){
            backup.Save();
            fake::failWrite=fault;
            try{
                backup.Begin();
                Set(k,L"StableWatchRoot",L"D:\\Data");Set(k,L"ManagerFolderId",Text(40,L'C'));
                Set(k,L"ManagerHash",Text(64,L'D'));Set(k,L"ManagerScope",L"D:\\Data");
                SetNum(k,L"ManagerById",1);SetNum(k,L"ManagerInFolder",0);SetNum(k,L"ManagerExpected",0);
                SetNum(k,L"ManagerEnabled",1);SetNum(display,L"ManagerById",1);
                backup.Publish();TEST(fault==11);
            }catch(const Problem& e){TEST(fault<11&&e.code==ERROR_WRITE_FAULT);}
            fake::failWrite=-1;
            // Inject an additional interruption during undo. Worker must be
            // fenced from loading a mixed configuration until restore succeeds.
            if(fault==11&&managed){
                fake::failWrite=3;
                try{backup.Restore();TEST(false);}catch(const Problem& e){TEST(e.code==ERROR_WRITE_FAULT);}
                TEST(Number(k,L"ManagerPending")==1);
            }
            backup.Restore();backup.Clear();
            TEST(fake::values==previous);
        }
        backup.Save();backup.Begin();
        SetNum(k,EnableBackup::undo,0xFFFFFFFF);
        try{backup.Restore();TEST(false);}catch(const Problem& e){TEST(e.code==ERROR_INVALID_DATA);}
        TEST(Number(k,L"ManagerPending")==1);
    }
    fake::values.clear();
}
}
