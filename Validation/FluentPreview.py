"""Render genuine MFC controls without launching FileServer.exe or FileClient.exe.

Run after a Release x64 build from an x64 VS developer prompt:
    python Validation/FluentPreview.py [Server|Client]

All generated files stay under build/FluentPreview. The separate test entry
point never loads application settings, starts a tray icon, or starts a sync
engine. The dialog ends during WM_INITDIALOG, before it becomes visible.
"""
from itertools import combinations
from pathlib import Path
import struct
import subprocess
import sys
import zlib

root = Path(__file__).resolve().parents[1]

ENTRY = r'''
#include "pch.h"
#include "CF@NAME@Dlg.h"
class PreviewApp final : public CWinApp {
    BOOL InitInstance() override {
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_WIN95_CLASSES | ICC_DATE_CLASSES};
        InitCommonControlsEx(&controls);
        CWinApp::InitInstance();
        // Redirect any MFC profile writes from reconciled fixture rows.
        wchar_t path[MAX_PATH]{};
        const auto n=GetFullPathNameW(L"Preview.ini", MAX_PATH, path, nullptr);
        if(!n || n>=MAX_PATH) ExitProcess(10);
        free((void*)m_pszProfileName);
        m_pszProfileName=_wcsdup(path);
        CF@NAME@Dlg dlg;
        m_pMainWnd=&dlg;
        if(dlg.DoModal()!=IDOK) ExitProcess(11);
        return FALSE;
    }
} previewApp;
'''

CAPTURE = r'''
#include <fstream>
static void capture(CWnd& dlg,const std::string& name){
    if(dlg.IsWindowVisible()) ExitProcess(12);
    CRect area;
    dlg.GetClientRect(area);
    const int w=area.Width(),h=area.Height();
    if(w<1 || h<1) ExitProcess(13);
    BITMAPINFO info{};
    info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth=w;
    info.bmiHeader.biHeight=-h;
    info.bmiHeader.biPlanes=1;
    info.bmiHeader.biBitCount=32;
    CClientDC dc(&dlg);
    CDC mem;
    if(!mem.CreateCompatibleDC(&dc)) ExitProcess(14);
    void* pixels=nullptr;
    HBITMAP bitmap=CreateDIBSection(dc.m_hDC,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
    if(!bitmap || !pixels) ExitProcess(15);
    auto old=::SelectObject(mem.m_hDC,bitmap);
    mem.FillSolidRect(area,RGB(255,255,255));
    // WM_PRINT places children relative to the window frame, even when the
    // caption is omitted. Paint the background and each visible HWND at its
    // actual client coordinates, preserving the controls' own non-client edges.
    dlg.SendMessage(WM_PRINT, WPARAM(mem.m_hDC), PRF_CLIENT|PRF_ERASEBKGND);
    for(auto child=dlg.GetWindow(GW_CHILD);child;child=child->GetNextWindow()){
        if(!(child->GetStyle() & WS_VISIBLE)) continue;
        CRect r;
        child->GetWindowRect(&r);
        dlg.ScreenToClient(&r);
        const int save=mem.SaveDC();
        mem.IntersectClipRect(r);
        mem.SetViewportOrg(r.TopLeft());
        child->SendMessage(WM_PRINT, WPARAM(mem.m_hDC),
            PRF_CLIENT|PRF_ERASEBKGND|PRF_CHILDREN|PRF_NONCLIENT);
        mem.RestoreDC(save);
    }
    GdiFlush();
    std::ofstream raw(name+".bgra",std::ios::binary);
    raw<<w<<" "<<h<<"\n";
    raw.write(static_cast<const char*>(pixels),size_t(w)*h*4);
    if(!raw) ExitProcess(16);
    ::SelectObject(mem.m_hDC,old);
    ::DeleteObject(bitmap);

    // Child rectangles allow clipping and overlaps to be audited independently.
    std::ofstream bounds(name+".txt");
    bounds<<"Dialog "<<w<<" "<<h<<"\n";
    for(auto child=dlg.GetWindow(GW_CHILD);child;child=child->GetNextWindow()){
        if(!(child->GetStyle() & WS_VISIBLE)) continue;
        CRect r;
        child->GetWindowRect(&r);
        dlg.ScreenToClient(&r);
        bounds<<child->GetDlgCtrlID()<<" "<<r.left<<" "<<r.top<<" "<<r.right<<" "<<r.bottom;
        if(!area.PtInRect(r.TopLeft()) || r.bottom>h || r.right>w || r.IsRectEmpty())
            bounds<<" CLIPPED";
        bounds<<"\n";
    }
}
'''

