"""Build a separate hidden MFC dialog with a local INI, fixture rows and no socket or tray startup."""
from pathlib import Path
import os, subprocess, sys
root=Path(__file__).resolve().parents[1]
os.chdir(root)
tmp=root/'build/HostUi'
tmp.mkdir(parents=True,exist_ok=True)
server=root/'FileServer'
obj=root/'build/obj/FileServer/x64/Release'
def read(name):return (server/name).read_text(encoding='utf-8-sig')
app=read('CFServerApp.cpp')
app=app[:app.index('    SetRegistryKey')]+r'''
    wchar_t profile[MAX_PATH]{};
    GetFullPathNameW(L"HostUi.ini",MAX_PATH,profile,nullptr);
    free((void*)m_pszProfileName);
    m_pszProfileName=_wcsdup(profile);
'''+app[app.index('    CFServerDlg dlg;'):]
dlg=read('CFServerDlg.cpp')
dlg=dlg[:dlg.index('    if (!fsyn::win_instance::ServerGuard')]+dlg[dlg.index('    CheckDlgButton(IDC_REPEAT_IP'):]
dlg=dlg.replace('    fsyn::win_instance::ServerGuard().DetachWindow(GetSafeHwnd());','')
dlg=dlg.replace('BOOL CFServerDlg::OnInitDialog()', 'static std::vector<fsyn::ClientConnectionInfo> fixture;\nBOOL CFServerDlg::OnInitDialog()')
start=dlg.index('    const std::vector<fsyn::ClientConnectionInfo> live = engine_')
dlg=dlg[:start]+'    const auto live=fixture;\n'+dlg[dlg.index('    bool unhid=',start):]
dlg=dlg.replace('#include "pch.h"','#include "pch.h"\n#include <fstream>\n#include <stdexcept>\n#include "Logger.h"')
dlg=dlg[:dlg.index('    LoadSettings();')]+r'''
    KillTimer(kTreeTimerId);
    std::ofstream report("results.txt");
    auto check=[&](bool ok,const char* name){
        report<<(ok?"PASS ":"FAIL ")<<name<<std::endl;
        if(!ok)ExitProcess(21);
    };
    LoadSettings();
    CStringW port; GetDlgItemText(IDC_EDIT_PORT,port);
    check(port==L"9797","fresh port");
    layoutReady_=true;
    SetWindowPos(nullptr,0,0,2200,880,SWP_NOACTIVATE|SWP_NOMOVE|SWP_NOZORDER);
    LayoutDashboard();
    auto* head=listClients_.GetHeaderCtrl();
    check(head&&head->GetItemCount()==16&&head->OrderToIndex(0)==15,"IP first, 16 columns");
    LOGFONTW font{};head->GetFont()->GetLogFont(&font);
    check(font.lfWeight==FW_BOLD,"header bold");
    for(int i=0;i<16;++i){
        HDITEMW h{};h.mask=HDI_FORMAT;head->GetItem(i,&h);
        check((h.fmt&HDF_JUSTIFYMASK)==(i<2?HDF_LEFT:HDF_CENTER),"body alignment");
    }
    loadedTreeRoot_=L"C:\\HostUiTest";
    const std::string a="128.0.0.101",b="128.0.0.105";
    auto add=[&](std::string ip,std::string path,int total,int copied,HostSyncState state,bool off){
        ClientConnectionInfo c{ip+"\\"+path.substr(3),ip,path,state};
        c.files={uint64_t(total),uint64_t(copied),true,false,0};
        storedHostRoots_[Utf8ToWide(c.hostKey)]=Utf8ToWide(path);
        if(off){
            clientDisconnects_.push_back({c,1798071020});
            SourceNote n{c.hostKey,ip,path,ip==a?"ROOT_MISSING":"MANUAL_STOP","","STOPPED","",1798071020};
            pendingSourceNotes_.push_back(n);
        }else fixture.push_back(c);
    };
    add(a,"D:\\MODEL_A",1000,850,HostSyncState::Syncing,false);
    add(b,"E:\\MODEL_A",3000,2100,HostSyncState::Syncing,false);
    add(a,"D:\\MODEL_B",2000,1500,HostSyncState::Syncing,false);
    add(a,"D:\\MODEL_D",800,800,HostSyncState::Done,false);
    add(a,"D:\\MODEL_C",500,450,HostSyncState::Done,true);
    add(b,"E:\\MODEL_B",600,600,HostSyncState::Syncing,true);
    RefreshClientList();
    check(hostRows_.size()==6 && hostRows_[2].cells[3].find("OFF ")==0 &&
        hostRows_[3].cells[3]=="DONE"&&hostRows_[4].groupStart==4,"groups, syncing, off, done");
    check(hostRows_[2].cells[2]=="Watch folder not found"&&hostRows_[5].cells[2]=="Stopped by operator","specific reasons");
    check(hostCounts_.total==7900 && hostCounts_.copied==6300 && hostCounts_.Scale(100)==79,"aggregate includes OFF once");
    check(hostRows_[2].cells[4]=="500 / 450"&&hostRows_[2].cells[1]==a+" - D:\\MODEL_C","offline last known and IP");
    auto save=[&](std::vector<host_report::Row> rows,const std::wstring& name){
        check(!SaveClientReport(name+L".xlsx",host_report::Xlsx(rows)),"write xlsx");
        check(!SaveClientReport(name+L".csv",host_report::Csv(rows)),"write csv");
    };
    save(hostRows_,L"All");
    CRect box;listClients_.GetClientRect(box);
    CClientDC dc(&listClients_);CDC mem;mem.CreateCompatibleDC(&dc);
    CBitmap bitmap;bitmap.CreateCompatibleBitmap(&dc,box.Width(),box.Height());
    auto old=mem.SelectObject(&bitmap);
    listClients_.SendMessage(WM_PRINT,WPARAM(mem.m_hDC),PRF_CHILDREN|PRF_CLIENT|PRF_ERASEBKGND);
    mem.SelectObject(old);
    BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth=box.Width();info.bmiHeader.biHeight=-box.Height();
    info.bmiHeader.biBitCount=32;info.bmiHeader.biPlanes=1;
    std::vector<char> pixels(box.Width()*box.Height()*4);
    GetDIBits(dc.m_hDC,(HBITMAP)bitmap.GetSafeHandle(),0,box.Height(),pixels.data(),&info,DIB_RGB_COLORS);
    std::ofstream raw("display.bgra",std::ios::binary);
    raw<<box.Width()<<" "<<box.Height()<<"\n";
    raw.write(pixels.data(),pixels.size());raw.close();
    auto hit=[&](int x,int row){
        CRect rc;listClients_.GetItemRect(row,rc,LVIR_BOUNDS);
        LPARAM xy=MAKELPARAM(x,rc.CenterPoint().y);
        listClients_.PostMessage(WM_LBUTTONUP,0,xy);
        listClients_.SendMessage(WM_LBUTTONDOWN,MK_LBUTTON,xy);
        MSG m{};
        while(PeekMessage(&m,listClients_.GetSafeHwnd(),WM_LBUTTONUP,WM_LBUTTONUP,PM_REMOVE)) DispatchMessage(&m);
    };
    hit(30,0);
    check(checkedClientKeys_.size()==4&&listClients_.GetCheck(3)&&!listClients_.GetCheck(4),"select IP group");
    hit(listClients_.GetColumnWidth(15)+8,1);
    check(checkedClientKeys_.size()==3,"individual folder");
    CheckDlgButton(IDC_REPEAT_IP,BST_UNCHECKED);OnRepeatIp();
    check(hostRows_[2].cells[1]=="D:\\MODEL_C","IP toggle");
    save({hostRows_[1],hostRows_[2],hostRows_[5]},L"Selected");
    listClients_.SetItemState(1,LVIS_SELECTED|LVIS_FOCUSED,LVIS_SELECTED|LVIS_FOCUSED);
    auto selected=displayedClientKeys_[1];
    fixture[0].syncState=fixture[2].syncState=HostSyncState::Done;
    RefreshClientList();
    int index=clientPresence_.RowOf(selected);
    check(hostRows_[0].cells[0]==b&&index!=1&&index>=0&&!listClients_.GetCheck(index)&&
      listClients_.GetNextItem(-1,LVNI_SELECTED)==index,"reorder preserves selected identity");
    OnToggleAllClientExports();check(checkedClientKeys_.size()==6,"select all");
    OnToggleAllClientExports();check(checkedClientKeys_.empty(),"clear all");
    CRect rebuildRect,exportRect,titleRect;
    GetDlgItem(IDC_REBUILD_PROCESSED)->GetWindowRect(rebuildRect);
    GetDlgItem(IDC_BTN_CLIENTS_EXPORT)->GetWindowRect(exportRect);
    GetDlgItem(IDC_STATIC_TREE_HEADER)->GetWindowRect(titleRect);
    check(rebuildRect.bottom<=exportRect.top && rebuildRect.left>=titleRect.right && rebuildRect.Width()>0,"Rebuild Processed beside header");
    running_=true;
    inventory_=std::make_shared<inventory::Coordinator>(loadedTreeRoot_);
    auto firstOff=std::find_if(clientPresence_.Entries().begin(),clientPresence_.Entries().end(),[&](const auto& e){return !e.online&&e.ip==a;});
    checkedClientKeys_.insert(ClientPresence::Identity(*firstOff));
    OnRebuildProcessed();
    check(inventory_->Get(a+"\\MODEL_C").note=="Inventory pending"&&
          inventory_->Get(b+"\\MODEL_B").note.empty()&&inventory_->Get(a+"\\MODEL_A").note.empty(),"rebuild checked OFF only");
    checkedClientKeys_.clear();
    OnRebuildProcessed();
    check(inventory_->Get(b+"\\MODEL_B").note=="Inventory pending"&&
          inventory_->Get(a+"\\MODEL_A").note.empty(),"all OFF never online");
    running_=false;inventory_.reset();RefreshClientList();
    auto oldCounts=hostCounts_;
    auto persisted=AfxGetApp()->GetProfileString(OfflineHistorySection(loadedTreeRoot_).c_str(),L"128.0.0.101\\MODEL_C",L"");
    auto off=ClientPresence::OfflineHistory::Parse(WideToUtf8(persisted.GetString()));
    check(off.since==1798071020 && off.files.known && off.files.total==500 && off.files.copied==450,"new distinct OFF record saved and parsed");
    check(OfflineHistorySection(loadedTreeRoot_)!=ui_host_root_scope::ProfileSection(loadedTreeRoot_)+L"_OfflineV1","separate legacy OFF records");
    hostCounts_={};
    hostCounts_.Add({1000,999,true,true,0},true);
    RefreshTransferProgress();
    check(lastHeadline_.Find(L"999 / 1,000+")>=0&&progressFiles_.GetPos()==999,"live edit does not reset progress bar");
    hostCounts_.Add({},false);
    RefreshTransferProgress();
    check(lastHeadline_.Find(L"OFF folders awaiting counts: 1")>=0&&lastHeadline_.Find(L"100%")<0,"unknown OFF is visible");
    hostCounts_=oldCounts;
    RefreshTransferProgress();
    check(lastHeadline_.Find(L"6,300 / 7,900 unique files")>=0,"headline uses verified files");
    fixture.push_back({"128.0.0.101\\MODEL_C",a,"D:\\MODEL_C",HostSyncState::Syncing,{10,2,true,true,2}});
    RefreshClientList();
    check(hostRows_.size()==6&&hostCounts_.total==oldCounts.total-490&&hostCounts_.copied==oldCounts.copied-448
          &&hostCounts_.incomplete,"reconnect replaces history, partial inventory");
    host_report::Counts sample;
    sample.Add({1000,850,true,false,0},true);
    sample.Add({500,450,true,false,0},false);
    sample.Add({3000,0,true,false,0},false);
    sample.Add({},false);
    check(sample.copied==1300&&sample.total==4500&&!sample.incomplete,"OFF includes known totals");
    loadedTreeRoot_=(std::filesystem::current_path()/std::to_wstring(GetTickCount64())).wstring();
    const auto& moved=fixture.back().hostKey;
    const auto log=moves::File(loadedTreeRoot_,moved);
    std::filesystem::create_directories(std::filesystem::path(log).parent_path());
    std::ofstream file(std::filesystem::path(log),std::ios::binary);
    for(int i=0;i<1700;++i)file<<"2026-12-24 00:00:00.000Z\tD:\\Path"<<i<<"\tD:\\Path"<<i+1<<"\r\n";
    file.close();
    fixture.back().relocatedRoot=moves::Latest(loadedTreeRoot_,moved);
    fixture.back().files=HostFileProgress::Loading();
    RefreshClientList();
    int changedRow=-1;
    for(int i=0;i<6;++i)if(hostRows_[i].cells[1]=="D:\\Path1700")changedRow=i;
    check(changedRow>=0&&hostRows_[changedRow].cells[2]==u8"Đường dẫn đã bị thay đổi" &&
        hostCounts_.total==oldCounts.total-500&&hostCounts_.copied==oldCounts.copied-450,"new location resets stale counts");
    RefreshTransferProgress();
    check(hostCounts_.loading==1&&hostRows_[changedRow].cells[4]=="Loading..."&&
          lastHeadline_.Find(L"Processed: 5,850 / 7,400+")==0&&progressFiles_.GetPos()>0,"recount retains unaffected totals");
    fixture.back().files={456,452,true,true,0};
    fixture.back().health.known=true;
    fixture.back().health.receivedMs=client_health::NowMs();
    fixture.back().health.report.flags=client_health::kWalEnabled|client_health::kWalHealthy|client_health::kReconcile;
    RefreshClientList();
    check(hostCounts_.loading==1&&hostCounts_.total==oldCounts.total-500&&hostRows_[changedRow].cells[4]=="Loading...",
          "pending watcher reconciliation hides overlapping paths");
    fixture.back().health={};
    fixture.back().files={6,2,true,false,0};
    RefreshClientList();RefreshTransferProgress();
    check(!hostCounts_.loading&&hostCounts_.total==oldCounts.total-500+6&&hostCounts_.copied==oldCounts.copied-450+2
          &&hostRows_[changedRow].cells[4]=="6 / 2","new inventory replaces 500 OFF files; other clients retained");
    NMITEMACTIVATE act{};act.iSubItem=1;act.iItem=changedRow;
    CRect noteRect;listClients_.GetSubItemRect(changedRow,1,LVIR_BOUNDS,noteRect);act.ptAction=noteRect.CenterPoint();
    LRESULT result=0;OnNmDblClickClients(&act.hdr,&result);
    check(pageTest,"NOTE double click, 1700 numbered records oldest to newest and back");
    ClientPresence hist;
    auto oldSource=fixture.back();
    const auto id=oldSource.hostKey;
    oldSource.files={100,85,true,false,75};
    hist.ReconcileDetailed({},{{oldSource,1800000001}});
    oldSource.files={0,0,true,true,0};
    hist.ReconcileDetailed({oldSource});
    hist.ReconcileDetailed({},{{oldSource,1800000002}});
    auto last=hist.Entries().front().files;
    check(last.total==100&&last.copied==85&&last.partial,"empty partial reconnect preserves last offline counts");
    oldSource.files.partial=false;
    hist.ReconcileDetailed({oldSource});
    hist.ReconcileDetailed({},{{oldSource,1800000003}});
    check(hist.Entries().front().files.total==0&&!hist.Entries().front().files.partial,"real empty snapshot replaces counts");
    oldSource.files={90,90,true,false,0};
    hist.ReconcileDetailed({},{{oldSource,1800000004}});
    oldSource.relocatedRoot=oldSource.watchRoot;
    oldSource.files=HostFileProgress::Loading();
    hist.ReconcileDetailed({oldSource});
    hist.ReconcileDetailed({},{{oldSource,1800000005}});
    check(!hist.Entries().front().files.known&&!hist.Entries().front().files.loading,
          "interrupted return does not restore stale counts");
    auto r=hostRows_[0];r.cells[1]=u8"D:\\Dữ liệu & 한국어 <_x0041_>,\"";r.cells[2]="=1+1";r.state=HostRowState::Error;r.cells[3]="ERROR";
    save({r},L"Escape");
    std::vector<host_report::Row> stress;
    for(int i=0;i<5000;++i){r.cells[0]=std::to_string(i/5);stress.push_back(r);}
    auto now=GetTickCount64();
    auto bytes=host_report::Xlsx(stress);
    report<<"5000 rows ms="<<GetTickCount64()-now<<" bytes="<<bytes.size()<<std::endl;
    {
        const auto directory=std::filesystem::current_path()/("uiInventory"+std::to_string(GetTickCount64()));
        std::filesystem::create_directories(directory);
        loadedTreeRoot_=directory.wstring();
        fixture.clear();clientPresence_.Clear();storedHostRoots_.clear();
        displayedClientKeys_.clear();hostRows_.clear();listClients_.DeleteAllItems();
        std::wstring path,metadata;std::string why,folder;
        check(server_layout_binding::Prepare(loadedTreeRoot_,a,"ignored",L"D:\\Offline",path,metadata,why,&folder),"UI test binding");
        std::filesystem::create_directories(path);
        auto sample=path+L"\\A.txt";
        std::ofstream(std::filesystem::path(sample),std::ios::binary)<<"content";
        check(retention::WriteReceipt(sample,retention::Now()),"UI receipt");
        auto key=a+"\\"+folder;
        storedHostRoots_[Utf8ToWide(key)]=L"D:\\Offline";
        clientPresence_.RememberOffline(key,a,"D:\\Offline",{1700000000,{}});
        running_=true;
        auto run=[&](bool high){
            StartInventory();
            std::atomic<bool> stop{false};
            GlobalTransferControl control;
            if(high)control.ObserveStageFlush(100000);
            std::thread thread([&]{inventory_->Run(stop,control);});
            for(int i=0;i<100;i++){
                if(inventory_->Get(key).files.known||inventory_->Get(key).note=="Waiting for disk")break;
                Sleep(20);
            }
            stop=true;thread.join();RefreshClientList();
        };
        run(false);
        check(hostCounts_.copied==1&&hostCounts_.total==1&&hostRows_.at(0).cells[4]=="1 / 1"&&
              hostRows_[0].cells[2].find("Server inventory")==0,"OFF recovery in list, NOTE and Processed");
        SaveInventory();run(true);
        check(hostCounts_.copied==1,"clean restart reuses validated cache despite slow flush");
        // Leave Session=RUNNING to simulate an unclean stop between writes.
        run(true);
        check(!hostCounts_.copied&&hostCounts_.unknownOffline==1&&inventory_->Get(key).note=="Waiting for disk",
              "unclean stop invalidates persisted result, partial scan hidden");
        clientPresence_.Clear();
        clientPresence_.RememberOffline(key,a,"D:\\Offline",{1700000001,{0,0,true,false,0}},true,"D:\\Moved");
        run(false);
        check(inventory_->Get(key).files.copied==1&&hostRows_[0].cells[4]=="0 / 0"&&
              !hostCounts_.total&&!hostCounts_.copied&&!hostCounts_.unknownOffline,
              "physical archive cannot inflate confirmed empty moved inventory");
        clientPresence_.Clear();
        clientPresence_.RememberOffline(key,a,"D:\\Offline",{1700000002,{}},true,"D:\\Moved");
        run(false);
        check(!hostCounts_.total&&!hostCounts_.copied&&hostCounts_.unknownOffline==1,
              "interrupted moved inventory cannot recover from old archive");
        running_=false;inventory_.reset();
    }
    {
        fixture.clear();clientPresence_.Clear();storedHostRoots_.clear();
        displayedClientKeys_.clear();hostRows_.clear();listClients_.DeleteAllItems();
        const std::string ip="192.168.0.97",key=ip+"\\test_A",orig="D:\\A";
        const auto history=moves::File(loadedTreeRoot_,key);
        std::filesystem::create_directories(std::filesystem::path(history).parent_path());
        const auto logfile=std::filesystem::path(loadedTreeRoot_)/L"sample.log";
        Logger logger;check(logger.Open(logfile.wstring()),"test logger");
        std::string line,location,stamp;
        auto observe=[&](const std::string& next,const std::string& expected){
            check(moves::Observe(loadedTreeRoot_,key,orig,next,location,line,&stamp),"observe location");
            if(expected.empty()){check(line.empty()&&stamp.empty(),"ignore duplicate alias/case");return;}
            check(line=="ip="+ip+"  Folder change [OLD] "+expected&&stamp.size()==23,"exact folder message");
            logger.LogFolderChange(stamp,line);
        };
        observe("d:/a/","");
        observe("D:\\A\\TEST","D:\\A -> [NEW FOLDER] D:\\A\\TEST");
        observe("d:/a/test/","");
        observe("D:\\A\\TEST\\TEST1","D:\\A\\TEST -> [NEW FOLDER] D:\\A\\TEST\\TEST1");
        observe("d:/a/","D:\\A\\TEST\\TEST1 -> [NEW FOLDER] D:\\A");
        observe(orig,"");
        logger.Close();
        std::ifstream input(logfile,std::ios::binary);
        char bom[3]{};input.read(bom,3);
        check(std::string(bom,3)=="\xEF\xBB\xBF","UTF8 file signature");
        int n=0;
        while(std::getline(input,line)){
            check(line.size()>34&&line.back()=='\r'&&line.substr(23,8)==" [INFO] ","CRLF and timestamp");
            expectedReturnPage+=Utf8ToWide(std::to_string(++n)+": "+line+"\n").c_str();
        }
        check(n==3&&moves::Latest(loadedTreeRoot_,key)==orig,"three events and original restored");
        storedHostRoots_[Utf8ToWide(key)]=Utf8ToWide(orig);
        clientPresence_.RememberOffline(key,ip,orig,{1800000000,{7,7,true,false,0}},true,moves::Latest(loadedTreeRoot_,key));
        RefreshClientList();
        int index=-1;
        for(size_t i=0;i<clientPresence_.Entries().size();++i)
            if(clientPresence_.Entries()[i].hostKey==key)index=static_cast<int>(i);
        check(index>=0&&hostRows_[index].cells[2]==u8"Đã trở về thư mục gốc"&&
              hostCounts_.total==7&&hostCounts_.copied==7,"OFF return note preserves Processed");
        pageTest=false;
        NMITEMACTIVATE click{};click.iSubItem=1;click.iItem=index;
        CRect rect;listClients_.GetSubItemRect(index,1,LVIR_BOUNDS,rect);click.ptAction=rect.CenterPoint();
        LRESULT result=0;OnNmDblClickClients(&click.hdr,&result);
        check(pageTest,"OFF NOTE exact match to numbered log including milliseconds and return");
        // Same row state as the reported screenshot: no live relocation
        // metadata and older connection errors, but a durable history exists.
        clientPresence_.Clear();sourceNotes_={};
        fixture.push_back({key,ip,orig,HostSyncState::Syncing,{7,2,true,false,0}});
        SourceNote note{key,ip,orig,"CONNECTION_LOST","Disconnected","OFFLINE","",1800000010};
        check(sourceNotes_.Accept(note),"setup connection loss");
        note.when++;note.code="PATH_MISSING";note.action="AUTO PAUSED";note.error=2;
        note.detail="Original directory has lost its source marker";
        check(sourceNotes_.Accept(note),"setup path missing");
        RefreshClientList();
        check(clientPresence_.Entries().size()==1&&clientPresence_.Entries()[0].relocatedRoot.empty(),
              "syncing without cached relocation");
        auto diag=SourceNoteText(clientPresence_.Entries()[0]);
        check(diag.Find(L"PATH_MISSING")>=0&&diag.Find(L"CONNECTION_LOST")>=0,"separate diagnostics retains both codes");
        click.iItem=0;
        auto openNote=[&](const char* test){
            pageTest=false;
            OnNmDblClickClients(&click.hdr,&result);
            check(pageTest,test);
        };
        openNote("SYNCING reads durable history despite PATH_MISSING and CONNECTION_LOST, history only");
        check(hostCounts_.total==7&&hostCounts_.copied==2,"opening NOTE leaves Processed unchanged");
        fixture.clear();clientPresence_.Clear();RefreshClientList();
        check(clientPresence_.Entries().size()==1&&source_notes::Diagnostic(clientPresence_.Entries()[0].hostKey),
              "diagnostic-only fixture");
        expectedReturnPage=L"No confirmed folder history for this diagnostic entry.";
        openNote("diagnostic row does not use an untrusted path or invent a move");
        fixture.push_back({key,ip,orig,HostSyncState::Syncing,{7,2,true,false,0}});
        RefreshClientList();
        std::filesystem::rename(history,history+L".backup");
        expectedReturnPage=L"No folder change history recorded.";
        openNote("no history after cleanup, diagnostics still available");
        check(!std::filesystem::exists(history),"NOTE did not recreate missing history");
        std::ofstream(std::filesystem::path(history),std::ios::binary)<<"bad\tpath\tentry\r\n";
        expectedReturnPage=L"Invalid folder history record. Check the history file.\r\n";
        openNote("corrupt history distinguished from empty history");
    }
    report<<"PASS complete"<<std::endl;
    EndDialog(IDOK);
    return FALSE;
'''+dlg[dlg.index('}\n\nHBRUSH CFServerDlg::OnCtlColor'):]
dlg=dlg.replace('class PathHistoryDialog final','static bool pageTest=false;\nstatic CStringW expectedReturnPage;\nclass PathHistoryDialog final')
dlg=dlg.replace('        ShowPage();\n        return TRUE;',r'''
        ShowPage();
        if(!expectedReturnPage.IsEmpty()){
            CStringW page;GetDlgItemText(IDC_PATH_HISTORY,page);
            CStringW before,after;
            GetDlgItemText(IDC_PATH_OLD,before);GetDlgItemText(IDC_PATH_NEW,after);
            pageTest=page==expectedReturnPage&&!previous_;
            if(page.Find(L"1: ")==0)pageTest=pageTest&&before==L"D:\\A\\TEST\\TEST1"&&after==L"D:\\A";
            else pageTest=pageTest&&before==L"Not recorded"&&after==L"Not recorded";
            CStringW caption,folder;
            GetWindowText(caption);GetDlgItemText(IDC_PATH_FOLDER,folder);
            pageTest=pageTest&&caption.Find(L"192.168.0.97")>=0&&folder==L"D:\\A"&&
                (GetDlgItem(IDC_PATH_HISTORY)->GetStyle()&ES_READONLY);
            CStringW heading;GetDlgItemText(IDC_PATH_HEADING,heading);
            pageTest=pageTest&&heading.Find(L"Folder changes")==0&&!GetDlgItem(1085)&&
                page.Find(L"PATH_MISSING")==-1&&page.Find(L"CONNECTION_LOST")==-1;
            EndDialog(IDOK);return FALSE;
        }
        int n=1;
        for(;;){
            CStringW page;GetDlgItemText(IDC_PATH_HISTORY,page);
            int start=0;
            while(start<page.GetLength()){
                auto next=page.Find(L"\r\n",start);
                if(next<start)ExitProcess(32);
                CStringW expected=Utf8ToWide(std::to_string(n)+": "+moves::LocalStamp("2026-12-24 00:00:00.000Z")+
                    " [INFO] ip=128.0.0.101  Folder change [OLD] D:\\Path"+std::to_string(n-1)+" -> [NEW FOLDER] D:\\Path"+std::to_string(n)).c_str();
                if(page.Mid(start,next-start)!=expected)ExitProcess(33);
                start=next+2;++n;
            }
            if(!previous_)break;
            OnCommand(IDC_PATH_NEWER,0);
            CStringW lastPage;GetDlgItemText(IDC_PATH_HISTORY,lastPage);
            SendMessage(WM_COMMAND,1085,0); // obsolete toggle must never replace the history
            CStringW restored;GetDlgItemText(IDC_PATH_HISTORY,restored);
            if(restored!=lastPage)ExitProcess(34);
        }
        while(ends_.size()>1)OnCommand(IDC_PATH_OLDER,0);
        CStringW recent;GetDlgItemText(IDC_PATH_HISTORY,recent);
        CStringW before,after;
        GetDlgItemText(IDC_PATH_OLD,before);GetDlgItemText(IDC_PATH_NEW,after);
        pageTest=n==1701&&recent.Find(L"1: ")==0&&before==L"D:\\Path1699"&&after==L"D:\\Path1700";
        EndDialog(IDOK);return FALSE;''')
(tmp/'App.cpp').write_text(app,encoding='utf-8')
(tmp/'Dialog.cpp').write_text(dlg,encoding='utf-8')
os.chdir(tmp)
subprocess.run(['cl','/nologo','/std:c++17','/EHsc','/utf-8','/O2','/MD','/DNDEBUG','/DWIN32','/D_WINDOWS','/D_UNICODE','/DUNICODE','/D_AFXDLL','/I'+str(server),'/I'+str(root/'Common'),'App.cpp','Dialog.cpp',str(obj/'SimpleExeCopyDialog.obj'),str(obj/'pch.obj'),str(obj/'FileServer.res'),'/Fe:HostUi.exe','/link','/SUBSYSTEM:WINDOWS','/ENTRY:wWinMainCRTStartup','/LTCG','/MANIFEST:EMBED','/MANIFESTINPUT:'+str(server/'FileServer.manifest'),str(root/'build/x64/Release/Common.lib')],check=True)
subprocess.run([str(tmp/'HostUi.exe')],check=True,timeout=30)
print(Path('results.txt').read_text())

