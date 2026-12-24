// Included by Manager.cpp inside filesync_manager for the embedded Control only.
// Only the allowlisted Manager metadata is journaled. Never copy connection
// settings, service SIDs, queue locations or user data to SourceDisplay.
struct EnableBackup {
    HKEY k,display;
    struct Field {const wchar_t* name; DWORD type; bool publicValue;};
    static inline constexpr Field fields[]={
        {L"StableWatchRoot",REG_SZ,false},{L"ManagerFolderId",REG_SZ,false},
        {L"ManagerHash",REG_SZ,false},{L"ManagerScope",REG_SZ,false},
        {L"ManagerById",REG_DWORD,false},{L"ManagerInFolder",REG_DWORD,false},
        {L"ManagerExpected",REG_DWORD,false},{L"ManagerEnabled",REG_DWORD,false},
        {L"ManagerById",REG_DWORD,true}
    };
    static constexpr DWORD valid=0x10000;
    static inline constexpr wchar_t undo[]=L"ManagerEnableUndo";
    static Text BackupName(size_t i){return L"ManagerEnableOld"+std::to_wstring(i);}
    static void Erase(HKEY key,const wchar_t* name){
        const auto err=RegDeleteValueW(key,name);
        if(err!=ERROR_FILE_NOT_FOUND)Check(err,Text(L"Cannot clear ")+name);
    }
    static bool CopyValue(HKEY src,const wchar_t* from,HKEY dst,const wchar_t* to,DWORD expected){
        DWORD bytes=0,type=0;
        auto e=RegQueryValueExW(src,from,nullptr,&type,nullptr,&bytes);
        if(e==ERROR_FILE_NOT_FOUND)return false;
        Check(e,Text(L"Cannot inspect ")+from);
        Require(type==expected && (type==REG_DWORD?bytes==4:bytes>=2&&bytes<=65536&&!(bytes%2)),
            Text(L"Invalid Manager field ")+from);
        std::vector<BYTE> data(bytes);
        Check(RegQueryValueExW(src,from,nullptr,&type,data.data(),&bytes),Text(L"Cannot read ")+from);
        Require(type==expected&&bytes==data.size(),L"Manager metadata changed");
        Check(RegSetValueExW(dst,to,0,type,data.data(),bytes),Text(L"Cannot save ")+to);
        return true;
    }
    void Save(){
        DWORD mask=valid;
        for(size_t i=0;i<_countof(fields);++i){
            const auto& f=fields[i];
            if(CopyValue(f.publicValue?display:k,f.name,k,BackupName(i).c_str(),f.type))mask|=1u<<i;
        }
        SetNum(k,undo,mask);
        Flush(k);
    }
    void Begin(){SetNum(k,L"ManagerPending",1);Flush(k);}
    void Publish(){
        Flush(display);
        Flush(k);
        SetNum(k,L"ManagerPending",0);
        Flush(k);
    }
    void Restore(){
        const auto mask=Number(k,undo);
        Require((mask&~((1u<<_countof(fields))-1u))==valid,L"Incomplete Manager backup");
        Begin();
        for(size_t i=0;i<_countof(fields);++i){
            const auto& f=fields[i];
            auto dst=f.publicValue?display:k;
            if(mask&(1u<<i)){
                Require(CopyValue(k,BackupName(i).c_str(),dst,f.name,f.type),L"Missing Manager backup field");
            }else Erase(dst,f.name);
        }
        Publish();
    }
    void Clear(){
        Erase(k,undo);
        for(size_t i=0;i<_countof(fields);++i)Erase(k,BackupName(i).c_str());
    }
};

// Guarded by the same enrollment mutex as Enable and relocation. A power
// interruption must never cause an unrelated worker to start or be stopped.
void RepairEnable(HKEY k,const Text& id){
    if(!Number(k,EnableBackup::undo))return;
    Require(!Number(k,L"ManagerJournal"),L"Another move is pending",ERROR_BUSY);
    auto display=Key(ServiceKey(id)+L"\\SourceDisplay",true);
    EnableBackup backup{k,display.get()};
    if(Number(k,L"ManagerPending")){
        auto service=OpenServiceByName(prefix+id,SERVICE_QUERY_STATUS);
        Require(Status(service.get()).dwCurrentState==SERVICE_STOPPED,
            L"Wait for the source to stop before recovering enrollment",ERROR_BUSY);
        backup.Restore();
    }
    // Pending==0 means all metadata was either committed or never modified.
    // A protected marker with the same ID is reusable on the next enable.
    backup.Clear();
}