SERVER = r'''
    KillTimer(kTreeTimerId);
    SetDlgItemText(IDC_EDIT_PORT,L"9797");
    SetDlgItemText(IDC_EDIT_TOKEN,L"example");
    SetDlgItemText(IDC_EDIT_MAX_CLIENTS,L"128");
    SetDlgItemText(IDC_EDIT_ACTIVE_TRANSFERS,L"12");
    SetDlgItemText(IDC_MAX_MIB,L"40");
    SetDlgItemText(IDC_EDIT_ROOT,L"D:\\FileSync\\Archive");
    SetDlgItemText(IDC_EDIT_FOLDER_FILTER,L"Data, NG_Log");
    SetDlgItemText(IDC_EDIT_EXCLUDE_FOLDERS,L"Temp, Cache");
    SetDlgItemText(IDC_EDIT_EXCLUDE_FILES,L"desktop.ini");
    for(int id : {IDC_AUTO_DISK, IDC_CHECK_FAST_UNCHANGED, IDC_CHECK_FILTER_TXT,
                  IDC_CHECK_FILTER_CSV, IDC_CHECK_FOLDER_FILTER, IDC_CHECK_EXCLUDE_FOLDERS,
                  IDC_CHECK_EXCLUDE_FILES})
        CheckDlgButton(id,BST_CHECKED);
    layoutReady_=true;
    FitWindowToWorkArea();
    LayoutDashboard();
    EnableConfig(true);
    RefreshClientList();
    UpdateStatus(L"Status: Idle");
    capture(*this,"Idle");

    auto add=[&](std::string ip,std::string path,int total,int copied,HostSyncState state,bool off){
        ClientConnectionInfo c{ip+"\\"+path.substr(3),ip,path,state};
        c.files={uint64_t(total),uint64_t(copied),true,false,0};
        storedHostRoots_[Utf8ToWide(c.hostKey)]=Utf8ToWide(path);
        if(off){
            clientDisconnects_.push_back({c,1798071020});
            pendingSourceNotes_.push_back(SourceNote{c.hostKey,ip,path,
                "MANUAL_STOP","","STOPPED","",1798071020});
        }else fixture.push_back(c);
    };
    add("192.0.2.101","D:\\MODEL_A",1000,850,HostSyncState::Syncing,false);
    add("192.0.2.101","D:\\MODEL_B",2000,1500,HostSyncState::Syncing,false);
    add("192.0.2.101","D:\\MODEL_C",500,450,HostSyncState::Done,true);
    add("192.0.2.101","D:\\MODEL_D",800,800,HostSyncState::Done,false);
    add("192.0.2.105","E:\\MODEL_A",3000,2100,HostSyncState::Syncing,false);
    add("192.0.2.105","E:\\MODEL_B",600,600,HostSyncState::Done,false);
    auto pc=treeFiles_.InsertItem(L"192.0.2.101",treeRoot_);
    auto drive=treeFiles_.InsertItem(L"D",pc);
    for(auto label:{L"MODEL_A",L"MODEL_B",L"MODEL_C",L"MODEL_D"}) treeFiles_.InsertItem(label,drive);
    treeFiles_.InsertItem(L"192.0.2.105",treeRoot_);
    for(auto item:{treeRoot_,pc,drive}) treeFiles_.Expand(item,TVE_EXPAND);
    syncedIPs_={L"192.0.2.101",L"192.0.2.105"};
    running_=true;
    EnableConfig(false);
    UpdateStatus(L"Status: Running");
    RefreshClientList();
    if(hostRows_.size()!=6 || hostCounts_.total!=7900 || hostCounts_.copied!=6300)
        ExitProcess(20);
    disk::Status stats;
    stats.active=3; stats.slots=4; stats.maxSlots=12;
    stats.sample={48,36.7,24.2,3.1,3.5,1.2,32,65,1};
    stats.rate=40*disk::MiB; stats.received=15.6; stats.mode=disk::Mode::Normal;
    ShowDisk(stats);
    RefreshTransferProgress();
#ifdef IDC_LIVE_ETA
    SetDlgItemText(IDC_LIVE_ETA,L"ETA   ~00:02:15");
    surface_.Busy(true);
#endif
    AppendLog("08:14:02.006 [INFO] Server started on port 9797");
    AppendLog("08:14:03.164 [INFO] 192.0.2.101    Client connected    D:\\MODEL_A");
    AppendLog("08:14:05.240 [INFO] 192.0.2.105    DONE    E:\\MODEL_B\\Data\\results.csv");
    LayoutDashboard();
    capture(*this,"Server");
    CRect window,client;
    GetWindowRect(window);
    GetClientRect(client);
    for(auto size : {CSize(1560,960), CSize(1280,680), CSize(1024,600)}){
        SetWindowPos(nullptr,0,0,size.cx+window.Width()-client.Width(),
            size.cy+window.Height()-client.Height(),SWP_NOACTIVATE|SWP_NOMOVE|SWP_NOZORDER);
        LayoutDashboard();
        capture(*this,"Server-"+std::to_string(size.cx));
    }
    running_=false;
    class PreviewCopy final : public SimpleExeCopyDialog {
    public:
        explicit PreviewCopy(CWnd* owner) : SimpleExeCopyDialog(
            {fsyn::exe_copy::MakeTarget("192.0.2.101",true),fsyn::exe_copy::MakeTarget("192.0.2.105",true)},
            {},0,owner) {}
        BOOL OnInitDialog() override {
            if(!SimpleExeCopyDialog::OnInitDialog()) ExitProcess(23);
            capture(*this,"Copy");
            EndDialog(IDOK);
            return FALSE;
        }
    };
    if(PreviewCopy(this).DoModal()!=IDOK) ExitProcess(24);
'''