Text StateLabel(DWORD state){
    switch(state){
    case SERVICE_RUNNING:return L"Running";
    case SERVICE_STOPPED:return L"Stopped";
    case SERVICE_START_PENDING:return L"Starting";
    case SERVICE_STOP_PENDING:return L"Stopping";
    default:return L"SCM state "+std::to_wstring(state);
    }
}
template<class Pin> Text ProbeHost(Pin& pin,const Text& image){
    pin.TrustedImage(image,false);
    Require(IsControllerV2(image)&&SupportsSourceCheck(image),
        L"Update FileClientControl.exe in Program Files. Keep existing source services.",ERROR_REVISION_MISMATCH);
    auto scm=OpenManager();
    Service host(OpenServiceW(scm.get(),managerName,SERVICE_QUERY_CONFIG|SERVICE_QUERY_STATUS),CloseServiceHandle);
    if(!host){
        const auto error=GetLastError();
        Check(error==ERROR_SERVICE_DOES_NOT_EXIST?ERROR_SUCCESS:error,L"Cannot inspect Manager");
        return L"not installed";
    }
    const ScmConfig cfg(host.get());
    Require(cfg.type==SERVICE_WIN32_OWN_PROCESS && Equal(cfg.account,L"LocalSystem"),L"Unexpected Manager service",ERROR_SERVICE_EXISTS);
    Require(cfg.startup!=SERVICE_DISABLED,L"Manager disabled by administrator",ERROR_SERVICE_DISABLED);
    const auto st=Status(host.get()).dwCurrentState;
    if(!Equal(cfg.image,HostCommand(image))){
        const Text suffix=L"\" --service";
        Require(cfg.image.size()>suffix.size()+1&&cfg.image[0]==L'"'&&
            cfg.image.substr(cfg.image.size()-suffix.size())==suffix,L"Conflicting Manager command",ERROR_SERVICE_EXISTS);
        auto old=cfg.image.substr(1,cfg.image.size()-suffix.size()-1);
        Require(Equal(fs::path(old).filename().wstring(),L"FileSyncManager.exe")&&Equal(cfg.display,L"FileSync Manager"),
            L"Conflicting Manager installation",ERROR_SERVICE_EXISTS);
        pin.TrustedImage(old,false);
        Require(st==SERVICE_STOPPED,L"Stop only the legacy Manager before enabling tracking.",ERROR_BUSY);
        return L"legacy, stopped";
    }
    Require(st==SERVICE_RUNNING||st==SERVICE_STOPPED,L"Manager is "+StateLabel(st)+L". Retry when stable.",ERROR_BUSY);
    return StateLabel(st);
}

enum class Request {Check,Enable,NewSource};

// The scheduling policy is also exercised with fault-injected operations in
// EmbeddedTests. Keep the worker stop separate from the operator's Disable.
template<class Op> void RunEnable(Op& op,Request request){
    op.Preflight(request);
    if(request==Request::Check)return;
    op.Host();
    op.Revalidate();
    if(op.current)return;
    try{
        op.Backup();
        if(op.running)op.Drain();
        op.Commit();
        if(op.running)op.Resume();
        op.Finish();
    }catch(...){
        op.Rollback();
        throw;
    }
}

struct EnableSource {
    Worker& w;
    Pinned pin;
    Registry display{nullptr,RegCloseKey};
    SERVICE_STATUS_PROCESS initial{};
    Text path,folder,hash,stable,hostStatus,createdId,stage=L"Registration",outcome;
    bool running=false,current=false,hadMarker=false,wasDisabled=false;
    bool stopAccepted=false,stoppedCleanly=false,started=false,dirty=false,backedUp=false;
    DWORD startedPid=0;
    explicit EnableSource(Worker& source):w(source),path(source.path){}
    EnableBackup Journal()const{return {w.key.get(),display.get()};}
    void Preflight(Request request){
        const bool check=request==Request::Check;
        const auto k=w.key.get();
        if(!check&&Number(k,EnableBackup::undo)) {
            // A partial configuration cannot be used to construct a Worker.
            // Tick handles interrupted pending writes before loading it.
            Require(!Number(k,L"ManagerPending"),L"Interrupted enrollment. Wait for Manager recovery.",ERROR_BUSY);
            RepairEnable(k,w.id);
        }
        Require(!Number(k,L"ManagerJournal")&&!Number(k,L"ManagerPending"),
            L"Unfinished operation. Resolve the previous move or enrollment first.",ERROR_BUSY);
        w.Validate();
        stable=Get(k,L"StableWatchRoot",false);
        if(stable.empty())stable=Get(k,L"WatchRoot");
        display=Key(ServiceKey(w.id)+L"\\SourceDisplay",!check);
        Require(Equal(Normalize(Get(display.get(),L"WatchRoot")),path),L"Control and service watch folders differ");
        stage=L"Client state";
        initial=Status(w.scm.get());
        const bool live=initial.dwCurrentState==SERVICE_RUNNING;
        Require(live||initial.dwCurrentState==SERVICE_STOPPED,
            L"Client is "+StateLabel(initial.dwCurrentState)+L". Retry after the transition.",ERROR_BUSY);
        wasDisabled=w.Disabled();
        // A disabled engine can have an idle SCM process after Windows boot.
        // Reloading that process is not permission to resume synchronization.
        running=live&&!wasDisabled;
        Require(!live||(initial.dwProcessId&&(!running||w.config.startup!=SERVICE_DISABLED)),
            L"Running service is disabled in Windows. Stop it before enabling Manager.",ERROR_BUSY);
        Require(request!=Request::NewSource||!live,L"New source already started",ERROR_BUSY);
        stage=L"Source overlap";
        CheckOverlap(w.id,path);
        stage=L"Worker image";
        hash=pin.TrustedImage(w.Exe(path),true);
        stage=w.folderMode?L"FolderService executable path":L"Data folder";
        folder=pin.Source(path,w.folderMode);
        if(w.enabled)Require(folder==w.folderId,L"Folder identity changed. Locate the original source first.",ERROR_DUP_NAME);
        stage=L"NTFS identity";
        Require(Equal(LocateDirectory(path,folder),path),L"NTFS identity does not resolve to the registered folder");
        stage=L"Identity marker";
        const auto existing=ReadIdentity(path);
        hadMarker=!existing.empty();
        Require(!hadMarker||existing==w.id,L"Marker belongs to another source: "+path,ERROR_DUP_NAME);
        if(!hadMarker)pin.CheckMarkerAccess(path);
        stage=L"Control and Manager";
        hostStatus=ProbeHost(pin,InstalledControl());
        current=w.enabled&&w.byId&&hadMarker&&Equal(hash,w.expectedHash)&&
            Number(display.get(),L"ManagerById")==1&&(!running||w.Ready(initial.dwProcessId));
        if(check){
            outcome=L"Client "+StateLabel(initial.dwCurrentState)+(wasDisabled?L" (manual stop)":L"")+
                (w.config.startup==SERVICE_DISABLED?L" (disabled)":L"")+L" | Manager "+hostStatus+
                (current?L" | NTFS tracking configured":L" | Enable Manager needed")+
                (w.enabled&&!Equal(hash,w.expectedHash)?L" | EXE changed, verify the release before enabling":L"")+
                (running&&!current?L" | Enable will stop and restart this Client":L"");
        }
    }
    void Host(){
        stage=L"Start Manager";
        EnsureHostAt<Pinned>(InstalledControl());
    }
    void VerifyService(){
        const ScmConfig cfg(w.scm.get());
        Require(cfg.type==w.config.type&&Equal(cfg.account,w.config.account)&&Equal(cfg.image,w.config.image)&&
            cfg.startup==w.config.startup&&Equal(Normalize(Get(w.key.get(),L"WatchRoot")),path)&&
            Number(w.key.get(),L"Published")==1&&w.Disabled()==wasDisabled,
            L"Client registration or stop request changed. Retry.",ERROR_BUSY);
    }
    void Revalidate(){
        stage=L"Recheck before stop";
        VerifyService();
        const auto now=Status(w.scm.get());
        Require(now.dwCurrentState==initial.dwCurrentState&&now.dwProcessId==initial.dwProcessId,
            L"Client state changed. Check again.",ERROR_BUSY);
        Require(ReadIdentity(path)==(hadMarker?w.id:Text()),L"Identity marker changed",ERROR_DUP_NAME);
        if(current)outcome=L"NTFS tracking already enabled | Client "+StateLabel(now.dwCurrentState)+
            (wasDisabled?L" (sync remains stopped)":L" (unchanged)");
    }
    void Backup(){
        stage=L"Back up Manager settings";
        Journal().Save();
        backedUp=true;
    }
    void Drain(){
        Revalidate();
        stage=L"Stop Client safely";
        SERVICE_STATUS tmp{};
        Win(ControlService(w.scm.get(),SERVICE_CONTROL_STOP,&tmp),L"Cannot request clean Client stop");
        stopAccepted=true;
        WaitStopped(w.scm.get());
        stoppedCleanly=true;
    }
    void Commit(){
        stage=L"Recheck stopped Client";
        VerifyService();
        if(!running&&initial.dwCurrentState==SERVICE_RUNNING&&wasDisabled){
            // A stopped engine in a live process must reload the new settings
            // on its next authorized Start. Never clear the operator marker.
            Drain();
            VerifyService();
        }
        Require(Status(w.scm.get()).dwCurrentState==SERVICE_STOPPED,L"Client no longer stopped",ERROR_BUSY);
        CheckOverlap(w.id,path);
        const auto k=w.key.get();
        dirty=true;
        Journal().Begin();
        stage=L"Create source marker";
        EnrollIdentity(path,w.id,&createdId);
        stage=L"Save NTFS registration";
        if(Get(k,L"StableWatchRoot",false).empty())Set(k,L"StableWatchRoot",stable);
        Set(k,L"ManagerFolderId",folder);
        Set(k,L"ManagerHash",hash);
        Set(k,L"ManagerScope",path);
        SetNum(k,L"ManagerById",1);
        SetNum(k,L"ManagerInFolder",w.folderMode?1:0);
        SetNum(k,L"ManagerExpected",running?1:0);
        SetNum(k,L"ManagerEnabled",1);
        SetNum(display.get(),L"ManagerById",1);
        Require(ReadIdentity(path)==w.id&&Get(k,L"StableWatchRoot")==stable&&
            Get(k,L"ManagerFolderId")==folder&&Get(k,L"ManagerHash")==hash&&
            Number(k,L"ManagerEnabled")==1&&Number(k,L"ManagerById")==1&&Number(display.get(),L"ManagerById")==1,
            L"Cannot verify NTFS registration");
        Journal().Publish();
    }
    void Launch(bool original){
        VerifyService();
        Require(!w.Disabled()&&Status(w.scm.get()).dwCurrentState==SERVICE_STOPPED,
            L"Manual stop or service transition detected. No restart.",ERROR_BUSY);
        if(!original||w.enabled)
            Require(ReadIdentity(path)==w.id,L"Marker missing or changed. Cannot safely restart.",ERROR_DUP_NAME);
        Win(StartServiceW(w.scm.get(),0,nullptr),L"Cannot start Client");
        if(!original)started=true;
        const auto until=GetTickCount64()+45000;
        for(;;){
            const auto s=Status(w.scm.get());
            if(!original&&s.dwProcessId){
                Require(!startedPid||s.dwProcessId==startedPid,L"Client process changed during start",ERROR_BUSY);
                startedPid=s.dwProcessId;
            }
            if(s.dwCurrentState==SERVICE_RUNNING&&((original&&!w.enabled)||w.Ready(s.dwProcessId)))return;
            Require(s.dwCurrentState==SERVICE_START_PENDING||s.dwCurrentState==SERVICE_RUNNING,
                L"Client did not reach Running",s.dwWin32ExitCode?s.dwWin32ExitCode:ERROR_SERVICE_NOT_ACTIVE);
            Require(GetTickCount64()<until,L"Client did not confirm the local watch folder in 45 seconds",ERROR_TIMEOUT);
            Sleep(150);
        }
    }
    void Resume(){
        stage=L"Restart and verify Client";
        Launch(false);
    }
    void Finish(){
        stage=L"Verify Client state";
        const auto s=Status(w.scm.get());
        Require(running?(s.dwCurrentState==SERVICE_RUNNING&&s.dwProcessId==startedPid&&w.Ready(startedPid)):
            s.dwCurrentState==SERVICE_STOPPED,L"Unexpected final Client state",ERROR_BUSY);
        outcome=running?L"NTFS enabled | Client restarted, watch folder ready":L"NTFS enabled | Client stayed stopped";
        // Publish is already durable. A cleanup failure must not undo a live
        // working configuration. The host can remove the stale journal later.
        try{Journal().Clear();}catch(...){outcome+=L" | Manager backup cleanup pending";}
    }
    void Rollback() noexcept{
        try{
            if(started){
                const auto s=Status(w.scm.get());
                if(s.dwCurrentState!=SERVICE_STOPPED){
                    Require(s.dwCurrentState==SERVICE_RUNNING&&startedPid&&s.dwProcessId==startedPid,
                        L"Client changed or still starting. No forced stop.",ERROR_BUSY);
                    Stop(w.scm.get());
                }
            }
            if(dirty){
                Require(Status(w.scm.get()).dwCurrentState==SERVICE_STOPPED,
                    L"Client not stopped. Settings left intact.",ERROR_BUSY);
                Journal().Restore();
                outcome=L"Previous registration restored";
            }
            if(backedUp){try{Journal().Clear();}catch(...){outcome+=L" | backup cleanup pending";}}
            if(!createdId.empty()&&!w.enabled){
                try{DeleteCreatedIdentity(path,createdId);}
                catch(const Problem& e){outcome+=L" | "+e.message;}
            }
            if(stoppedCleanly){
                if(w.Disabled()||w.config.startup==SERVICE_DISABLED){outcome+=L" | manual stop preserved";return;}
                Launch(true);
                outcome+=w.enabled?L" | original Client ready":L" | original service running, sync not verified";
            }else if(stopAccepted)outcome+=L" | stop not confirmed clean, check Client before restart";
            else outcome+=L" | no Client restart requested";
        }catch(const Problem& e){outcome+=L" | recovery needs attention: "+e.message+L" ("+std::to_wstring(e.code)+L")";}
        catch(...){outcome+=L" | verify Client and Manager settings";}
    }
};