CLIENT_FORMS = r'''
// Use the shipped resource templates and visual helpers without instantiating
// the service installer, querying the SCM or attaching to an existing client.
class FixtureForm final : public CDialogEx {
    const int id_;
    const std::string name_;
    CListCtrl sources_;
    fsyn::fluent::Surface manager_;
    void testButtons(){
        const int expected=id_==IDD_MANAGER_REPORT ? IDCANCEL : IDOK;
        const auto def=SendMessage(DM_GETDEFID);
        std::ofstream report(name_+"-buttons.txt");
        report<<"Default ID "<<LOWORD(def)<<" expected "<<expected<<" flag "<<HIWORD(def)<<std::endl;
        if(HIWORD(def)!=DC_HASDEFID || LOWORD(def)!=expected) ExitProcess(30);
        for(int id:{IDOK,IDCANCEL}){
            CWnd* button=GetDlgItem(id);
            const auto saved=button->SendMessage(WM_GETDLGCODE);
            const auto kind=button->GetStyle() & BS_TYPEMASK;
            const bool selected=id==expected;
            report<<id<<" style "<<kind<<" code "<<saved<<std::endl;
            if(!(saved&DLGC_BUTTON) || !(saved&(selected ? DLGC_DEFPUSHBUTTON : DLGC_UNDEFPUSHBUTTON)))
                ExitProcess(31);
            if(kind!=BS_OWNERDRAW) ExitProcess(32);
            // Test temporary default-button changes without dispatching a click.
            button->SendMessage(BM_SETSTYLE,selected?BS_PUSHBUTTON:BS_DEFPUSHBUTTON,TRUE);
            if(!(button->SendMessage(WM_GETDLGCODE)&(selected ? DLGC_UNDEFPUSHBUTTON : DLGC_DEFPUSHBUTTON)))
                ExitProcess(33);
            button->SendMessage(BM_SETSTYLE,selected?BS_DEFPUSHBUTTON:BS_PUSHBUTTON,TRUE);
            if(button->SendMessage(WM_GETDLGCODE)!=saved || (button->GetStyle()&BS_TYPEMASK)!=kind)
                ExitProcess(34);
        }
        CWnd* button=GetDlgItem(IDOK);
        button->SendMessage(WM_MOUSEMOVE,0,MAKELPARAM(6,6));
        for(int i=0;i<7;++i) button->SendMessage(WM_TIMER,0xF501,0);
        capture(*this,name_+"-Hover");
        button->SendMessage(BM_SETSTATE,TRUE);
        if(!(button->SendMessage(BM_GETSTATE)&BST_PUSHED)) ExitProcess(35);
        capture(*this,name_+"-Press");
        button->SendMessage(BM_SETSTATE,FALSE);
        button->SendMessage(WM_MOUSELEAVE);
        for(int i=0;i<7;++i) button->SendMessage(WM_TIMER,0xF501,0);
        if((button->SendMessage(BM_GETSTATE)&BST_PUSHED) || SendMessage(DM_GETDEFID)!=def)
            ExitProcess(36);
        capture(*this,name_+"-Restored");
        report<<"PASS"<<std::endl;
    }
public:
    FixtureForm(int id,const char* name,CWnd* owner)
        : CDialogEx(id,owner), id_(id), name_(name) {}
    BOOL OnInitDialog() override {
        CDialogEx::OnInitDialog();
        if(id_==IDD_CLIENT_SERVICE){
            @CONTROL_LAYOUT@
            SetDlgItemText(IDC_STATIC_STATUS,L"3 sources    2 running    1 stopped");
            for(int i=0;i<3;++i){
                sources_.InsertItem(i,i==0 ? L"D:\\MODEL_A" : i==1 ? L"D:\\MODEL_B" : L"E:\\MODEL_C");
                sources_.SetItemText(i,1,L"192.0.2.10:9797");
                sources_.SetItemText(i,2,i==2 ? L"Stopped" : L"Running");
                sources_.SetItemText(i,3,L"Enabled");
            }
            sources_.SetCheck(0,TRUE);
        }else if(id_==IDD_MANAGER_REPORT){
            manager_.Attach(*this,IDOK);
            manager_.Title(IDC_STATIC_TITLE);
            manager_.Cards({fsyn::client_ui::Frame(*this)});
            manager_.Spinner(IDC_ACTIVITY_SPINNER);
            SetDlgItemText(IDC_STATIC_STATUS,L"Enable tracking for 3 source(s)? Running Clients may pause and restart. Stopped Clients stay stopped. "
                L"Manager starts with Windows, tracks moves on the same NTFS volume and can migrate a stopped standalone Manager.");
            SetDlgItemText(IDC_MANAGER_DETAILS,L"D:\\MODEL_A\r\nD:\\MODEL_B\r\nE:\\MODEL_C");
        }else{
            fsyn::client_ui::Form(*this);
            if(id_==IDD_SERVICE_INSTALL){
                GetDlgItem(IDC_INSTALL_ROOT)->SendMessage(EM_SETREADONLY,TRUE);
                SetDlgItemText(IDC_INSTALL_SERVER,L"192.0.2.10");
                SetDlgItemText(IDC_INSTALL_PORT,L"9797");
                SetDlgItemText(IDC_INSTALL_ROOT,L"D:\\MODEL_A");
                SetDlgItemText(IDC_INSTALL_TOKEN,L"example");
                CheckDlgButton(IDC_INSTALL_IMPORT,BST_CHECKED);
            }
        }
        capture(*this,name_);
        if(id_!=IDD_CLIENT_SERVICE) testButtons();
        EndDialog(IDOK);
        return FALSE;
    }
};
'''

CLIENT = r'''
    listLog_.InitStorage(5000,256);
    SetDlgItemText(IDC_EDIT_IP,L"192.0.2.10");
    SetDlgItemText(IDC_EDIT_PORT,L"9797");
    SetDlgItemText(IDC_EDIT_TOKEN,L"example");
    SetDlgItemText(IDC_EDIT_WATCH,L"D:\\MODEL_A");
    EnableConfig(true);
    UpdateStatus(L"Status: Idle");
    capture(*this,"Idle");
    EnableConfig(false);
    OnAppState(WPARAM(fsyn::ConnStateUi::Syncing),0);
    SetDlgItemText(IDC_STATIC_QUEUE,L"WAL pending: 150");
    AppendLog("08:14:02.006 [INFO] Client started.");
    AppendLog("08:14:03.164 [INFO] Connected to 192.0.2.10:9797");
    AppendLog("08:14:04.025 [INFO] Snapshot complete    D:\\MODEL_A");
    AppendLog("08:14:05.240 [INFO] DONE    Data\\results.csv");
    capture(*this,"Client");
    CRect window,client;
    GetWindowRect(window);
    GetClientRect(client);
    for(auto size:{CSize(1280,760),CSize(960,440)}){
        SetWindowPos(nullptr,0,0,size.cx+window.Width()-client.Width(),
            size.cy+window.Height()-client.Height(),SWP_NOACTIVATE|SWP_NOMOVE|SWP_NOZORDER);
        capture(*this,"Client-"+std::to_string(size.cx));
    }
    for(auto mode:{"Control","FolderControl"})
        if(FixtureForm(IDD_CLIENT_SERVICE,mode,this).DoModal()!=IDOK) ExitProcess(21);
    if(FixtureForm(IDD_SERVICE_INSTALL,"Setup",this).DoModal()!=IDOK ||
       FixtureForm(IDD_MANAGER_REPORT,"Manager",this).DoModal()!=IDOK ||
       FixtureForm(IDD_EXIT_PASSWORD,"Password",this).DoModal()!=IDOK) ExitProcess(22);
'''