DWORD SourceRequest(const Text& id,Text& detail,Request request) noexcept{
    try{
        Require(IsUserAnAdmin()!=FALSE,L"Administrator approval required",ERROR_ACCESS_DENIED);
        Worker w(id,request!=Request::Check);
        Handle gate;
        if(request!=Request::Check){
            gate.reset(CreateMutexW(nullptr,FALSE,(L"Global\\FileSyncClient_Managing_"+id).c_str()));
            Win(bool(gate),L"Cannot reserve this source for Manager setup");
        }
        EnableSource op(w);
        try{
            RunEnable(op,request);
            detail=op.outcome;
            return ERROR_SUCCESS;
        }catch(const Problem& e){
            detail=op.stage+L" | "+w.path+L"\r\n"+e.message;
            if(!op.outcome.empty())detail+=L"\r\n"+op.outcome;
            try{detail+=L" | Client "+StateLabel(Status(w.scm.get()).dwCurrentState);}catch(...){}
            return e.code;
        }
    }catch(const Problem& e){detail=L"Registration | "+e.message;return e.code;}
    catch(...){detail=L"Cannot complete Manager operation. Check Client status.";return ERROR_GEN_FAILURE;}
}
DWORD EnableForSource(const Text& id,Text& detail) noexcept{return SourceRequest(id,detail,Request::Enable);}
DWORD EnableNewSource(const Text& id,Text& detail) noexcept{return SourceRequest(id,detail,Request::NewSource);}
DWORD ConfirmNewSource(const Text& id,Text& detail) noexcept{
    try{
        Worker w(id,false);
        w.Validate();
        Require(w.enabled&&w.byId,L"NTFS tracking not configured",ERROR_NOT_READY);
        const auto until=GetTickCount64()+45000;
        for(;;){
            const auto st=Status(w.scm.get());
            Require(st.dwCurrentState==SERVICE_RUNNING&&!w.Disabled(),
                L"Client stopped before confirming the watch folder",st.dwWin32ExitCode?st.dwWin32ExitCode:ERROR_SERVICE_NOT_ACTIVE);
            if(w.Ready(st.dwProcessId)){
                detail=L"Registered watch folder ready";
                return ERROR_SUCCESS;
            }
            Require(GetTickCount64()<until,L"Watch folder not confirmed in 45 seconds. Check Client log and queue access.",ERROR_TIMEOUT);
            Sleep(150);
        }
    }catch(const Problem& e){detail=e.message;return e.code;}
    catch(...){detail=L"Cannot verify Client readiness";return ERROR_GEN_FAILURE;}
}
DWORD CheckSource(const Text& id,Text& detail) noexcept{return SourceRequest(id,detail,Request::Check);}