def instrument(source, name):
    """Replace startup only in the temporary test translation unit. Fail closed on drift."""
    start = source.index(f"BOOL CF{name}Dlg::OnInitDialog()")
    end = source.index("\n}", start)
    init = source[start:end]
    if name == "Server":
        init = (init[:init.index("    if (!fsyn::win_instance::ServerGuard")] +
                init[init.index("    CheckDlgButton(IDC_REPEAT_IP"):init.index("    LoadSettings();")])
        init = "static std::vector<fsyn::ClientConnectionInfo> fixture;\n" + init + SERVER
    else:
        app = (root/"FileClient/CFClientApp.cpp").read_text(encoding="utf-8-sig")
        first = app.index("sources_.SubclassDlgItem(IDC_SERVICE_SOURCES")
        layout = app[first:app.index("        UpdateActions();", first)]
        layout = layout.replace("fsyn::service_installer::FolderService", 'name_=="FolderControl"')
        init = (CLIENT_FORMS.replace("@CONTROL_LAYOUT@", layout) +
                init[:init.index("    if (managedStatus_)")] + CLIENT)
    for forbidden in ("LoadSettings(", "InstallTrayIcon(", "Guard()", "PostMessage(", "engine_->"):
        if forbidden in init:
            raise ValueError(f"Unexpected startup action {forbidden}")
    source = source[:start] + CAPTURE + init + "    EndDialog(IDOK);\n    return FALSE;" + source[end:]
    if name == "Server":
        start = source.index("    const std::vector<fsyn::ClientConnectionInfo> live = engine_")
        source = source[:start] + "    const auto live=fixture;\n" + source[source.index("    bool unhid=", start):]
        start = source.index("    if (!changed.empty())", source.index("    const auto live=fixture;"))
        source = source[:start] + source[source.index("    ReconcileSourceNotes();", start):]
        source = source.replace("engine_->GetProgress() : fsyn::TransferProgress{};",
                                "engine_->GetProgress() : fixture.empty() ? fsyn::TransferProgress{} : "
                                "fsyn::TransferProgress{6300,850,5450,0,3,1597,0};", 1)
    return "\n".join(line for line in source.splitlines() if "Guard().DetachWindow(" not in line)


def png(path):
    """Encode BGRX as opaque RGB. GDI does not initialize the alpha channel."""
    with path.open("rb") as stream:
        w, h = map(int, stream.readline().split())
        data = stream.read()
    if len(data) != w*h*4 or len(set(data[::4])) < 4:
        raise RuntimeError(f"Empty or incomplete capture: {path}")
    scan = bytearray()
    for row in range(h):
        bgrx = data[row*w*4:(row+1)*w*4]
        line = bytearray(w*3)
        for c in range(3):
            line[c::3] = bgrx[2-c::4]
        scan.append(0)
        scan.extend(line)

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind+body))

    header = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    path.with_suffix(".png").write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
                                        + chunk(b"IDAT", zlib.compress(scan)) + chunk(b"IEND", b""))
    bounds = path.with_suffix(".txt").read_text().splitlines()[1:]
    clipped = [line for line in bounds if "CLIPPED" in line]
    coords = [list(map(int, line.split()[:5])) for line in bounds]
    overlaps = []
    for (a, x, y, r, b), (d, i, j, u, v) in combinations(coords, 2):
        if min(r, u) > max(x, i) and min(b, v) > max(y, j):
            overlaps.append((a, d))
    if clipped or overlaps:
        raise RuntimeError(f"{path}: clipped={clipped}, overlapping={overlaps}")
    print(f"{path.with_suffix('.png')}: {w} x {h}, {len(coords)} controls in bounds without overlap")


def run(name):
    project = "File"+name
    src = root/project
    obj = root/"build/obj"/project/"x64/Release"
    tmp = root/"build/FluentPreview"/name
    tmp.mkdir(parents=True, exist_ok=True)
    resource = tmp/(project+".res")
    subprocess.run(["rc", "/nologo", "/fo", resource, src/(project+".rc")], cwd=src, check=True)
    deps = [obj/"pch.obj", resource]
    if name == "Server":
        deps.append(obj/"SimpleExeCopyDialog.obj")
    common = root/"build/x64/Release/Common.lib"
    for item in deps+[common]:
        if not item.is_file():
            raise FileNotFoundError(f"Build Release x64 first. Missing {item}")
    dialog = (src/f"CF{name}Dlg.cpp").read_text(encoding="utf-8-sig")
    (tmp/"Dialog.cpp").write_text(instrument(dialog, name), encoding="utf-8")
    (tmp/"Entry.cpp").write_text(ENTRY.replace("@NAME@", name), encoding="utf-8")
    subprocess.run(["cl", "/nologo", "/std:c++17", "/EHsc", "/utf-8", "/O2", "/MD", "/DNDEBUG",
                    "/DWIN32", "/D_WINDOWS", "/D_UNICODE", "/DUNICODE", "/D_AFXDLL",
                    "/I"+str(src), "/I"+str(root/"Common"), "Entry.cpp", "Dialog.cpp", *deps,
                    "/Fe:Preview.exe", "/link", "/SUBSYSTEM:WINDOWS", "/ENTRY:wWinMainCRTStartup",
                    "/LTCG", "/MANIFEST:EMBED", "/MANIFESTINPUT:"+str(src/(project+".manifest")),
                    common], cwd=tmp, check=True)
    subprocess.run([tmp/"Preview.exe"], cwd=tmp, check=True, timeout=30)
    extra = (["Server-1560", "Server-1280", "Server-1024", "Copy"] if name == "Server" else
             ["Client-960", "Client-1280", "Control", "FolderControl", "Setup", "Manager", "Password"])
    for stem in ["Idle", name] + extra:
        png(tmp/(stem+".bgra"))
    if name == "Client":
        for stem in ("Setup", "Manager", "Password"):
            normal, hover, down, restored = [(tmp/(stem+s+".bgra")).read_bytes()
                                             for s in ("", "-Hover", "-Press", "-Restored")]
            if down == hover or normal != restored:
                raise RuntimeError(f"Press or release did not repaint correctly: {stem}")
            print(f"{stem}: press and release pass, hover changed pixels={normal != hover}")


if __name__ == "__main__":
    for target in sys.argv[1:] or ("Server", "Client"):
        if target not in ("Server", "Client"):
            raise SystemExit("Expected Server or Client")
        run(target)
