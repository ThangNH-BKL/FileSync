#include "pch.h"
#include "ServerFileTimes.h"
#include "CFServerDlg.h"
#include "SimpleExeCopyDialog.h"
#include "HostWorkbook.h"
#include "resource.h"
#include "Util.h"
#include "DefaultTokenPolicy.h"
#include "FilterSelection.h"
#include "ServerLimitSettings.h"
#include "ServerDialogLayout.h"
#include "UiNetworkPath.h"
#include "UiServerTreePath.h"
#include "UiClientTree.h"
#include "UiTreeScanPolicy.h"
#include "ExecutableRootPolicy.h"
#include "UiMirroredTreeMapping.h"
#include "LogFolderPolicy.h"
#include "UiHostRootScope.h"
#include "ServerLayoutBinding.h"
#include "SourceMoves.h"
#include "ServerRootSuggestion.h"
#include "ServerDataLayout.h"
#include "WinSingleInstance.h"
#include "ExeCopyWin.h"
#include <afxdlgs.h>
#include <filesystem>
#include <map>
#include "PathSanitizer.h"
#include <shlobj.h>
#include <shellapi.h>
#include <thread>
#include <ctime>
#include <cwchar>
#include <chrono>
#include <algorithm>
#include <system_error>
#pragma comment(lib, "Shell32.lib")

static UINT WM_TASKBARCREATED = ::RegisterWindowMessageW(L"TaskbarCreated");
static UINT WM_INSTANCE_EXIT = fsyn::win_instance::ExitMessage();
#define WM_TRAY_ICON (WM_APP + 400)
#define WM_TRAY_STARTUP (WM_APP + 401)
#define TRAY_CMD_OPEN 410
#define TRAY_CMD_TOGGLE 411
#define TRAY_CMD_EXIT 412

using namespace fsyn;
namespace {
// Logical item 0 retains native ListView checkboxes on the folder.
constexpr int kIpColumn=15, kHealthColumn=5;
constexpr int LogicalColumn(size_t visible) {return visible?static_cast<int>(visible)-1:kIpColumn;}
constexpr wchar_t kLatestOnlyRelayIps[] = L"LatestOnlyRelayIpsV1";
constexpr UINT kLatestOnlyRelayMenu = 5003;
struct PathExclusionControl {
    UINT checkbox, edit;
    LPCWSTR enabledKey, namesKey, title;
};
constexpr PathExclusionControl pathExclusionControls[] = {
    {IDC_CHECK_EXCLUDE_FOLDERS, IDC_EDIT_EXCLUDE_FOLDERS,
        L"ExcludeFoldersEnabledV1", L"ExcludedFolderNamesV1", L"Exclude folders"},
    {IDC_CHECK_EXCLUDE_FILES, IDC_EDIT_EXCLUDE_FILES,
        L"ExcludeFilesEnabledV1", L"ExcludedFileNamesV1", L"Exclude files"},
};
CStringW HealthHeartbeatLabel(uint64_t seconds){
    if(!seconds||seconds>32535215999ull)return CStringW(L"--"); // CTime year <= 3000
    const CTime time(static_cast<__time64_t>(seconds));
    return time.Format(L"%Y-%m-%d %H:%M:%S");
}

std::wstring OfflineHistorySection(const std::wstring& serverRoot) {
    return fsyn::ui_host_root_scope::ProfileSection(serverRoot) + L"_OfflineDistinctV1";
}
std::wstring SourceModeSection(const std::wstring& serverRoot) {
    return fsyn::ui_host_root_scope::ProfileSection(serverRoot) + L"_SourceModeV1";
}

DWORD SaveClientReport(const std::wstring& destination, const std::string& csv) {
    if (csv.size() > MAXDWORD) return ERROR_FILE_TOO_LARGE;
    exe_copy::Id id{};
    if (!exe_copy::Random(id)) return ERROR_GEN_FAILURE;
    const auto temp = std::filesystem::path(destination).parent_path() /
        (L".FileSync-Clients-" + exe_copy::Hex(id.data(), id.size()) + L".tmp");
    exe_copy::Handle file(CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) return GetLastError();
    DWORD written = 0;
    DWORD error = ERROR_SUCCESS;
    if (!WriteFile(file.h, csv.data(), static_cast<DWORD>(csv.size()), &written, nullptr))
        error = GetLastError();
    else if (written != csv.size()) error = ERROR_WRITE_FAULT;
    else if (!FlushFileBuffers(file.h)) error = GetLastError();
    file.reset();
    if (error == ERROR_SUCCESS &&
        !MoveFileExW(temp.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        error = GetLastError();
    if (error != ERROR_SUCCESS) DeleteFileW(temp.c_str());
    return error;
}
}

#define WM_APP_STOP_COMPLETE (WM_APP + 105)
#define WM_APP_CLIENT_FOLDER_RESULT (WM_APP + 106)

CFServerDlg::CFServerDlg(CWnd* pParent)
    : CDialogEx(IDD_FILESERVER_DIALOG, pParent) {}

CFServerDlg::~CFServerDlg() {
    if (engine_) { engine_->Stop(); engine_.reset(); }
}

void CFServerDlg::DoDataExchange(CDataExchange* pDX) {
    CDialogEx::DoDataExchange(pDX);
    DDX_Control(pDX, IDC_CHECK_SCHEDULE, scheduleCheckbox_);
    DDX_Control(pDX, IDC_DTP_START_DATE, scheduleStartDate_);
    DDX_Control(pDX, IDC_DTP_START_TIME, scheduleStartTime_);
    DDX_Control(pDX, IDC_DTP_END_DATE, scheduleEndDate_);
    DDX_Control(pDX, IDC_DTP_END_TIME, scheduleEndTime_);
    DDX_Control(pDX, IDC_LIST_CLIENTS, listClients_);
    DDX_Control(pDX, IDC_TREE_FILES, treeFiles_);
    DDX_Control(pDX, IDC_PROGRESS_FILES, progressFiles_);
    DDX_Control(pDX, IDC_LIST_LOG, listLog_);
}

BEGIN_MESSAGE_MAP(CFServerDlg, CDialogEx)
    ON_BN_CLICKED(IDC_BTN_START, &CFServerDlg::OnBnClickedBtnStart)
    ON_BN_CLICKED(IDC_BTN_STOP, &CFServerDlg::OnBnClickedBtnStop)
    ON_BN_CLICKED(IDC_BTN_BROWSE, &CFServerDlg::OnBnClickedBtnBrowse)
    ON_EN_KILLFOCUS(IDC_EDIT_ROOT, &CFServerDlg::OnRootEditFinished)
    ON_BN_CLICKED(IDC_CHECK_SCHEDULE, &CFServerDlg::OnBnClickedScheduleToggle)
    ON_BN_CLICKED(IDC_CHECK_RETENTION_7D, &CFServerDlg::OnBnClickedRetention)
    ON_BN_CLICKED(IDC_CHECK_NO_RESYNC, &CFServerDlg::OnBnClickedNoResync)
    ON_BN_CLICKED(IDC_CHECK_FAST_UNCHANGED, &CFServerDlg::OnBnClickedVerificationOptions)
    ON_BN_CLICKED(IDC_CHECK_COMPARE_LOG, &CFServerDlg::OnBnClickedVerificationOptions)
    ON_BN_CLICKED(IDC_CHECK_SKIP_LOG, &CFServerDlg::OnBnClickedSkipLog)
    ON_BN_CLICKED(IDC_CHECK_FOLDER_FILTER, &CFServerDlg::UpdateFilterControls)
    ON_BN_CLICKED(IDC_CHECK_EXCLUDE_FOLDERS, &CFServerDlg::UpdateFilterControls)
    ON_BN_CLICKED(IDC_CHECK_EXCLUDE_FILES, &CFServerDlg::UpdateFilterControls)
    ON_CONTROL_RANGE(BN_CLICKED, IDC_CHECK_FILTER_TXT, IDC_CHECK_FILTER_ALL, &CFServerDlg::OnBnClickedFilterOption)
    ON_NOTIFY(NM_CLICK, IDC_LIST_CLIENTS, &CFServerDlg::OnClientGroupClick)
    ON_BN_CLICKED(IDC_REBUILD_PROCESSED, &CFServerDlg::OnRebuildProcessed)
    ON_BN_CLICKED(IDC_AUTO_DISK, &CFServerDlg::ToggleDisk)
    ON_BN_CLICKED(IDC_REPEAT_IP, &CFServerDlg::OnRepeatIp)
    ON_NOTIFY(NM_DBLCLK, IDC_LIST_CLIENTS, &CFServerDlg::OnNmDblClickClients)
    ON_NOTIFY(NM_CUSTOMDRAW, IDC_LIST_CLIENTS, &CFServerDlg::OnClientHealthDraw)
    ON_BN_CLICKED(IDC_BTN_HOST_PAUSE, &CFServerDlg::OnBnClickedHostPause)
    ON_BN_CLICKED(IDC_BTN_HOST_DELETE, &CFServerDlg::OnBnClickedHostDelete)
    ON_BN_CLICKED(IDC_BTN_EXE_COPY, &CFServerDlg::OnBnClickedExeCopy)
    ON_BN_CLICKED(IDC_CHECK_CLIENTS_ALL, &CFServerDlg::OnToggleAllClientExports)
    ON_BN_CLICKED(IDC_BTN_CLIENTS_EXPORT, &CFServerDlg::OnExportClients)
    ON_NOTIFY(NM_RCLICK, IDC_LIST_CLIENTS, &CFServerDlg::OnRClickClients)
    ON_NOTIFY(LVN_ITEMCHANGED, IDC_LIST_CLIENTS, &CFServerDlg::OnSelChangeClients)
    ON_NOTIFY(TVN_ITEMEXPANDING, IDC_TREE_FILES, &CFServerDlg::OnTreeItemExpanding)
    ON_NOTIFY(NM_DBLCLK, IDC_TREE_FILES, &CFServerDlg::OnNmDblClickTree)
    ON_WM_CLOSE()
    ON_WM_DESTROY()
    ON_MESSAGE(WM_TRAY_ICON, &CFServerDlg::OnTrayIcon)
    ON_MESSAGE(WM_TRAY_STARTUP, &CFServerDlg::OnTrayStartup)
    ON_REGISTERED_MESSAGE(WM_INSTANCE_EXIT, &CFServerDlg::OnInstanceExit)
    ON_REGISTERED_MESSAGE(WM_TASKBARCREATED, &CFServerDlg::OnTaskbarCreated)
    ON_MESSAGE(WM_APP_STOP_COMPLETE, &CFServerDlg::OnAppStopComplete)
    ON_MESSAGE(WM_APP_CLIENT_FOLDER_RESULT, &CFServerDlg::OnAppClientFolderResult)
    ON_WM_TIMER()
    ON_WM_SIZE()
    ON_WM_GETMINMAXINFO()
    ON_WM_CTLCOLOR()
    ON_WM_SETTINGCHANGE()
    ON_BN_CLICKED(IDC_SHOW_TOKEN, &CFServerDlg::OnToggleToken)
END_MESSAGE_MAP()

BOOL CFServerDlg::OnInitDialog() {
    CDialogEx::OnInitDialog();
    appearance_.Apply(*this, IDC_STATIC_TITLE, {IDC_STATIC_CLIENTS_HEADER,
        IDC_STATIC_TREE_HEADER, IDC_STATIC_PROGRESS, IDC_STATIC_LOG_HEADER, IDC_STATIC_STATUS});
    surface_.Attach(*this,IDC_BTN_START);
    surface_.Title(IDC_STATIC_TITLE);
    surface_.Spinner(IDC_SERVER_SPINNER);
    surface_.Heading(IDC_LIVE_RATE);
    surface_.Heading(IDC_LIVE_ETA);
    surface_.Heading(IDC_DISK_STATUS);
    surface_.Subtle(IDC_DISK_DETAIL);
    surface_.Subtle(IDC_STATIC_PROGRESS_DETAIL);
    surface_.Subtle(IDC_STATIC_HOST_SYNC_COUNTS);
    // Store each resource position once. Scaling from the original coordinates
    // avoids accumulated rounding errors after repeated resize/maximize cycles.
    CRect topBand(0,0,558,120);
    MapDialogRect(topBand);
    for(HWND h=::GetWindow(m_hWnd,GW_CHILD);h;h=::GetWindow(h,GW_HWNDNEXT)){
        CRect r;
        ::GetWindowRect(h,&r);
        ScreenToClient(&r);
        if(r.top<topBand.bottom) settingsFields_.push_back({h,r});
    }
    if (!fsyn::win_instance::ServerGuard().AttachWindow(GetSafeHwnd())) {
        MessageBox(L"Cannot register the single-instance window. Replacement may be unavailable.",
                   L"FileServer", MB_OK | MB_ICONWARNING);
    }

    CheckDlgButton(IDC_REPEAT_IP,BST_CHECKED);
    int order[16]{};
    const int widths[]{144,300,180,215,140,275,110,185,175,165,210,196,230,192,174,180};
    for(int col=0;col<16;++col){
        const auto visual=(col+1)%16;
        order[visual]=col;
        listClients_.InsertColumn(col,Utf8ToWide(host_report::Headers[visual]).c_str(),
            (col<2||col==kIpColumn)?LVCFMT_LEFT:LVCFMT_CENTER,widths[visual]);
    }
    listClients_.SetColumnOrderArray(16,order);
    if(auto* header=listClients_.GetHeaderCtrl()){
        LOGFONTW lf{};
        listClients_.GetFont()->GetLogFont(&lf);
        lf.lfWeight=FW_BOLD;
        if(clientBold_.CreateFontIndirect(&lf))header->SetFont(&clientBold_);
        // HDF_CENTER would also center the folder and NOTE text.
        CClientDC dc(&listClients_);
        const auto height=(std::max)(MulDiv(27,dc.GetDeviceCaps(LOGPIXELSY),96),
            static_cast<int>(std::abs(lf.lfHeight))+6);
        if(hostSpacing_.Create(1,height,ILC_COLOR32,1,1))
            listClients_.SetImageList(&hostSpacing_,LVSIL_SMALL);
    }
    listClients_.SetExtendedStyle(listClients_.GetExtendedStyle() |
        LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP | LVS_EX_CHECKBOXES);
    treeFiles_.SetExtendedStyle(TVS_EX_DOUBLEBUFFER, TVS_EX_DOUBLEBUFFER);
    clientLastPollMs_ = ::GetTickCount64();

    scheduleStartDate_.SetFormat(L"dd/MM/yyyy");
    scheduleEndDate_.SetFormat(L"dd/MM/yyyy");
    scheduleStartTime_.SetFormat(L"HH:mm:ss");
    scheduleEndTime_.SetFormat(L"HH:mm:ss");
    SetScheduleDefaults();

    // Tree root
    treeRoot_ = treeFiles_.InsertItem(_T("Clients"));
    treeFiles_.SetItemData(treeRoot_, 0);
    treeNodeCache_.clear();
    progressFiles_.SetRange32(0, 1000);
    progressFiles_.SetPos(0);
    RefreshTransferProgress();
    SetTimer(kTreeTimerId, 250, nullptr);

    // Giới hạn log
    listLog_.InitStorage(5000, 256);

    // Numeric fields use explicit bounds in addition to ES_NUMBER, not _wtoi.
    SendDlgItemMessage(IDC_EDIT_MAX_CLIENTS, EM_LIMITTEXT, 4, 0);
    SendDlgItemMessage(IDC_MAX_MIB, EM_LIMITTEXT, 3, 0);
    SendDlgItemMessage(IDC_EDIT_ACTIVE_TRANSFERS, EM_LIMITTEXT, 2, 0);
    LoadSettings();
    pausedHosts_->Deserialize(fsyn::WideToUtf8(static_cast<LPCWSTR>(
        AfxGetApp()->GetProfileString(L"Server",L"PausedHostKeysV1",L""))));
    hiddenHistory_->Deserialize(fsyn::WideToUtf8(static_cast<LPCWSTR>(
        AfxGetApp()->GetProfileString(L"Server",L"HiddenHostHistoryV1",L""))));
    latestOnlyRelayPolicy_->Load(fsyn::WideToUtf8(static_cast<LPCWSTR>(
        AfxGetApp()->GetProfileString(L"Server", kLatestOnlyRelayIps, L""))));
    LoadStoredHosts();
    RefreshClientList();
    EnableConfig(true);
    UpdateStatus(_T("Status: Idle"));
    InstallTrayIcon();
    // Keep the window entirely inside the current monitor working area,
    // including the Windows taskbar and display scaling.
    layoutReady_ = true;
    FitWindowToWorkArea();
    LayoutDashboard();
    // Defer auto-start and hiding until the dialog has finished initializing.
    PostMessage(WM_TRAY_STARTUP, 0, 0);
    return TRUE;
}

HBRUSH CFServerDlg::OnCtlColor(CDC* dc, CWnd* control, UINT type) {
    auto brush = CDialogEx::OnCtlColor(dc, control, type);
    if (type == CTLCOLOR_STATIC && control->IsWindowEnabled() &&
        !(control->GetStyle() & ES_READONLY)) {
        const int id = control->GetDlgCtrlID();
        appearance_.ColorText(*dc, id == IDC_STATIC_TITLE || id == IDC_STATIC_STATUS);
    }
    return brush;
}

void CFServerDlg::OnSettingChange(UINT flags, LPCTSTR section) {
    CDialogEx::OnSettingChange(flags, section);
    appearance_.RefreshColors(*this);
}

void CFServerDlg::OnToggleToken() {
    fsyn::SetTokenVisible(*GetDlgItem(IDC_EDIT_TOKEN), IsDlgButtonChecked(IDC_SHOW_TOKEN) == BST_CHECKED);
}


// Responsive dashboard (V8.6.6). The configuration rows remain compact;
// panels, tree, progress and log share the remaining screen height.
void CFServerDlg::FitWindowToWorkArea() {
    if (!::IsWindow(GetSafeHwnd()) || IsZoomed()) return;
    const HMONITOR monitor = ::MonitorFromWindow(GetSafeHwnd(), MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!::GetMonitorInfoW(monitor, &mi)) return;
    const RECT& area = mi.rcWork;
    const int availableW = area.right - area.left;
    const int availableH = area.bottom - area.top;
    if (availableW <= 0 || availableH <= 0) return;
    CRect window;
    GetWindowRect(&window);
    const int padding = 8; // pixels, not dialog units
    const int fittedW = (std::min)(window.Width(), (std::max)(1, availableW - padding*2));
    const int fittedH = (std::min)(window.Height(), (std::max)(1, availableH - padding*2));
    const int newX = area.left + (availableW - fittedW)/2;
    const int newY = area.top + (availableH - fittedH)/2;
    SetWindowPos(nullptr, newX, newY, fittedW, fittedH, SWP_NOZORDER | SWP_NOACTIVATE);
}

void CFServerDlg::OnGetMinMaxInfo(MINMAXINFO* info) {
    CDialogEx::OnGetMinMaxInfo(info);
    if (!layoutReady_ || !::IsWindow(GetSafeHwnd())) return;
    RECT fontUnits{0, 0, 100, 100};
    if (!::MapDialogRect(GetSafeHwnd(), &fontUnits)) return;
    CRect wnd, client;
    GetWindowRect(&wnd);
    GetClientRect(&client);
    const int nonClientWidth = wnd.Width() - client.Width();
    const int nonClientHeight = wnd.Height() - client.Height();
    // Avoid an impossible minimum size on high-DPI 1366x768 monitors.
    const auto monitor = ::MonitorFromWindow(GetSafeHwnd(), MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!::GetMonitorInfoW(monitor, &mi)) return;
    const int workW = mi.rcWork.right - mi.rcWork.left;
    const int workH = mi.rcWork.bottom - mi.rcWork.top;
    const int minW = (558 * fontUnits.right + 50)/100 + nonClientWidth;
    const int minH = (282 * fontUnits.bottom + 50)/100 + nonClientHeight;
    info->ptMinTrackSize.x = (std::min)(minW, (std::max)(1, workW - 16));
    info->ptMinTrackSize.y = (std::min)(minH, (std::max)(1, workH - 16));
}

void CFServerDlg::OnSize(UINT type, int cx, int cy) {
    CDialogEx::OnSize(type, cx, cy);
    if (type != SIZE_MINIMIZED && layoutReady_) LayoutDashboard();
}

void CFServerDlg::LayoutDashboard() {
    if (!layoutReady_ || !::IsWindow(listClients_.GetSafeHwnd()) ||
        !::IsWindow(treeFiles_.GetSafeHwnd())) return;
    CRect client;
    GetClientRect(&client);
    RECT fontUnits{0, 0, 100, 100};
    if (!::MapDialogRect(GetSafeHwnd(), &fontUnits)) return;
    const auto x=[&](int v){return MulDiv(v,fontUnits.right,100);};
    const auto y=[&](int v){return MulDiv(v,fontUnits.bottom,100);};
    // Keep the compact design usable on smaller monitors. At normal desktop
    // sizes give the table most of the additional width and add row padding.
    const int pad=(std::clamp)((int(client.Height())-y(347))/17,0,y(3));
    const int extra=y(16)+6*pad;
    auto layout = fsyn::server_dialog_layout::Compute(
        client.Width(), client.Height()-extra-7*pad, fontUnits.right, fontUnits.bottom);
    if (!layout.fits) return;
    const bool narrow=client.Width()<x(690);
    const int treeWidth=(std::max)(x(narrow?180:195),int(client.Width())/4);
    // Prioritize the live table over empty log space, keeping the log usable.
    const int shift=(std::max)(0,(layout.log.h-y(29))/2);
    layout.clients.h+=shift; layout.tree.h+=shift;
    layout.headline.y+=shift; layout.progress.y+=shift; layout.detail.y+=shift;
    layout.logHeader.y+=shift; layout.log.y+=shift; layout.log.h-=shift;
    const int add=layout.tree.w-treeWidth;
    layout.clients.w+=add;
    layout.clientsHeader.w+=add;
    layout.tree.x+=add; layout.tree.w-=add;
    layout.treeHeader.x+=add; layout.treeHeader.w-=add;
    layout.hostSyncCounts.y+=pad;
    layout.exportAll.y+=pad;
    layout.exportButton.y+=pad;
    layout.clients.y+=2*pad; layout.tree.y+=2*pad;
    layout.headline.y+=4*pad; layout.progress.y+=4*pad; layout.detail.y+=4*pad;
    layout.logHeader.y+=5*pad; layout.log.y+=6*pad; layout.status.y+=7*pad;
    HDWP batch = ::BeginDeferWindowPos(72);
    if (!batch) return;
    const int usable=client.Width()-2*x(12);
    for(const auto& field:settingsFields_){
        if(!batch) return;
        const CRect& r=field.original;
        const int row=r.top<y(24)?0:1+(r.top-y(28))/y(18);
        const int left=x(12)+MulDiv(r.left-x(12),usable,x(534));
        const int right=x(12)+MulDiv(r.right-x(12),usable,x(534));
        batch=::DeferWindowPos(batch,field.window,nullptr,left,r.top+pad*row,
            right-left,r.Height(),SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOOWNERZORDER);
    }
    const auto move = [&](UINT id, const fsyn::server_dialog_layout::Rect& r) {
        if (!batch) return;
        HWND child = ::GetDlgItem(GetSafeHwnd(), id);
        if (child) batch = ::DeferWindowPos(batch, child, nullptr,
            r.x, r.y+extra, r.w, r.h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    };
    move(IDC_DISK_DETAIL,{layout.headline.x,y(121)+5*pad-extra,
        layout.headline.w,MulDiv(12,fontUnits.bottom,100)});
    // Reserve the right part of the HostKey header for admin buttons.
    auto countArea=layout.clientsHeader;
    const int buttonWidth=(48*fontUnits.right+50)/100;
    const int buttonGap=(4*fontUnits.right+50)/100;
    countArea.w=(std::max)(1,layout.clientsHeader.w-2*buttonWidth-2*buttonGap);
    move(IDC_STATIC_CLIENTS_HEADER, countArea);
    auto pauseButton=layout.clientsHeader;
    pauseButton.x=layout.clientsHeader.x+countArea.w+buttonGap;
    pauseButton.w=buttonWidth;
    pauseButton.h=(16*fontUnits.bottom+50)/100;
    pauseButton.y=layout.clientsHeader.y-(2*fontUnits.bottom+50)/100;
    move(IDC_BTN_HOST_PAUSE,pauseButton);
    auto deleteButton=pauseButton;
    deleteButton.x=pauseButton.x+buttonWidth+buttonGap;
    move(IDC_BTN_HOST_DELETE,deleteButton);
    auto treeArea=layout.treeHeader;
    auto rebuildButton=pauseButton;
    rebuildButton.w=x(narrow?91:109);
    rebuildButton.x=treeArea.x+treeArea.w-rebuildButton.w;
    treeArea.w=(std::max)(1,treeArea.w-rebuildButton.w-buttonGap);
    move(IDC_STATIC_TREE_HEADER,treeArea);
    move(IDC_REBUILD_PROCESSED,rebuildButton);
    auto counts=layout.hostSyncCounts, repeat=layout.exportAll;
    repeat.w=MulDiv(70,fontUnits.right,100);
    repeat.x-=repeat.w+buttonGap;
    counts.w=(std::max)(1,repeat.x-buttonGap-counts.x);
    move(IDC_REPEAT_IP,repeat);
    move(IDC_STATIC_HOST_SYNC_COUNTS, counts);
    move(IDC_CHECK_CLIENTS_ALL, layout.exportAll);
    move(IDC_BTN_CLIENTS_EXPORT, layout.exportButton);
    move(IDC_LIST_CLIENTS, layout.clients);
    move(IDC_TREE_FILES, layout.tree);
    auto summary=layout.headline;
    auto elapsed=summary, rate=summary;
    elapsed.w=x(87); elapsed.x=summary.x+summary.w-elapsed.w;
    rate.w=x(86); rate.x=elapsed.x-x(6)-rate.w;
    summary.w=rate.x-summary.x-x(6);
    move(IDC_STATIC_PROGRESS, summary);
    move(IDC_LIVE_RATE,rate);
    move(IDC_LIVE_ETA,elapsed);
    move(IDC_PROGRESS_FILES, layout.progress);
    move(IDC_STATIC_PROGRESS_DETAIL, layout.detail);
    auto logHeader = layout.logHeader;
    auto copyButton = layout.logHeader;
    copyButton.w = (117 * fontUnits.right + 50) / 100;
    copyButton.h = (16 * fontUnits.bottom + 50) / 100;
    copyButton.x = layout.logHeader.x + layout.logHeader.w - copyButton.w;
    copyButton.y -= (1 * fontUnits.bottom + 50) / 100;
    logHeader.w = (std::max)(1, layout.logHeader.w - copyButton.w - buttonGap);
    move(IDC_STATIC_LOG_HEADER, logHeader);
    move(IDC_BTN_EXE_COPY, copyButton);
    move(IDC_LIST_LOG, layout.log);
    move(IDC_STATIC_STATUS, layout.status);
    if (!batch) return; // Nothing applied if Windows rejected the batch.
    ::EndDeferWindowPos(batch);
    const int left=x(5),right=client.Width()-left;
    const int breakY=layout.headline.y+extra-y(3)-pad;
    surface_.Cards({CRect(left,y(24),right,y(135)+5*pad),
        CRect(left,y(136)+6*pad,right,breakY-pad),
        CRect(left,breakY,right,layout.status.y+extra-y(1)-pad/2)});
    // Leave the diagnosis beside the path, even at narrow window sizes.
    const auto columnPixels = [&](int dialogUnits) { return MulDiv(dialogUnits, fontUnits.right, 100); };
    const bool compact=layout.clients.w<columnPixels(580);
    const int ipWidth=columnPixels(narrow?69:compact?71:78);
    const int statusWidth=columnPixels(narrow?94:compact?105:120);
    const int filesWidth=columnPixels(narrow?68:compact?72:80);
    const int noteWidth=compact?columnPixels(narrow?47:82):
        (std::clamp)(layout.clients.w/5,columnPixels(96),columnPixels(165));
    const int hostWidth=(std::max)(columnPixels(narrow?79:123),
        layout.clients.w-ipWidth-noteWidth-statusWidth-filesWidth-columnPixels(14));
    const std::pair<int,int> widths[]={{kIpColumn,ipWidth},{0,hostWidth},{1,noteWidth},
        {2,statusWidth},{3,filesWidth},{kHealthColumn,columnPixels(62)}};
    for (const auto& [column, width] : widths) {
        if (listClients_.GetColumnWidth(column) != width) listClients_.SetColumnWidth(column, width);
    }
}

void CFServerDlg::ToggleDisk(){
    GetDlgItem(IDC_MAX_MIB)->EnableWindow(GetDlgItem(IDC_AUTO_DISK)->IsWindowEnabled()&&
        IsDlgButtonChecked(IDC_AUTO_DISK)==BST_CHECKED);
    if(!running_){
        SetDlgItemText(IDC_DISK_STATUS,L"Ready");
        SetDlgItemText(IDC_LIVE_RATE,L"RX   -- MB/s");
        SetDlgItemText(IDC_DISK_DETAIL,IsDlgButtonChecked(IDC_AUTO_DISK)==BST_CHECKED?
            L"Active files sets the maximum. Disk metrics available after Start.":
            L"Standard limits. Disk optimization is off.");
    }
}
void CFServerDlg::ShowDisk(const disk::Status& d){
    const auto& s=d.sample;
    CStringW title,detail,device;
    if(d.mode==disk::Mode::Off){
        title.Format(L"OFF    Active %u / %u",d.active,d.slots);
        detail.Format(L"Standard limits     Receive limit %.1f MiB/s",double(d.rate)/disk::MiB);
    }else{
        title.Format(L"%s    Active %u / %u    Max %u",Utf8ToWide(disk::Label(d.mode)).c_str(),
            d.active,d.slots,d.maxSlots);
        if(s.physical>=0)device.Format(L"Disk %d",s.physical);
        else device=L"Volume";
        auto unit=[](double n,int digits=0){
            CStringW v;if(n<0)v=L"--";else v.Format(L"%.*f",digits,n);return v;
        };
        detail.Format(L"%s  %s%%   R %s   W %s MiB/s   Lat %s ms   Q %s   CPU %s%%   RAM free %s%%   RX %.1f  /  %.1f MiB/s",
            device.GetString(),unit(s.busy).GetString(),unit(s.read,1).GetString(),unit(s.write,1).GetString(),
            unit(s.Latency(),1).GetString(),unit(s.queue,1).GetString(),unit(s.cpu).GetString(),
            unit(s.freePct).GetString(),d.received,double(d.rate)/disk::MiB);
    }
    CStringW speed=L"RX   -- MB/s";
    if(d.mode!=disk::Mode::Off && d.received>=0.)
        speed.Format(L"RX   %.2f MB/s", d.received*double(disk::MiB)/1000000.);
    SetDlgItemText(IDC_LIVE_RATE,speed);
    SetDlgItemText(IDC_DISK_STATUS,title);SetDlgItemText(IDC_DISK_DETAIL,detail);
}

void CFServerDlg::EnableConfig(bool enabled) {
    GetDlgItem(IDC_EDIT_PORT)->EnableWindow(enabled);
    GetDlgItem(IDC_EDIT_TOKEN)->EnableWindow(enabled);
    GetDlgItem(IDC_EDIT_MAX_CLIENTS)->EnableWindow(enabled);
    GetDlgItem(IDC_EDIT_ACTIVE_TRANSFERS)->EnableWindow(enabled);
    GetDlgItem(IDC_AUTO_DISK)->EnableWindow(enabled);
    ToggleDisk();
    GetDlgItem(IDC_EDIT_ROOT)->EnableWindow(enabled);
    GetDlgItem(IDC_BTN_BROWSE)->EnableWindow(enabled);
    GetDlgItem(IDC_CHECK_RETENTION_7D)->EnableWindow(enabled);
    GetDlgItem(IDC_CHECK_NO_RESYNC)->EnableWindow(enabled);
    GetDlgItem(IDC_CHECK_FAST_UNCHANGED)->EnableWindow(enabled);
    GetDlgItem(IDC_CHECK_COMPARE_LOG)->EnableWindow(enabled);
    GetDlgItem(IDC_CHECK_SKIP_LOG)->EnableWindow(enabled);
    const UINT filterIds[] = { IDC_CHECK_FILTER_TXT, IDC_CHECK_FILTER_CSV,
        IDC_CHECK_FILTER_RAW, IDC_CHECK_FILTER_INI, IDC_CHECK_FILTER_RTF,
        IDC_CHECK_FILTER_OTHER, IDC_CHECK_FILTER_ALL };
    for (const UINT id : filterIds) GetDlgItem(id)->EnableWindow(enabled);
    UpdateFilterControls();
    scheduleCheckbox_.EnableWindow(enabled);
    const bool dateEnabled = enabled && scheduleCheckbox_.GetCheck() == BST_CHECKED;
    scheduleStartDate_.EnableWindow(dateEnabled);
    scheduleStartTime_.EnableWindow(dateEnabled);
    scheduleEndDate_.EnableWindow(dateEnabled);
    scheduleEndTime_.EnableWindow(dateEnabled);
    GetDlgItem(IDC_BTN_START)->EnableWindow(enabled);
    GetDlgItem(IDC_BTN_STOP)->EnableWindow(!enabled);
}

void CFServerDlg::LoadSettings() {
    CWinApp* app = AfxGetApp();
    GetDlgItem(IDC_EDIT_PORT)->SetWindowTextW(app->GetProfileString(L"Server", L"Port", L"9797"));
    // Migrate the legacy default before automatic startup; preserve custom tokens.
    const CStringW savedToken = app->GetProfileString(L"Server", L"Token", L"");
    const CStringW resolvedToken(fsyn::default_token::Resolve(
        static_cast<LPCWSTR>(savedToken)).c_str());
    GetDlgItem(IDC_EDIT_TOKEN)->SetWindowTextW(resolvedToken);
    if (resolvedToken != savedToken) {
        if (!app->WriteProfileString(L"Server", L"Token", resolvedToken)) {
            AppendLog("WARN: cannot save migrated Token; using resolved token for this session.");
        }
    }
    // Values saved by older versions are absent: restore the tested defaults.
    const auto readLimit = [&](LPCWSTR key, LPCWSTR fallback, unsigned lo, unsigned hi, UINT id) {
        CStringW stored = app->GetProfileString(L"Server", key, fallback);
        unsigned value = 0;
        if (!fsyn::ui_server_limits::Parse(static_cast<LPCWSTR>(stored), lo, hi, value))
            stored = fallback;
        GetDlgItem(id)->SetWindowTextW(stored);
    };
    readLimit(L"AdaptiveMaxMiB",L"40",2,150,IDC_MAX_MIB);
    CheckDlgButton(IDC_AUTO_DISK,app->GetProfileInt(L"Server",L"AutoDiskV1",1)==1?BST_CHECKED:BST_UNCHECKED);
    readLimit(L"MaxClients", L"512", fsyn::ui_server_limits::kMinClients,
              fsyn::ui_server_limits::kMaxClients, IDC_EDIT_MAX_CLIENTS);
    readLimit(L"MaxActiveTransfers", L"12", fsyn::ui_server_limits::kMinTransfers,
              fsyn::ui_server_limits::kMaxTransfers, IDC_EDIT_ACTIVE_TRANSFERS);
    CString root = app->GetProfileString(L"Server", L"Root", L"");
    GetDlgItem(IDC_EDIT_ROOT)->SetWindowTextW(root);
    rootUtf16_ = (LPCWSTR)root;
    const CStringW approved=app->GetProfileString(L"Server",L"RetentionApprovedRootV8619",L"");
    retentionApprovedRoot_=static_cast<LPCWSTR>(approved);
    CheckDlgButton(IDC_CHECK_RETENTION_7D,!retentionApprovedRoot_.empty() &&
        fsyn::server_data_layout::NormalizeComparable(retentionApprovedRoot_)==
        fsyn::server_data_layout::NormalizeComparable(rootUtf16_) ? BST_CHECKED : BST_UNCHECKED);
    const CStringW noResync=app->GetProfileString(L"Server",L"NoResyncApprovedRootV8620",L"");
    noResyncApprovedRoot_=static_cast<LPCWSTR>(noResync);
    CheckDlgButton(IDC_CHECK_NO_RESYNC,!noResyncApprovedRoot_.empty()&&
        fsyn::server_data_layout::NormalizeComparable(noResyncApprovedRoot_)==
        fsyn::server_data_layout::NormalizeComparable(rootUtf16_)?BST_CHECKED:BST_UNCHECKED);
    CheckDlgButton(IDC_CHECK_FAST_UNCHANGED,app->GetProfileInt(L"Server",L"FastUnchangedV8625",1)==1?BST_CHECKED:BST_UNCHECKED);
    CheckDlgButton(IDC_CHECK_COMPARE_LOG,app->GetProfileInt(L"Server",L"CompareLogV8625",0)==1?BST_CHECKED:BST_UNCHECKED);
    CheckDlgButton(IDC_CHECK_SKIP_LOG,app->GetProfileInt(L"Server",L"SkipLogFilesV8629",0)==1?BST_CHECKED:BST_UNCHECKED);
    CheckDlgButton(IDC_CHECK_FOLDER_FILTER, app->GetProfileInt(L"Server", L"FolderFilterEnabledV1", 0)
        ? BST_CHECKED : BST_UNCHECKED);
    GetDlgItem(IDC_EDIT_FOLDER_FILTER)->SetWindowTextW(app->GetProfileString(L"Server", L"FolderFilterNamesV1", L""));
    SendDlgItemMessage(IDC_EDIT_FOLDER_FILTER, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(L"Data, Images"));
    SendDlgItemMessage(IDC_EDIT_EXCLUDE_FOLDERS, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(L"Temp, Cache"));
    SendDlgItemMessage(IDC_EDIT_EXCLUDE_FILES, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(L"draft.txt, backup.zip"));
    for (const auto& control : pathExclusionControls) {
        CheckDlgButton(control.checkbox, app->GetProfileInt(L"Server", control.enabledKey, 0)
            ? BST_CHECKED : BST_UNCHECKED);
        GetDlgItem(control.edit)->SetWindowTextW(app->GetProfileString(L"Server", control.namesKey, L""));
    }
    const CStringW savedFilter = app->GetProfileString(L"Server", L"Filter", L"*");
    const auto parsed = fsyn::ui_filter::Parse(fsyn::WideToUtf8(static_cast<LPCWSTR>(savedFilter)));
    // Keep the previous extension choices separately from the active ALL filter.
    // A saved '*' must not destroy the user's XML/JSON/RAW/... selections.
    const CStringW savedDraft = app->GetProfileString(L"Server", L"FilterLastSelection", L"");
    const auto prior = fsyn::ui_filter::Parse(fsyn::WideToUtf8(static_cast<LPCWSTR>(savedDraft)));
    const auto displayed = savedDraft.IsEmpty() ? parsed : fsyn::ui_filter::DisplaySelection(parsed, prior);
    CheckDlgButton(IDC_CHECK_FILTER_TXT, displayed.txt ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(IDC_CHECK_FILTER_CSV, displayed.csv ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(IDC_CHECK_FILTER_RAW, displayed.raw ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(IDC_CHECK_FILTER_INI, displayed.ini ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(IDC_CHECK_FILTER_RTF, displayed.rtf ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(IDC_CHECK_FILTER_OTHER, displayed.other ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(IDC_CHECK_FILTER_ALL, parsed.all ? BST_CHECKED : BST_UNCHECKED);
    GetDlgItem(IDC_EDIT_FILTER)->SetWindowTextW(fsyn::Utf8ToWide(displayed.custom).c_str());
    UpdateFilterControls();
    // New one-shot schedule settings. Legacy Window/Cycle settings are intentionally ignored.
    scheduleCheckbox_.SetCheck(app->GetProfileInt(L"ScheduleOnce", L"Enabled", 0) ? BST_CHECKED : BST_UNCHECKED);
    auto loadTime = [&](LPCWSTR key, CDateTimeCtrl& date, CDateTimeCtrl& time) {
        CString saved = app->GetProfileString(L"ScheduleOnce", key, L"");
        int year=0, month=0, day=0, hour=0, minute=0, second=0;
        if (swscanf_s(static_cast<LPCWSTR>(saved), L"%d-%d-%d %d:%d:%d", &year, &month, &day, &hour, &minute, &second) != 6)
            return;
        std::tm local{};
        local.tm_year = year - 1900; local.tm_mon = month - 1; local.tm_mday = day;
        local.tm_hour = hour; local.tm_min = minute; local.tm_sec = second;
        local.tm_isdst = -1;
        std::time_t epoch = std::mktime(&local);
        if (epoch == static_cast<std::time_t>(-1)) return;
        std::tm verify{};
        if (localtime_s(&verify, &epoch) != 0 || verify.tm_year != year-1900 ||
            verify.tm_mon != month-1 || verify.tm_mday != day ||
            verify.tm_hour != hour || verify.tm_min != minute || verify.tm_sec != second) return;
        PutPickerDateTime(date, time, std::chrono::system_clock::from_time_t(epoch));
    };
    loadTime(L"StartLocal", scheduleStartDate_, scheduleStartTime_);
    loadTime(L"EndLocal", scheduleEndDate_, scheduleEndTime_);
    UpdateScheduleControls();
}

void CFServerDlg::OnBnClickedVerificationOptions() {
    CWinApp* app=AfxGetApp();
    const BOOL fastSaved=app->WriteProfileInt(L"Server",L"FastUnchangedV8625",
        IsDlgButtonChecked(IDC_CHECK_FAST_UNCHANGED)==BST_CHECKED?1:0);
    const BOOL statsSaved=app->WriteProfileInt(L"Server",L"CompareLogV8625",
        IsDlgButtonChecked(IDC_CHECK_COMPARE_LOG)==BST_CHECKED?1:0);
    if(!fastSaved||!statsSaved)AppendLog("Verification options: could not save settings; current selection applies at Start.");
}

void CFServerDlg::OnBnClickedSkipLog() {
    if (!AfxGetApp()->WriteProfileInt(L"Server",L"SkipLogFilesV8629",
            IsDlgButtonChecked(IDC_CHECK_SKIP_LOG)==BST_CHECKED?1:0))
        AppendLog("Skip .log: could not save settings; current selection applies at Start.");
}

void CFServerDlg::SaveSettings() {
    CWinApp* app = AfxGetApp();
    CString s;
    GetDlgItem(IDC_EDIT_PORT)->GetWindowTextW(s);        app->WriteProfileString(L"Server", L"Port", s);
    GetDlgItem(IDC_EDIT_TOKEN)->GetWindowTextW(s);       app->WriteProfileString(L"Server", L"Token", s);
    GetDlgItem(IDC_EDIT_MAX_CLIENTS)->GetWindowTextW(s); app->WriteProfileString(L"Server", L"MaxClients", s);
    GetDlgItem(IDC_EDIT_ACTIVE_TRANSFERS)->GetWindowTextW(s); app->WriteProfileString(L"Server", L"MaxActiveTransfers", s);
    app->WriteProfileInt(L"Server",L"AutoDiskV1",IsDlgButtonChecked(IDC_AUTO_DISK)==BST_CHECKED);
    GetDlgItem(IDC_MAX_MIB)->GetWindowTextW(s);
    unsigned mb=0;
    if(ui_server_limits::Parse(s.GetString(),2,150,mb))app->WriteProfileString(L"Server",L"AdaptiveMaxMiB",s);
    GetDlgItem(IDC_EDIT_ROOT)->GetWindowTextW(s);        app->WriteProfileString(L"Server", L"Root", s);
    CStringW filter, error;
    if (BuildSelectedFilter(filter, error)) app->WriteProfileString(L"Server", L"Filter", filter);
    CStringW folders;
    GetDlgItem(IDC_EDIT_FOLDER_FILTER)->GetWindowTextW(folders);
    if (app->WriteProfileString(L"Server", L"FolderFilterNamesV1", folders))
        app->WriteProfileInt(L"Server", L"FolderFilterEnabledV1",
            IsDlgButtonChecked(IDC_CHECK_FOLDER_FILTER) == BST_CHECKED);
    for (const auto& control : pathExclusionControls) {
        CStringW names;
        GetDlgItem(control.edit)->GetWindowTextW(names);
        if (app->WriteProfileString(L"Server", control.namesKey, names))
            app->WriteProfileInt(L"Server", control.enabledKey, IsDlgButtonChecked(control.checkbox) == BST_CHECKED);
    }
    // Persist the previous explicit choices even when '*' is currently active.
    fsyn::ui_filter::Selection draft;
    draft.txt = IsDlgButtonChecked(IDC_CHECK_FILTER_TXT) == BST_CHECKED;
    draft.csv = IsDlgButtonChecked(IDC_CHECK_FILTER_CSV) == BST_CHECKED;
    draft.raw = IsDlgButtonChecked(IDC_CHECK_FILTER_RAW) == BST_CHECKED;
    draft.ini = IsDlgButtonChecked(IDC_CHECK_FILTER_INI) == BST_CHECKED;
    draft.rtf = IsDlgButtonChecked(IDC_CHECK_FILTER_RTF) == BST_CHECKED;
    draft.other = IsDlgButtonChecked(IDC_CHECK_FILTER_OTHER) == BST_CHECKED;
    CStringW custom;
    GetDlgItem(IDC_EDIT_FILTER)->GetWindowTextW(custom);
    draft.custom = fsyn::WideToUtf8(static_cast<LPCWSTR>(custom));
    std::string draftSpec, draftError;
    if (fsyn::ui_filter::Compose(draft, draftSpec, draftError)) {
        app->WriteProfileString(L"Server", L"FilterLastSelection", fsyn::Utf8ToWide(draftSpec).c_str());
    }
    app->WriteProfileInt(L"ScheduleOnce", L"Enabled", scheduleCheckbox_.GetCheck() == BST_CHECKED ? 1 : 0);
    auto saveTime = [&](LPCWSTR key, const CDateTimeCtrl& date, const CDateTimeCtrl& time) {
        SYSTEMTIME d{}, t{};
        if (date.GetTime(&d) != GDT_VALID || time.GetTime(&t) != GDT_VALID) return;
        CString value;
        value.Format(L"%04u-%02u-%02u %02u:%02u:%02u",
            static_cast<unsigned>(d.wYear), static_cast<unsigned>(d.wMonth),
            static_cast<unsigned>(d.wDay), static_cast<unsigned>(t.wHour),
            static_cast<unsigned>(t.wMinute), static_cast<unsigned>(t.wSecond));
        app->WriteProfileString(L"ScheduleOnce", key, value);
    };
    saveTime(L"StartLocal", scheduleStartDate_, scheduleStartTime_);
    saveTime(L"EndLocal", scheduleEndDate_, scheduleEndTime_);
}

void CFServerDlg::UpdateFilterControls() {
    const bool enabled = !running_ && !stopping_ && !scheduleWaiting_;
    const bool other = IsDlgButtonChecked(IDC_CHECK_FILTER_OTHER) == BST_CHECKED;
    const bool all = IsDlgButtonChecked(IDC_CHECK_FILTER_ALL) == BST_CHECKED;
    const auto controlState = fsyn::ui_filter::GetControlState(enabled, all, other);
    GetDlgItem(IDC_CHECK_FOLDER_FILTER)->EnableWindow(enabled);
    GetDlgItem(IDC_EDIT_FOLDER_FILTER)->EnableWindow(
        enabled && IsDlgButtonChecked(IDC_CHECK_FOLDER_FILTER) == BST_CHECKED);
    for (const auto& control : pathExclusionControls) {
        GetDlgItem(control.checkbox)->EnableWindow(enabled);
        GetDlgItem(control.edit)->EnableWindow(enabled && IsDlgButtonChecked(control.checkbox) == BST_CHECKED);
    }
    // ALL (*) keeps all options visible, but locks them for both mouse and keyboard.
    // Do not erase checked states; they are restored as soon as ALL is unchecked.
    const UINT extensionIds[] = { IDC_CHECK_FILTER_TXT, IDC_CHECK_FILTER_CSV,
        IDC_CHECK_FILTER_RAW, IDC_CHECK_FILTER_INI, IDC_CHECK_FILTER_RTF,
        IDC_CHECK_FILTER_OTHER };
    for (const UINT id : extensionIds) {
        if (auto* control = GetDlgItem(id)) {
            control->ShowWindow(SW_SHOW);
            control->EnableWindow(controlState.extensionOptionsEnabled);
        }
    }
    if (auto* edit = GetDlgItem(IDC_EDIT_FILTER)) {
        edit->ShowWindow(SW_SHOW);
        edit->EnableWindow(controlState.customEditorEnabled);
    }
}

void CFServerDlg::OnBnClickedFilterOption(UINT nID) {
    // Other options cannot be clicked when ALL is checked, so no need to
    // forcibly clear their state. Keep them for the next time ALL is off.
    if (nID != IDC_CHECK_FILTER_ALL) {
        CheckDlgButton(IDC_CHECK_FILTER_ALL, BST_UNCHECKED);
    }
    UpdateFilterControls();
}

bool CFServerDlg::BuildSelectedFilter(CStringW& result, CStringW& validationMessage) {
    fsyn::ui_filter::Selection selected;
    selected.all = IsDlgButtonChecked(IDC_CHECK_FILTER_ALL) == BST_CHECKED;
    selected.txt = IsDlgButtonChecked(IDC_CHECK_FILTER_TXT) == BST_CHECKED;
    selected.csv = IsDlgButtonChecked(IDC_CHECK_FILTER_CSV) == BST_CHECKED;
    selected.raw = IsDlgButtonChecked(IDC_CHECK_FILTER_RAW) == BST_CHECKED;
    selected.ini = IsDlgButtonChecked(IDC_CHECK_FILTER_INI) == BST_CHECKED;
    selected.rtf = IsDlgButtonChecked(IDC_CHECK_FILTER_RTF) == BST_CHECKED;
    selected.other = IsDlgButtonChecked(IDC_CHECK_FILTER_OTHER) == BST_CHECKED;
    CStringW custom;
    GetDlgItem(IDC_EDIT_FILTER)->GetWindowTextW(custom);
    selected.custom = fsyn::WideToUtf8(static_cast<LPCWSTR>(custom));
    std::string out, error;
    if (!fsyn::ui_filter::Compose(selected, out, error)) {
        validationMessage = fsyn::Utf8ToWide(error).c_str();
        return false;
    }
    result = fsyn::Utf8ToWide(out).c_str();
    return true;
}

void CFServerDlg::OnBnClickedBtnBrowse() {
    BROWSEINFOW bi{};
    bi.lpszTitle = L"Chọn thư mục gốc lưu file";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
    if (pidl) {
        wchar_t path[MAX_PATH] = { 0 };
        if (SHGetPathFromIDListW(pidl, path)) {
            GetDlgItem(IDC_EDIT_ROOT)->SetWindowTextW(path);
            rootUtf16_ = path;
            CheckRetentionRoot();
            LoadStoredHosts();
            RefreshClientList();
        }
        CoTaskMemFree(pidl);
    }
}

void CFServerDlg::OnRootEditFinished() {
    if(running_ || scheduleWaiting_ || stopping_) return;
    CStringW root;
    GetDlgItem(IDC_EDIT_ROOT)->GetWindowTextW(root);
    CheckRetentionRoot();
    if(std::wstring(static_cast<LPCWSTR>(root))==loadedTreeRoot_) return;
    LoadStoredHosts();
    RefreshClientList();
}

void CFServerDlg::CheckRetentionRoot() {
    CStringW selected;GetDlgItem(IDC_EDIT_ROOT)->GetWindowTextW(selected);
    if(noResyncApprovedRoot_.empty() ||
       fsyn::server_data_layout::NormalizeComparable(noResyncApprovedRoot_)!=
       fsyn::server_data_layout::NormalizeComparable(static_cast<LPCWSTR>(selected))) {
        CheckDlgButton(IDC_CHECK_NO_RESYNC,BST_UNCHECKED);
        noResyncApprovedRoot_.clear();
        AfxGetApp()->WriteProfileString(L"Server",L"NoResyncApprovedRootV8620",L"");
    }
    if(retentionApprovedRoot_.empty() ||
       fsyn::server_data_layout::NormalizeComparable(retentionApprovedRoot_)!=
       fsyn::server_data_layout::NormalizeComparable(static_cast<LPCWSTR>(selected))) {
        CheckDlgButton(IDC_CHECK_RETENTION_7D,BST_UNCHECKED);
        retentionApprovedRoot_.clear();
        AfxGetApp()->WriteProfileString(L"Server",L"RetentionApprovedRootV8619",L"");
    }
}

void CFServerDlg::OnBnClickedRetention() {
    if(IsDlgButtonChecked(IDC_CHECK_RETENTION_7D)!=BST_CHECKED) {
        retentionApprovedRoot_.clear();
        AfxGetApp()->WriteProfileString(L"Server",L"RetentionApprovedRootV8619",L"");
        return;
    }
    CStringW root;GetDlgItem(IDC_EDIT_ROOT)->GetWindowTextW(root);
    if(root.IsEmpty()) {CheckDlgButton(IDC_CHECK_RETENTION_7D,BST_UNCHECKED);return;}
    CStringW msg;
    msg.Format(L"PERMANENTLY delete managed Server Data files after 7 days?\n\n"
        L"ServerRoot: %s\n\n"
        L"Includes old versions and existing files in bound Client data folders. "
        L"The newer local creation/write time is used; existing file times may approximate commit age.\n"
        L"Client originals and private metadata are not deleted. Files may be transferred again on reconnect.\n"
        L"This does not use the Recycle Bin. Enable only after checking backups.",static_cast<LPCWSTR>(root));
    if(MessageBox(msg,L"Enable 7-day Data retention",MB_YESNO|MB_ICONWARNING|MB_DEFBUTTON2)!=IDYES) {
        CheckDlgButton(IDC_CHECK_RETENTION_7D,BST_UNCHECKED);return;
    }
    retentionApprovedRoot_=static_cast<LPCWSTR>(root);
    if(!AfxGetApp()->WriteProfileString(L"Server",L"RetentionApprovedRootV8619",retentionApprovedRoot_.c_str())) {
        retentionApprovedRoot_.clear();CheckDlgButton(IDC_CHECK_RETENTION_7D,BST_UNCHECKED);
        MessageBox(L"Could not save retention approval. Retention remains OFF.",L"Retention",MB_ICONERROR);
    }
}

void CFServerDlg::OnBnClickedNoResync() {
    const auto app=AfxGetApp();
    if(IsDlgButtonChecked(IDC_CHECK_NO_RESYNC)!=BST_CHECKED) {
        noResyncApprovedRoot_.clear();app->WriteProfileString(L"Server",L"NoResyncApprovedRootV8620",L"");return;
    }
    CStringW root;GetDlgItem(IDC_EDIT_ROOT)->GetWindowTextW(root);
    if(root.IsEmpty()||MessageBox(L"Skip previously verified generations missing from this ServerRoot?\n\n"
        L"A deleted generation will not be downloaded again, even if edited in place on the Client. "
        L"A new file identity may still synchronize. Old untracked deletions cannot be inferred.\n"
        L"Uncheck to allow restoration. Existing Client files are not deleted.",
        L"No resync deleted files",MB_YESNO|MB_ICONWARNING|MB_DEFBUTTON2)!=IDYES) {
        CheckDlgButton(IDC_CHECK_NO_RESYNC,BST_UNCHECKED);return;
    }
    noResyncApprovedRoot_=static_cast<LPCWSTR>(root);
    if(!app->WriteProfileString(L"Server",L"NoResyncApprovedRootV8620",noResyncApprovedRoot_.c_str())) {
        noResyncApprovedRoot_.clear();CheckDlgButton(IDC_CHECK_NO_RESYNC,BST_UNCHECKED);
        MessageBox(L"Could not save approval. No-resync remains OFF.",L"FileServer",MB_ICONERROR);
    }
}

void CFServerDlg::OnBnClickedScheduleToggle() {
    UpdateScheduleControls();
}

void CFServerDlg::UpdateScheduleControls() {
    const bool active = !running_ && !stopping_ && !scheduleWaiting_;
    const bool enabled = active && scheduleCheckbox_.GetCheck() == BST_CHECKED;
    scheduleStartDate_.EnableWindow(enabled);
    scheduleStartTime_.EnableWindow(enabled);
    scheduleEndDate_.EnableWindow(enabled);
    scheduleEndTime_.EnableWindow(enabled);
}

void CFServerDlg::SetScheduleDefaults() {
    auto now = std::chrono::system_clock::now();
    PutPickerDateTime(scheduleStartDate_, scheduleStartTime_, now + std::chrono::minutes(1));
    PutPickerDateTime(scheduleEndDate_, scheduleEndTime_, now + std::chrono::hours(1) + std::chrono::minutes(1));
}

bool CFServerDlg::PutPickerDateTime(CDateTimeCtrl& datePicker, CDateTimeCtrl& timePicker,
    fsyn::AbsoluteScheduleWindow::Clock::time_point when) {
    std::time_t raw = std::chrono::system_clock::to_time_t(when);
    std::tm local{};
    if (localtime_s(&local, &raw) != 0) return false;
    SYSTEMTIME data{};
    data.wYear   = static_cast<WORD>(local.tm_year + 1900);
    data.wMonth  = static_cast<WORD>(local.tm_mon + 1);
    data.wDay    = static_cast<WORD>(local.tm_mday);
    data.wHour   = static_cast<WORD>(local.tm_hour);
    data.wMinute = static_cast<WORD>(local.tm_min);
    data.wSecond = static_cast<WORD>(local.tm_sec);
    return datePicker.SetTime(&data) && timePicker.SetTime(&data);
}

bool CFServerDlg::ReadPickerDateTime(const CDateTimeCtrl& datePicker,
    const CDateTimeCtrl& timePicker,
    fsyn::AbsoluteScheduleWindow::Clock::time_point& out) const {
    SYSTEMTIME date{}, time{};
    if (datePicker.GetTime(&date) != GDT_VALID || timePicker.GetTime(&time) != GDT_VALID)
        return false;
    std::tm local{};
    local.tm_year = static_cast<int>(date.wYear) - 1900;
    local.tm_mon = static_cast<int>(date.wMonth) - 1;
    local.tm_mday = static_cast<int>(date.wDay);
    local.tm_hour = static_cast<int>(time.wHour);
    local.tm_min = static_cast<int>(time.wMinute);
    local.tm_sec = static_cast<int>(time.wSecond);
    local.tm_isdst = -1;
    std::time_t t = std::mktime(&local);
    if (t == static_cast<std::time_t>(-1)) return false;
    std::tm back{};
    if (localtime_s(&back, &t) != 0) return false;
    // Reject nonexistent local clock times (e.g. a DST jump).
    if (back.tm_year != static_cast<int>(date.wYear)-1900 ||
        back.tm_mon != static_cast<int>(date.wMonth)-1 || back.tm_mday != date.wDay ||
        back.tm_hour != time.wHour || back.tm_min != time.wMinute || back.tm_sec != time.wSecond)
        return false;
    out = std::chrono::system_clock::from_time_t(t);
    return true;
}

void CFServerDlg::OnBnClickedBtnStart() {
    BeginSchedule(false);
}

void CFServerDlg::BeginSchedule(bool autoLaunch) {
    if (running_ || scheduleWaiting_ || stopping_ || exiting_) return;

    CString sPort, sToken, sRoot;
    CStringW sFilter, filterError;
    GetDlgItem(IDC_EDIT_PORT)->GetWindowTextW(sPort);
    GetDlgItem(IDC_EDIT_TOKEN)->GetWindowTextW(sToken);
    GetDlgItem(IDC_EDIT_ROOT)->GetWindowTextW(sRoot);
    if (!BuildSelectedFilter(sFilter, filterError)) {
        if (!autoLaunch) MessageBox(filterError, L"File type filter", MB_ICONERROR);
        else UpdateStatus(L"Status: Invalid file extension filter");
        return;
    }
    std::string folderSpec;
    if (IsDlgButtonChecked(IDC_CHECK_FOLDER_FILTER) == BST_CHECKED) {
        CStringW folders;
        GetDlgItem(IDC_EDIT_FOLDER_FILTER)->GetWindowTextW(folders);
        folderSpec = fsyn::WideToUtf8(static_cast<LPCWSTR>(folders));
        fsyn::ExtensionFilter probe;
        if (folderSpec.empty() || !probe.SetFolderSpec(folderSpec)) {
            UpdateStatus(L"Status: Invalid folder filter");
            if (!autoLaunch) {
                MessageBox(L"Enter folder names separated by commas, for example Data, Images. Use names up to 255 characters "
                           L"without paths or wildcards (4096 UTF-8 bytes total).", L"Selected folders", MB_ICONERROR);
                GetDlgItem(IDC_EDIT_FOLDER_FILTER)->SetFocus();
            }
            return;
        }
    }
    std::string excluded[std::size(pathExclusionControls)];
    fsyn::ExtensionFilter exclusionProbe;
    for (size_t i = 0; i < std::size(pathExclusionControls); ++i) {
        const auto& control = pathExclusionControls[i];
        if (IsDlgButtonChecked(control.checkbox) != BST_CHECKED) continue;
        CStringW names;
        GetDlgItem(control.edit)->GetWindowTextW(names);
        excluded[i] = fsyn::WideToUtf8(names.GetString());
        if (excluded[i].empty() || !exclusionProbe.SetExclusionSpecs(excluded[0], excluded[1])) {
            UpdateStatus(L"Status: Invalid excluded folder or file names");
            if (!autoLaunch) {
                MessageBox(L"Enter exact names separated by commas. Use folder names or full file names "
                           L"including extensions. Paths and wildcards are unsupported.", control.title, MB_ICONERROR);
                GetDlgItem(control.edit)->SetFocus();
            }
            return;
        }
    }
    unsigned port = 0;
    if (!fsyn::ui_server_limits::Parse(sPort.GetString(), 1, 65535, port)) {
        UpdateStatus(L"Status: Port must be a whole number from 1 to 65535");
        if (!autoLaunch) GetDlgItem(IDC_EDIT_PORT)->SetFocus();
        return;
    }
    if (sRoot.IsEmpty() || sToken.IsEmpty()) {
        if (!autoLaunch) MessageBox(L"Please configure a valid port, token and root folder.", L"FileServer", MB_ICONERROR);
        else UpdateStatus(L"Status: Configure Server before starting");
        return;
    }
    // Read-only root inspection before launching the listener. The V8614
    // legacy-root guard was previously applied per handshake, making the
    // server appear online yet reject every client. Offer a separate EMPTY
    // sibling root, never a destructive or implicit in-place migration.
    std::string rootError;
    const auto rootState=fsyn::server_layout_binding::detail::InspectRoot(
        static_cast<LPCWSTR>(sRoot),rootError);
    if(rootState==fsyn::server_layout_binding::detail::RootState::Legacy) {
        if(autoLaunch) {
            UpdateStatus(L"Status: Legacy ServerRoot – choose a fresh folder and click Start");
            AppendLog("V8615 start prevented: "+rootError);
            return;
        }
        const auto suggested=fsyn::server_root_suggestion::FirstUnused(
            std::filesystem::path(static_cast<LPCWSTR>(sRoot)),
            [](const std::filesystem::path& candidate,bool& readable) {
                std::error_code ec;
                const bool exists=std::filesystem::exists(candidate,ec);
                readable=!ec;
                return exists;
            });
        if(suggested.empty()) {
            MessageBox(L"Existing ServerRoot cannot be adopted and no new safe folder name could be selected.",
                       L"ServerRoot configuration",MB_ICONERROR);
            UpdateStatus(L"Status: Invalid ServerRoot (legacy data)");
            return;
        }
        CStringW prompt;
        prompt.Format(L"The selected ServerRoot contains old or incompatible data.\n\n"
            L"Reason: %s\n\n"
            L"Would you like FileSync to use a separate NEW folder?\n\n%s\n\n"
            L"Old Data, WAL, SST and metadata will remain UNTOUCHED.\n"
            L"No old data will be visible in the new root until explicitly migrated.",
            fsyn::Utf8ToWide(rootError).c_str(),suggested.wstring().c_str());
        if(MessageBox(prompt,L"Safe ServerRoot recovery",MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2)!=IDYES) {
            UpdateStatus(L"Status: Old ServerRoot retained – choose a fresh folder");
            return;
        }
        // Root creation itself is performed by ServerEngine::Start() after
        // verifying that the parent exists and is not a reparse point.
        sRoot=suggested.wstring().c_str();
        GetDlgItem(IDC_EDIT_ROOT)->SetWindowTextW(sRoot);
        AppendLog("V8615 safe new root selected: "+fsyn::WideToUtf8(static_cast<LPCWSTR>(sRoot)));
    } else if(rootState==fsyn::server_layout_binding::detail::RootState::Invalid) {
        CStringW alert=L"Cannot start with this ServerRoot:\n";
        alert+=fsyn::Utf8ToWide(rootError).c_str();
        if(!autoLaunch)MessageBox(alert,L"ServerRoot configuration",MB_ICONERROR);
        UpdateStatus(L"Status: ServerRoot not accessible – check path and permissions");
        AppendLog("V8615 start prevented: "+rootError);
        return;
    }
    if(std::wstring(static_cast<LPCWSTR>(sRoot))!=loadedTreeRoot_) {
        LoadStoredHosts();
        RefreshClientList();
    }
    CStringW clientLimitText, transferLimitText;
    GetDlgItem(IDC_EDIT_MAX_CLIENTS)->GetWindowTextW(clientLimitText);
    GetDlgItem(IDC_EDIT_ACTIVE_TRANSFERS)->GetWindowTextW(transferLimitText);
    unsigned maxClients = 0, maxTransfers = 0;
    if (!fsyn::ui_server_limits::Parse(static_cast<LPCWSTR>(clientLimitText),
                                      fsyn::ui_server_limits::kMinClients,
                                      fsyn::ui_server_limits::kMaxClients, maxClients) ||
        !fsyn::ui_server_limits::Parse(static_cast<LPCWSTR>(transferLimitText),
                                      fsyn::ui_server_limits::kMinTransfers,
                                      fsyn::ui_server_limits::kMaxTransfers, maxTransfers)) {
        if (!autoLaunch) MessageBox(L"Max clients must be 1-4096 and Active files must be 1-64.",
                                    L"Invalid server limits", MB_ICONERROR);
        else UpdateStatus(L"Status: Invalid client/active-file limits in Server settings");
        return;
    }

    // The old recurring Window/Cycle scheduler is no longer selected from the UI.
    // When the engine is running, its internal gate must be open 24/7;
    // absolute start/stop is enforced by the UI timer around ServerEngine lifetime.
    fsyn::ServerEngine::Config cfg;
    // Also covers automatic recovery choosing a new ServerRoot: never carry
    // destructive approval from a different directory into a new data store.
    CheckRetentionRoot();
    cfg.autoDeleteAfter7Days = IsDlgButtonChecked(IDC_CHECK_RETENTION_7D)==BST_CHECKED;
    cfg.noResyncDeleted = IsDlgButtonChecked(IDC_CHECK_NO_RESYNC)==BST_CHECKED;
    cfg.verificationOptionsFromDialog = true;
    cfg.fastUnchangedEnabled = IsDlgButtonChecked(IDC_CHECK_FAST_UNCHANGED)==BST_CHECKED;
    cfg.comparisonLogEnabled = IsDlgButtonChecked(IDC_CHECK_COMPARE_LOG)==BST_CHECKED;
    cfg.port = static_cast<uint16_t>(port);
    cfg.token = CStringA(sToken);
    cfg.serverRootUtf16 = static_cast<LPCWSTR>(sRoot);
    cfg.skipLogFiles = IsDlgButtonChecked(IDC_CHECK_SKIP_LOG)==BST_CHECKED;
    cfg.extFilterSpec = fsyn::WideToUtf8(static_cast<LPCWSTR>(sFilter));
    cfg.folderFilterSpec = std::move(folderSpec);
    cfg.excludedFolders = std::move(excluded[0]);
    cfg.excludedFiles = std::move(excluded[1]);
    cfg.maxClients = maxClients;
    cfg.hostKeyPolicy = pausedHosts_;
    cfg.latestOnlyRelayPolicy = latestOnlyRelayPolicy_;
    cfg.maxActiveTransfers = maxTransfers;
    cfg.autoDisk=IsDlgButtonChecked(IDC_AUTO_DISK)==BST_CHECKED;
    if(cfg.autoDisk){
        CStringW ceiling;GetDlgItemText(IDC_MAX_MIB,ceiling);
        unsigned value=0;
        if(!ui_server_limits::Parse(ceiling.GetString(),2,150,value)){
            UpdateStatus(L"Status: Max network must be 2-150 MiB/s");
            if(!autoLaunch)GetDlgItem(IDC_MAX_MIB)->SetFocus();
            return;
        }
        cfg.adaptiveMaximumBytesPerSecond=value*disk::MiB;
    }
    cfg.limitsFromDialog = true; // GUI values win over legacy FILESYNC_MAX_CLIENTS / ACTIVE_TRANSFERS
    cfg.sched.mode = fsyn::SchedMode::Window;
    cfg.sched.windowStartMin = 0;
    cfg.sched.windowEndMin = 0;

    fsyn::AbsoluteScheduleWindow window{};
    const bool enableSchedule = scheduleCheckbox_.GetCheck() == BST_CHECKED;
    if (enableSchedule) {
        if (!ReadPickerDateTime(scheduleStartDate_, scheduleStartTime_, window.start) ||
            !ReadPickerDateTime(scheduleEndDate_, scheduleEndTime_, window.end) ||
            !window.IsValid()) {
            if (!autoLaunch) MessageBox(L"End date/time must be later than Start date/time.", L"Schedule error", MB_ICONERROR);
            else UpdateStatus(L"Status: Invalid schedule");
            return;
        }
        if (window.PhaseAt(std::chrono::system_clock::now()) == fsyn::AbsoluteSchedulePhase::Finished) {
            UpdateStatus(L"Status: Schedule expired - select new date/time");
            if (!autoLaunch) MessageBox(L"The selected end date/time is already past.", L"Schedule expired", MB_ICONWARNING);
            return;
        }
    }

    queuedEngineConfig_ = std::move(cfg);
    rootUtf16_ = static_cast<LPCWSTR>(sRoot);
    scheduledWindow_ = window;
    scheduleArmed_ = enableSchedule;
    scheduleWaiting_ = false;
    scheduleStoppedAtEnd_ = false;
    SaveSettings();

    if (enableSchedule && window.PhaseAt(std::chrono::system_clock::now()) == fsyn::AbsoluteSchedulePhase::Waiting) {
        scheduleWaiting_ = true;
        EnableConfig(false);
        UpdateStatus(L"Status: Scheduled (waiting for start time)");
        AppendLog("Schedule armed: waiting for start date and time");
        return;
    }
    if (!StartEngineNow()) {
        scheduleArmed_ = false;
        EnableConfig(true);
    }
}

bool CFServerDlg::StartEngineNow() {
    if (running_ || stopping_ || exiting_) return false;
    StartInventory();
    queuedEngineConfig_.inventory=inventory_;
    engine_ = std::make_unique<fsyn::ServerEngine>(queuedEngineConfig_, this);
    if (!engine_->Start()) {
        engine_.reset();
        inventory_.reset();
        UpdateStatus(L"Status: Start failed");
        AppendLog("Server failed to start; check port and server log");
        return false;
    }
    running_ = true;
    scheduleWaiting_ = false;
    progressInitialized_ = false;
    RefreshTransferProgress();
    EnableConfig(false);
    UpdateStatus(scheduleArmed_ ? L"Status: Running (scheduled)" : L"Status: Running");
    AppendLog("Server started.");
    return true;
}

void CFServerDlg::CheckSchedule() {
    if (!scheduleArmed_ || exiting_ || stopping_) return;
    const auto phase = scheduledWindow_.PhaseAt(std::chrono::system_clock::now());
    if (phase == fsyn::AbsoluteSchedulePhase::Finished) {
        if (scheduleWaiting_) {
            scheduleWaiting_ = false;
            scheduleArmed_ = false;
            EnableConfig(true);
            UpdateStatus(L"Status: Schedule finished without starting");
            AppendLog("Schedule expired before Server started.");
        } else if (running_) {
            RequestStop(true);
        }
        return;
    }
    if (scheduleWaiting_ && phase == fsyn::AbsoluteSchedulePhase::Running) {
        scheduleWaiting_ = false;
        if (!StartEngineNow()) {
            scheduleArmed_ = false;
            EnableConfig(true);
        }
    }
}

void CFServerDlg::OnBnClickedBtnStop() {
    RequestStop(false);
}

void CFServerDlg::RequestStop(bool scheduledFinish) {
    if (scheduleWaiting_) {
        scheduleWaiting_ = false;
        scheduleArmed_ = false;
        EnableConfig(true);
        UpdateStatus(L"Status: Schedule cancelled");
        AppendLog("Schedule cancelled.");
        return;
    }
    if (stopping_ || !running_) return;
    scheduleArmed_ = false; // no auto restart after Stop, whether manual or scheduled
    scheduleStoppedAtEnd_ = scheduledFinish;
    stopping_ = true;
    running_ = false;
    GetDlgItem(IDC_BTN_STOP)->EnableWindow(FALSE);
    UpdateStatus(scheduledFinish ? L"Status: Scheduled end (stopping...)" : L"Status: Stopping...");
    auto oldEngine = std::move(engine_);
    HWND hwnd = GetSafeHwnd();
    std::thread([engine = std::move(oldEngine), hwnd]() mutable {
        if (engine) { engine->Stop(); engine.reset(); }
        ::PostMessage(hwnd, WM_APP_STOP_COMPLETE, 0, 0);
    }).detach();
}

LRESULT CFServerDlg::OnAppStopComplete(WPARAM, LPARAM) {
    stopping_ = false;
    EnableConfig(true);
    UpdateStatus(scheduleStoppedAtEnd_ ? L"Status: Completed (scheduled end)" : L"Status: Stopped");
    AppendLog(scheduleStoppedAtEnd_ ? "Server stopped at scheduled end." : "Server stopped.");
    RefreshClientList(); // Retain the final authenticated counts for offline sources.
    SaveInventory();
    SaveSourceNotes(true);
    progressInitialized_ = false;
    RefreshTransferProgress();
    scheduleStoppedAtEnd_ = false;
    if (exiting_) {
        RemoveTrayIcon();
        CDialogEx::OnClose();
    }
    return 0;
}

void CFServerDlg::OnClose() {
    if (!exiting_) {
        ShowWindow(SW_HIDE);
        return;
    }
    if (running_ || scheduleWaiting_) OnBnClickedBtnStop();
    if (stopping_) return;
    RemoveTrayIcon();
    CDialogEx::OnClose();
}

void CFServerDlg::OnDestroy() {
    SaveSourceNotes(true);
    fsyn::win_instance::ServerGuard().DetachWindow(GetSafeHwnd());
    // A pending SMB probe may still be blocked by an offline host. Never let
    // its background thread access the dialog or post to a destroyed window.
    {
        std::lock_guard<std::mutex> guard(folderProbe_->mu);
        folderProbe_->alive = false;
        folderProbe_->window = nullptr;
    }
    KillTimer(kTreeTimerId);
    RemoveTrayIcon();
    listClients_.SetImageList(nullptr,LVSIL_SMALL);
    CDialogEx::OnDestroy();
}

void CFServerDlg::InstallTrayIcon() {
    if (trayInstalled_) return;
    trayIcon_ = {};
    trayIcon_.cbSize = sizeof(trayIcon_);
    trayIcon_.hWnd = GetSafeHwnd();
    trayIcon_.uID = 1;
    trayIcon_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    trayIcon_.uCallbackMessage = WM_TRAY_ICON;
    trayIcon_.hIcon = ::LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(trayIcon_.szTip, _countof(trayIcon_.szTip), L"FileServer V8.6.22 - FileSync");
    trayInstalled_ = Shell_NotifyIconW(NIM_ADD, &trayIcon_) != FALSE;
    if (trayInstalled_) {
        trayIcon_.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &trayIcon_);
    }
}

void CFServerDlg::RemoveTrayIcon() {
    if (trayInstalled_) {
        Shell_NotifyIconW(NIM_DELETE, &trayIcon_);
        trayInstalled_ = false;
    }
}

void CFServerDlg::ShowMainWindow() {
    ShowWindow(SW_SHOW);
    ShowWindow(SW_RESTORE);
    if (!IsZoomed()) FitWindowToWorkArea();
    SetForegroundWindow();
}

void CFServerDlg::ExitApplication() {
    if (exiting_) return;
    if(copyDialog_) {
        exitAfterCopyDialog_ = true;
        copyDialog_->RequestClose();
        return;
    }
    exiting_ = true;
    RemoveTrayIcon(); // no zombie-looking icon while the worker is stopping
    fsyn::win_instance::ArmExitWatchdog();
    OnClose();
}

LRESULT CFServerDlg::OnInstanceExit(WPARAM, LPARAM) {
    ExitApplication();
    return 0;
}

void CFServerDlg::ShowTrayMenu() {
    CMenu menu;
    if (!menu.CreatePopupMenu()) return;
    menu.AppendMenu(MF_STRING, TRAY_CMD_OPEN, L"Open " L"FileServer");
    menu.AppendMenu(MF_STRING, TRAY_CMD_TOGGLE,
        running_ ? L"Stop sync" : (scheduleWaiting_ ? L"Cancel scheduled start" : L"Start sync"));
    menu.AppendMenu(MF_SEPARATOR);
    menu.AppendMenu(MF_STRING, TRAY_CMD_EXIT, L"Exit");
    POINT pt{};
    ::GetCursorPos(&pt);
    SetForegroundWindow();
    UINT cmd = menu.TrackPopupMenu(TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                                   pt.x, pt.y, this);
    if (cmd == TRAY_CMD_OPEN) ShowMainWindow();
    else if (cmd == TRAY_CMD_TOGGLE) {
        if (running_ || scheduleWaiting_) OnBnClickedBtnStop();
        else OnBnClickedBtnStart();
    } else if (cmd == TRAY_CMD_EXIT) ExitApplication();
}

LRESULT CFServerDlg::OnTrayIcon(WPARAM, LPARAM lp) {
    // NOTIFYICON_VERSION_4 delivers the mouse event in LOWORD(lParam).
    const UINT eventCode = LOWORD(static_cast<DWORD_PTR>(lp));
    if (eventCode == WM_LBUTTONDBLCLK || eventCode == NIN_SELECT || eventCode == NIN_KEYSELECT)
        ShowMainWindow();
    else if (eventCode == WM_RBUTTONUP || eventCode == WM_CONTEXTMENU)
        ShowTrayMenu();
    return 0;
}

LRESULT CFServerDlg::OnTrayStartup(WPARAM, LPARAM) {
    // Hide the window and start synchronization using saved settings.
    if (trayInstalled_ && !fsyn::win_instance::ServerGuard().WasReplacement())
        ShowWindow(SW_HIDE);
    BeginSchedule(true);
    if (fsyn::win_instance::ServerGuard().WasReplacement()) ShowMainWindow();
    return 0;
}

LRESULT CFServerDlg::OnTaskbarCreated(WPARAM, LPARAM) {
    // Windows Explorer can restart; recreate our icon in the new tray.
    trayInstalled_ = false;
    InstallTrayIcon();
    return 0;
}

void CFServerDlg::AppendLog(const std::string& line) {
    listLog_.Append(line);
}

void CFServerDlg::UpdateStatus(const CString& s) {
    SetDlgItemText(IDC_STATIC_STATUS, s);
}

// ---------- IUiCallbacks (worker thread) ----------
void CFServerDlg::OnLog(LogLevel, const std::string& line) {
    std::lock_guard<std::mutex> g(logQueueMu_);
    if (logQueue_.size() >= 10000) logQueue_.pop_front();
    logQueue_.push_back(line);
}
void CFServerDlg::OnClientListChanged() {
    clientListDirty_.store(true, std::memory_order_relaxed);
}
void CFServerDlg::OnClientDisconnected(const fsyn::ClientDisconnectInfo& disconnected) {
    std::lock_guard<std::mutex> lock(clientDisconnectMu_);
    if (clientDisconnects_.size() < 4096) clientDisconnects_.push_back(disconnected);
}
void CFServerDlg::OnSourceNote(const fsyn::SourceNote& note) {
    if (!source_notes::Valid(note)) return;
    std::lock_guard<std::mutex> lock(clientDisconnectMu_);
    if (pendingSourceNotes_.size() >= source_notes::MaxSources) pendingSourceNotes_.pop_front();
    pendingSourceNotes_.push_back(note);
    clientListDirty_.store(true, std::memory_order_relaxed);
}
void CFServerDlg::OnTreeUpdate(const std::string& relPath) {
    // Worker threads enqueue paths; never flood the MFC message queue.
    std::lock_guard<std::mutex> g(treeQueueMu_);
    if (treeQueue_.size() < 20000) treeQueue_.push_back(relPath);
    // Timer on the UI thread drains a bounded batch every 250 ms.
}

void CFServerDlg::OnTimer(UINT_PTR nIDEvent) {
    if (nIDEvent == kTreeTimerId) {
        CheckSchedule();
        // Poll periodically because a session can end without an explicit
        // OnClientListChanged callback. The timer already serves UI batching.
        const ULONGLONG nowMs = ::GetTickCount64();
        if(running_&&engine_&&nowMs-diskPollMs_>=1000){
            diskPollMs_=nowMs;ShowDisk(engine_->DiskStatus());
        }
        if (clientListDirty_.exchange(false, std::memory_order_relaxed) ||
            nowMs - clientLastPollMs_ >= 1000) {
            clientLastPollMs_ = nowMs;
            RefreshClientList();
        } else RefreshTransferProgress();
        std::deque<std::string> logs;
        {
            std::lock_guard<std::mutex> g(logQueueMu_);
            for (size_t i = 0; i < 100 && !logQueue_.empty(); ++i) {
                logs.push_back(std::move(logQueue_.front()));
                logQueue_.pop_front();
            }
        }
        listLog_.Append(logs);
        if(retentionTreeDirty_.exchange(false)) {
            // Lazy rebuild from disk avoids retaining thousands of stale file
            // nodes; discard obsolete queued file notifications. New ones
            // arrive normally after this bounded queue reset.
            {std::lock_guard<std::mutex> g(treeQueueMu_);treeQueue_.clear();}
            RebuildTree();
        }
        std::deque<std::string> batch;
        {
            std::lock_guard<std::mutex> g(treeQueueMu_);
            for (size_t i = 0; i < 200 && !treeQueue_.empty(); ++i) {
                batch.push_back(std::move(treeQueue_.front()));
                treeQueue_.pop_front();
            }
        }
        if (!batch.empty()) {
            treeFiles_.SetRedraw(FALSE);
            for (const auto& path : batch) AddTreePath(path);
            treeFiles_.SetRedraw(TRUE);
            treeFiles_.Invalidate(FALSE);
        }
        return;
    }
    CDialogEx::OnTimer(nIDEvent);
}

void CFServerDlg::RefreshTransferProgress() {
    const fsyn::TransferProgress current = engine_
        ? engine_->GetProgress() : fsyn::TransferProgress{};
    const auto& c=hostCounts_;
    CStringW headline;
    if(c.overflow)headline=L"Processed: counts out of range";
    else if(c.loading)headline.Format(L"Processed: %s / %s+ files  |  Recounting %llu client folder(s)",
        Utf8ToWide(host_report::Number(c.copied)).c_str(),Utf8ToWide(host_report::Number(c.total)).c_str(),
        static_cast<unsigned long long>(c.loading));
    else if(c.unknownOffline)headline.Format(L"Processed: %s / %s%s files  |  OFF folders awaiting counts: %llu",
        Utf8ToWide(host_report::Number(c.copied)).c_str(),Utf8ToWide(host_report::Number(c.total)).c_str(),
        c.incomplete?L"+":L"",static_cast<unsigned long long>(c.unknownOffline));
    else if(c.incomplete)headline.Format(L"Processed: %s / %s+ files  |  Partial counts, includes verified OFF files",
        Utf8ToWide(host_report::Number(c.copied)).c_str(),Utf8ToWide(host_report::Number(c.total)).c_str());
    else headline.Format(L"Processed: %s / %s unique files (%u%%)  |  Includes verified OFF files",
        Utf8ToWide(host_report::Number(c.copied)).c_str(),
        Utf8ToWide(host_report::Number(c.total)).c_str(),c.Scale(100));
    // Keep the measured fraction during a live edit, without showing a
    // completed bar while the inventory or any legacy OFF row is unknown.
    const int position=static_cast<int>((std::min)(c.Scale(1000),c.incomplete||c.unknownOffline?999u:1000u));
    if(lastHeadline_!=headline||progressFiles_.GetPos()!=position){
        lastHeadline_=headline;
        progressFiles_.SetPos(position);
        SetDlgItemText(IDC_STATIC_PROGRESS,headline);
    }
    // Existing UI samples only. This never changes a count, job or transfer.
    surface_.Busy(running_ && (current.active || current.pending || c.loading));
    const auto eta=estimate_.Update(::GetTickCount64(),running_ && !c.loading && !c.overflow,current);
    CStringW estimate=L"ETA   --";
    if(eta) estimate.Format(L"ETA   ~%02u:%02u:%02u",eta/3600,(eta/60)%60,eta%60);
    if(shownEstimate_!=estimate){
        shownEstimate_=estimate;
        SetDlgItemText(IDC_LIVE_ETA,estimate);
    }
    if (progressInitialized_ && current == lastProgress_) return;
    progressInitialized_ = true;
    lastProgress_ = current;
    CStringW breakdown;
    breakdown.Format(L"Live ops | Updated: %llu  Unchanged: %llu  Skipped: %llu  Active: %llu  Pending: %llu  Failed: %llu",
        static_cast<unsigned long long>(current.updated),
        static_cast<unsigned long long>(current.unchanged),
        static_cast<unsigned long long>(current.skipped),
        static_cast<unsigned long long>(current.active),
        static_cast<unsigned long long>(current.pending),
        static_cast<unsigned long long>(current.failed));
    SetDlgItemText(IDC_STATIC_PROGRESS_DETAIL, breakdown);
}

bool CFServerDlg::PersistHostAdminLists() {
    const BOOL wrotePause=AfxGetApp()->WriteProfileString(L"Server",L"PausedHostKeysV1",
        fsyn::Utf8ToWide(pausedHosts_->Serialize()).c_str());
    const BOOL wroteHidden=AfxGetApp()->WriteProfileString(L"Server",L"HiddenHostHistoryV1",
        fsyn::Utf8ToWide(hiddenHistory_->Serialize()).c_str());
    return wrotePause && wroteHidden;
}

void CFServerDlg::UpdateDashboardCounts() {
    size_t online=0,offline=0,paused=0,warning=0,critical=0,stale=0;
    const auto now=client_health::NowMs();
    for(const auto& e:clientPresence_.Entries()) {
        using client_health::Level;
        switch(e.health.Status(e.online,now)){
            case Level::Warning:++warning;break;
            case Level::Critical:++critical;break;
            case Level::Stale:++stale;break;
            default:break;
        }
        if(pausedHosts_->IsPaused(e.hostKey)) ++paused;
        else if(e.online) ++online;
        else ++offline;
    }
    CStringW title;
    title.Format(L"%llu online  /  %llu offline  /  %llu paused",
        static_cast<unsigned long long>(online),
        static_cast<unsigned long long>(offline),
        static_cast<unsigned long long>(paused));
    SetDlgItemText(IDC_STATIC_CLIENTS_HEADER,title);
    const auto sync=clientPresence_.CountSync([&](const std::string& key){return pausedHosts_->IsPaused(key);});
    title.Format(L"Hosts: %llu | Done: %llu | Not done: %llu (Syncing %llu / Error %llu / Pause %llu / Off %llu) | Health: W %llu / C %llu / Stale %llu",
        static_cast<unsigned long long>(sync.Total()),static_cast<unsigned long long>(sync.done),
        static_cast<unsigned long long>(sync.NotDone()),static_cast<unsigned long long>(sync.syncing),
        static_cast<unsigned long long>(sync.error),static_cast<unsigned long long>(sync.paused),
        static_cast<unsigned long long>(sync.offline),
        static_cast<unsigned long long>(warning),static_cast<unsigned long long>(critical),static_cast<unsigned long long>(stale));
    SetDlgItemText(IDC_STATIC_HOST_SYNC_COUNTS,title);
    title.Format(treeOverflow_ ? L"Synced folders | %llu IPs | Preview limited" :
                 L"Synced folders | %llu IPs",
        static_cast<unsigned long long>(syncedIPs_.size()));
    SetDlgItemText(IDC_STATIC_TREE_HEADER,title);
}

void CFServerDlg::UpdateHostActionButtons() {
    const int row=listClients_.GetNextItem(-1,LVNI_SELECTED);
    const auto& entries=clientPresence_.Entries();
    const bool valid=row>=0 && static_cast<size_t>(row)<entries.size() &&
        !source_notes::Diagnostic(entries[static_cast<size_t>(row)].hostKey);
    const bool paused=valid && pausedHosts_->IsPaused(entries[static_cast<size_t>(row)].hostKey);
    GetDlgItem(IDC_BTN_HOST_PAUSE)->EnableWindow(valid);
    SetDlgItemText(IDC_BTN_HOST_PAUSE, paused?L"Resume":L"Pause");
    // Delete only historical/offline and unpaused rows; never delete data.
    GetDlgItem(IDC_BTN_HOST_DELETE)->EnableWindow(valid && !paused &&
        !entries[static_cast<size_t>(row)].online);
}

void CFServerDlg::UpdateClientExportControls() {
    const auto count = displayedClientKeys_.size();
    const auto selected = checkedClientKeys_.size();
    const auto state = selected == 0 ? BST_UNCHECKED : selected == count ? BST_CHECKED : BST_INDETERMINATE;
    CheckDlgButton(IDC_CHECK_CLIENTS_ALL, state);
    GetDlgItem(IDC_CHECK_CLIENTS_ALL)->EnableWindow(count != 0);
    CStringW label;
    label.Format(L"&EXPORT (%zu)",selected?selected:count);
    SetDlgItemText(IDC_BTN_CLIENTS_EXPORT,label);
    GetDlgItem(IDC_BTN_CLIENTS_EXPORT)->EnableWindow(count != 0);
    listClients_.Invalidate(FALSE);
}

void CFServerDlg::OnToggleAllClientExports() {
    const bool select = checkedClientKeys_.size() != displayedClientKeys_.size();
    checkedClientKeys_.clear();
    if (select) checkedClientKeys_.insert(displayedClientKeys_.begin(), displayedClientKeys_.end());
    clientRowsUpdating_ = true; // Suppress per-row notifications from this batch.
    for (int row = 0; row < listClients_.GetItemCount(); ++row)
        listClients_.SetCheck(row, select);
    clientRowsUpdating_ = false;
    UpdateClientExportControls();
}

void CFServerDlg::OnRepeatIp() {
    RefreshClientList();
}

void CFServerDlg::OnClientGroupClick(NMHDR* hdr,LRESULT* result){
    *result=0;
    const auto* click=reinterpret_cast<const NMITEMACTIVATE*>(hdr);
    if(clientRowsUpdating_||click->iSubItem!=kIpColumn||click->iItem<0||
       static_cast<size_t>(click->iItem)>=hostRows_.size())return;
    const size_t start=hostRows_[click->iItem].groupStart;
    size_t end=start;
    bool select=false;
    while(end<hostRows_.size()&&hostRows_[end].groupStart==start){
        if(!checkedClientKeys_.count(displayedClientKeys_[end]))select=true;
        ++end;
    }
    clientRowsUpdating_=true;
    for(size_t i=start;i<end;++i){
        if(select)checkedClientKeys_.insert(displayedClientKeys_[i]);
        else checkedClientKeys_.erase(displayedClientKeys_[i]);
        listClients_.SetCheck(static_cast<int>(i),select);
    }
    clientRowsUpdating_=false;
    UpdateClientExportControls();
}

void CFServerDlg::StartInventory() {
    inventory_=std::make_shared<inventory::Coordinator>(loadedTreeRoot_,queuedEngineConfig_.autoDeleteAfter7Days);
    inventorySection_=fsyn::ui_host_root_scope::ProfileSection(loadedTreeRoot_)+L"_ServerInventoryV1";
    auto* app=AfxGetApp();
    const auto section=inventorySection_.c_str();
    const CStringW last=app->GetProfileString(section,L"Session",L"");
    // A clean generation is published last, after all per-source records.
    // A killed process, incomplete save or torn value forces a fresh scan.
    const bool marked=app->WriteProfileString(section,L"Session",L"RUNNING")!=FALSE;
    const bool dirty=!marked||last==L"RUNNING";
    if(!marked)AppendLog("WARN: cannot mark inventory session; cache reuse disabled");
    for(const auto& e:clientPresence_.Entries()){
        if(e.online||source_notes::Diagnostic(e.hostKey))continue;
        std::string saved;
        if(dirty)saved="RECOUNT";
        else if(!last.IsEmpty()){
            auto line=app->GetProfileString(section,Utf8ToWide(e.hostKey).c_str(),L"");
            const auto prefix=last+L" ";
            if(line.Left(prefix.GetLength())==prefix)saved=WideToUtf8(line.Mid(prefix.GetLength()).GetString());
        }
        inventory_->Register(e.hostKey,e.watchRoot,e.files.known,saved);
    }
}
void CFServerDlg::SaveInventory() {
    if(!inventory_)return;
    auto* app=AfxGetApp();
    const auto section=inventorySection_.c_str();
    const auto token=std::to_wstring(retention::Now());
    bool success=true;
    for(const auto& e:clientPresence_.Entries()){
        if(e.online||source_notes::Diagnostic(e.hostKey))continue;
        auto v=inventory_->Get(e.hostKey);
        if(!v.replacing&&v.cache.empty())continue;
        auto record=token+L" "+(v.cache.empty()?std::wstring(L"RECOUNT"):Utf8ToWide(v.cache));
        if(!app->WriteProfileString(section,Utf8ToWide(e.hostKey).c_str(),record.c_str()))success=false;
    }
    if(!success||!app->WriteProfileString(section,L"Session",token.c_str()))
        AppendLog("WARN: incomplete inventory cache; recheck at next start");
}
void CFServerDlg::OnRebuildProcessed(){
    if(!running_||!inventory_)return;
    RefreshClientList();
    size_t count=0;
    for(const auto& e:clientPresence_.Entries()){
        if(e.online||source_notes::Diagnostic(e.hostKey))continue;
        if(!checkedClientKeys_.empty()&&!checkedClientKeys_.count(ClientPresence::Identity(e)))continue;
        inventory_->Register(e.hostKey,e.watchRoot,e.files.known,{},true);
        ++count;
    }
    AppendLog(count?"Rebuild Processed: OFF folders requested="+std::to_string(count):
        "Rebuild Processed: no OFF folders in selection");
    RefreshClientList();
}

void CFServerDlg::OnExportClients() {
    if(clientRowsUpdating_ || hostRows_.empty())return;
    // Both dialogs pump messages. Do not read a new row number or live value afterwards.
    try{
        auto rows=hostRows_;
        std::vector<bool> selected;
        size_t count=0;
        for(const auto& key:displayedClientKeys_){
            bool checked=checkedClientKeys_.count(key)!=0;
            selected.push_back(checked);
            count+=checked;
        }
        if(count&&count!=rows.size()){
            CMenu scope;scope.CreatePopupMenu();
            CStringW title;
            title.Format(L"Selected folders (%zu)",count);
            scope.AppendMenu(MF_STRING,1,title);
            title.Format(L"All folders (%zu)",rows.size());
            scope.AppendMenu(MF_STRING,2,title);
            scope.SetDefaultItem(1);
            CRect r;GetDlgItem(IDC_BTN_CLIENTS_EXPORT)->GetWindowRect(r);
            const auto choice=scope.TrackPopupMenu(TPM_RETURNCMD|TPM_NONOTIFY|TPM_RIGHTALIGN,
                r.right,r.bottom,this);
            if(!choice)return;
            if(choice==1){
                std::vector<host_report::Row> subset;
                for(size_t i=0;i<rows.size();++i)if(selected[i])subset.push_back(std::move(rows[i]));
                rows.swap(subset);
            }
        }
        CFileDialog save(FALSE,L"xlsx",L"FileSync-Clients",
            OFN_OVERWRITEPROMPT|OFN_PATHMUSTEXIST|OFN_NOCHANGEDIR,
            L"Excel Workbook (*.xlsx)|*.xlsx|CSV UTF-8 (*.csv)|*.csv||",this);
        if(save.DoModal()!=IDOK)return;
        auto ext=save.GetFileExt();
        if(ext.CompareNoCase(L"xlsx")!=0&&ext.CompareNoCase(L"csv")!=0){
            MessageBox(L"Choose an .xlsx or .csv filename.",L"Export",MB_ICONWARNING);return;
        }
        CWaitCursor wait;
        auto bytes=ext.CompareNoCase(L"csv")==0?host_report::Csv(rows):host_report::Xlsx(rows);
        const DWORD error=SaveClientReport(save.GetPathName().GetString(),bytes);
        if(error){
            CStringW msg;msg.Format(L"Cannot save report. Windows error %lu.",error);
            MessageBox(msg,L"Export",MB_ICONERROR);
        }
    }catch(const std::exception&){
        MessageBox(L"Cannot create report. Check field lengths and available memory.",L"Export",MB_ICONERROR);
    }
}

void CFServerDlg::OnBnClickedExeCopy() {
    if(exiting_ || copyDialog_) return;
    RefreshClientList();
    const int selectedRow = listClients_.GetNextItem(-1, LVNI_SELECTED);
    const auto& entries = clientPresence_.Entries();
    std::vector<fsyn::exe_copy::Target> targets;
    targets.reserve(entries.size());
    size_t initialSelection = static_cast<size_t>(-1);
    std::unordered_map<std::string, size_t> pcRows;
    for (size_t i = 0; i < entries.size(); ++i) {
        const auto& entry = entries[i];
        if (source_notes::Diagnostic(entry.hostKey) || !fsyn::ui_path::IsIpv4(entry.ip)) continue;
        const auto [row, inserted] = pcRows.emplace(entry.ip, targets.size());
        if (inserted) targets.push_back(fsyn::exe_copy::MakeTarget(entry.ip, entry.online));
        else targets[row->second].online = targets[row->second].online || entry.online;
        if (selectedRow >= 0 && i == static_cast<size_t>(selectedRow)) initialSelection = row->second;
    }
    if (targets.empty()) {
        MessageBox(L"No Client PC addresses are available.", L"Copy Client EXE", MB_OK | MB_ICONINFORMATION);
        return;
    }
    SimpleExeCopyDialog::LiveSnapshot liveSnapshot = [this] {
        return engine_ ? engine_->ClientListDetails() : std::vector<fsyn::ClientConnectionInfo>{};
    };
    {
        SimpleExeCopyDialog dialog(std::move(targets), std::move(liveSnapshot), initialSelection, this);
        struct ModalLifetime {
            SimpleExeCopyDialog** slot;
            ~ModalLifetime() { *slot = nullptr; }
        } lifetime{&copyDialog_};
        copyDialog_ = &dialog;
        try {
            dialog.DoModal();
        } catch(CException* error) {
            if(error) error->Delete();
            AppendLog("Client EXE Copy dialog could not finish. Check the Client before retrying.");
        } catch(...) {
            AppendLog("Client EXE Copy dialog failed. Check the Client and backup before retrying.");
        }
    }
    // An explicit tray/instance Exit is deferred until the modal worker has
    // finished its current transaction and joined. The normal exit path then
    // retains all existing Server cleanup behavior.
    if(exitAfterCopyDialog_) {
        exitAfterCopyDialog_ = false;
        ExitApplication();
    }
}

BOOL HostListControl::OnNotify(WPARAM w,LPARAM l,LRESULT* result){
    auto* h=reinterpret_cast<NMHDR*>(l);
    if(h&&h->code==NM_CUSTOMDRAW&&h->hwndFrom==ListView_GetHeader(m_hWnd)){
        auto& d=*reinterpret_cast<NMCUSTOMDRAW*>(l);
        if(d.dwDrawStage==CDDS_PREPAINT){
            *result=CDRF_NOTIFYITEMDRAW;return TRUE;
        }
        if(d.dwDrawStage==CDDS_ITEMPREPAINT&&d.dwItemSpec<16){
            HIGHCONTRASTW hc{sizeof(hc)};
            const bool contrast=SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(hc),&hc,0)
                &&(hc.dwFlags&HCF_HIGHCONTRASTON);
            auto* dc=CDC::FromHandle(d.hdc);
            const auto saved=dc->SaveDC();
            CRect r(d.rc);
            dc->FillSolidRect(r,contrast?GetSysColor(COLOR_BTNFACE):RGB(229,238,248));
            dc->FillSolidRect(r.right-1,r.top,1,r.Height(),contrast?GetSysColor(COLOR_3DSHADOW):fsyn::fluent::edge);
            dc->SetBkMode(TRANSPARENT);
            dc->SetTextColor(contrast?GetSysColor(COLOR_BTNTEXT):RGB(33,69,102));
            if(auto* f=GetHeaderCtrl()->GetFont())dc->SelectObject(f);
            const auto text=Utf8ToWide(host_report::Headers[(d.dwItemSpec+1)%16]);
            const bool ip=d.dwItemSpec==kIpColumn;
            r.DeflateRect(ip?4:3,0);
            dc->DrawText(text.c_str(),r,(ip?DT_LEFT:DT_CENTER)|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS|DT_NOPREFIX);
            dc->RestoreDC(saved);
            *result=CDRF_SKIPDEFAULT;return TRUE;
        }
    }
    return CListCtrl::OnNotify(w,l,result);
}

void CFServerDlg::OnClientHealthDraw(NMHDR* pNMHDR,LRESULT* pResult){
    auto* draw=reinterpret_cast<NMLVCUSTOMDRAW*>(pNMHDR);
    *pResult=CDRF_DODEFAULT;
    switch(draw->nmcd.dwDrawStage){
    case CDDS_PREPAINT:
        *pResult=CDRF_NOTIFYITEMDRAW|CDRF_NOTIFYPOSTPAINT;return;
    case CDDS_POSTPAINT:
        if(!appearance_.HighContrast())fsyn::fluent::DrawReportGrid(draw->nmcd.hdr.hwndFrom,draw->nmcd.hdc);
        return;
    case CDDS_ITEMPREPAINT:*pResult=CDRF_NOTIFYSUBITEMDRAW;return;
    case CDDS_ITEMPREPAINT|CDDS_SUBITEM:break;
    default:return;
    }
    const auto row=static_cast<size_t>(draw->nmcd.dwItemSpec);
    const auto& entries=clientPresence_.Entries();
    if(row>=entries.size()||row>=hostRows_.size()||row>=displayedClientKeys_.size())return;
    const auto& data=hostRows_[row];
    const bool contrast=appearance_.HighContrast();
    const COLORREF band=contrast?GetSysColor(COLOR_WINDOW):((row&1)?fsyn::fluent::stripe:fsyn::fluent::paper);
    const auto index=static_cast<int>(row);
    if(draw->iSubItem==kIpColumn){
        CRect rect;
        if(!listClients_.GetSubItemRect(index,kIpColumn,LVIR_BOUNDS,rect))return;
        *pResult=CDRF_SKIPDEFAULT;
        CDC* dc=CDC::FromHandle(draw->nmcd.hdc);
        dc->FillSolidRect(rect,band);
        if(data.groupStart!=row)return;
        size_t checked=0,end=row;
        while(end<hostRows_.size()&&hostRows_[end].groupStart==row){
            checked+=checkedClientKeys_.count(displayedClientKeys_[end++]);
        }
        const auto saved=dc->SaveDC();
        if(clientBold_.GetSafeHandle())dc->SelectObject(&clientBold_);
        const auto label=Utf8ToWide(data.cells[0]);
        dc->IntersectClipRect(rect);
        int side=(std::max)(10,(std::min)(GetSystemMetrics(SM_CXMENUCHECK),rect.Height()-2));
        const int x=rect.left+4,y=rect.CenterPoint().y-side/2;
        CRect box(x,y,x+side,y+side);
        dc->DrawFrameControl(box,DFC_BUTTON,checked&&checked!=end-row?DFCS_BUTTON3STATE|DFCS_CHECKED:
            DFCS_BUTTONCHECK|(checked?DFCS_CHECKED:0));
        dc->SetBkMode(TRANSPARENT);
        dc->SetTextColor(contrast?GetSysColor(COLOR_WINDOWTEXT):RGB(23,79,135));
        rect.left=box.right+5;
        if(rect.left<rect.right)dc->DrawText(label.c_str(),&rect,DT_SINGLELINE|DT_LEFT|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
        dc->RestoreDC(saved);
        return;
    }
    if(contrast || (listClients_.GetItemState(index,LVIS_SELECTED)&LVIS_SELECTED))return;
    draw->clrTextBk=band;
    draw->clrText=GetSysColor(COLOR_WINDOWTEXT);
    if(draw->iSubItem==2){
        CRect box;
        if(!listClients_.GetSubItemRect(index,2,LVIR_BOUNDS,box) || box.Width()<27)return;
        // Keep the ListView's native text for accessibility, selection and
        // high contrast. Render a compact status pill on unselected rows.
        COLORREF color=RGB(70,89,111);
        const wchar_t* symbol=L"●";
        switch(data.state){
        case HostRowState::Syncing: color=RGB(0,99,184);symbol=L"↻";break;
        case HostRowState::Done:    color=RGB(0,115,76);symbol=L"✓";break;
        case HostRowState::Error:   color=RGB(182,32,47);symbol=L"✕";break;
        case HostRowState::Paused:  color=RGB(153,77,0);symbol=L"Ⅱ";break;
        default:break;
        }
        auto* dc=CDC::FromHandle(draw->nmcd.hdc);
        const auto saved=dc->SaveDC();
        dc->IntersectClipRect(box);
        dc->FillSolidRect(box,band);
        dc->SelectObject(listClients_.GetFont());
        CStringW label(symbol);
        label+=L"  ";
        label+=Utf8ToWide(data.cells[3]).c_str();
        const int width=(std::min)(box.Width()-4,int(dc->GetTextExtent(label).cx)+22);
        CRect pill(box.CenterPoint().x-width/2,box.top+2,box.CenterPoint().x+(width+1)/2,box.bottom-2);
        {
            namespace gp=Gdiplus;
            gp::Graphics graphics(dc->GetSafeHdc());
            graphics.SetSmoothingMode(gp::SmoothingModeAntiAlias);
            gp::GraphicsPath path;
            fsyn::fluent::Round(path,float(pill.left),float(pill.top),float(pill.Width()),float(pill.Height()),12.f);
            gp::SolidBrush fill(fsyn::fluent::Color(fsyn::fluent::Mix(fsyn::fluent::paper,color,10)));
            graphics.FillPath(&fill,&path);
        }
        dc->SetBkMode(TRANSPARENT);
        dc->SetTextColor(color);
        pill.DeflateRect(4,0);
        dc->DrawText(label,&pill,DT_VCENTER|DT_SINGLELINE|DT_CENTER|DT_END_ELLIPSIS|DT_NOPREFIX);
        dc->RestoreDC(saved);
        *pResult=CDRF_SKIPDEFAULT;
        return;
    }
    if(draw->iSubItem!=kHealthColumn)return;
    const auto& e=entries[row];
    using client_health::Level;
    const auto level=e.health.Status(e.online,client_health::NowMs());
    switch(level){
        case Level::Critical:draw->clrText=RGB(140,16,16);draw->clrTextBk=RGB(255,220,220);break;
        case Level::Warning:case Level::Stale:draw->clrText=RGB(111,70,0);draw->clrTextBk=RGB(255,236,160);break;
        case Level::Ok:draw->clrText=RGB(0,86,38);draw->clrTextBk=RGB(222,244,224);break;
        default:return;
    }
}

void CFServerDlg::LoadSourceNotes() {
    sourceNotes_={};
    notesDirty_=notesSaveWarning_=false;
    notesLastSave_=0;
    if (loadedTreeRoot_.empty()) return;
    BYTE* raw=nullptr;
    UINT bytes=0;
    const auto section=fsyn::ui_host_root_scope::ProfileSection(loadedTreeRoot_);
    if (!AfxGetApp()->GetProfileBinary(section.c_str(),L"DiagnosticNotesV1",&raw,&bytes)) return;
    std::unique_ptr<BYTE[]> data(raw);
    if (!raw || !sourceNotes_.Load({reinterpret_cast<const char*>(raw),bytes}))
        AppendLog("WARN: ignored unreadable Client NOTE history for this storage root");
}
void CFServerDlg::SaveSourceNotes(bool force) {
    if (!notesDirty_ || loadedTreeRoot_.empty()) return;
    const auto now=GetTickCount64();
    if (!force && now-notesLastSave_<2000) return;
    notesLastSave_=now;
    bool truncated=false;
    auto data=sourceNotes_.Save(truncated);
    const auto section=fsyn::ui_host_root_scope::ProfileSection(loadedTreeRoot_);
    if (!AfxGetApp()->WriteProfileBinary(section.c_str(),L"DiagnosticNotesV1",
            reinterpret_cast<BYTE*>(data.data()),static_cast<UINT>(data.size()))) {
        if (!notesSaveWarning_) AppendLog("WARN: failed to save Client NOTE history. Check Registry permissions.");
        notesSaveWarning_=true;
        return;
    }
    if (truncated && !notesSaveWarning_) AppendLog("WARN: bounded Client NOTE history reached its storage limit");
    notesSaveWarning_=truncated;
    notesDirty_=false;
}

void CFServerDlg::ReconcileSourceNotes() {
    std::deque<SourceNote> incoming;
    {
        std::lock_guard<std::mutex> lock(clientDisconnectMu_);
        incoming.swap(pendingSourceNotes_);
    }
    for (const auto& n:incoming) {
        if (!n.hostKey.empty() && hiddenHistory_->IsPaused(n.hostKey)) continue;
        if (sourceNotes_.Accept(n)) notesDirty_=true;
    }
    SaveSourceNotes(false);
    // Only an independently established session or durable binding is allowed
    // to supply a real row. Temporary diagnostics cannot drive actions or trees.
    std::unordered_set<std::string> trusted;
    std::vector<std::pair<std::string,std::string>> remove;
    for (const auto& entry:clientPresence_.Entries()) {
        if (!source_notes::Diagnostic(entry.hostKey))
            trusted.insert(HostKeyPolicy::CanonicalKey(entry.hostKey));
    }
    for (const auto& entry:clientPresence_.Entries()) {
        if (!source_notes::Diagnostic(entry.hostKey)) continue;
        const auto* h=sourceNotes_.Find(entry.hostKey);
        if (!h || h->front().resolved || h->front().Advisory() || trusted.count(entry.hostKey.substr(1)) ||
            h->front().note.watchRoot!=entry.watchRoot ||
            hiddenHistory_->IsPaused(h->front().note.hostKey))
            remove.emplace_back(entry.hostKey,entry.ip);
    }
    for (const auto& row:remove) clientPresence_.Forget(row.first,row.second);
    for (const auto& pair:sourceNotes_.Rows()) {
        const auto& r=pair.second.front();
        if (r.resolved || r.Advisory() || trusted.count(pair.first) || hiddenHistory_->IsPaused(r.note.hostKey)) continue;
        clientPresence_.RememberOffline("!"+pair.first,r.note.ip,r.note.watchRoot);
    }
}

CStringW CFServerDlg::NoteLabel(const ClientPresence::Entry& entry) const {
    if(!entry.relocatedRoot.empty())return moves::AtRegistration(entry.watchRoot,entry.relocatedRoot)
        ?L"Đã trở về thư mục gốc":L"Đường dẫn đã bị thay đổi";
    if(pausedHosts_->IsPaused(entry.hostKey))return L"Paused by operator";
    const auto* history=sourceNotes_.Find(entry.hostKey);
    if(history){
        const auto& r=history->front();
        if(!r.resolved&&!r.Advisory()){
            auto reason=source_notes::Label(r.note);
            if(reason=="Client diagnostic")reason=r.note.code;
            if(r.note.error)reason+=" ("+std::to_string(r.note.error)+")";
            return Utf8ToWide(reason).c_str();
        }
        if(entry.online&&r.Advisory())return L"Path change reported";
    }
    if(!entry.online)return entry.files.partial?L"Inventory incomplete":L"No disconnect reason";
    if(entry.syncState==HostSyncState::Error)return L"File transfer failed";
    if(!history && entry.syncState!=HostSyncState::Done && entry.health.known &&
       entry.health.report.reconnectAttempts && entry.health.Reason()!="None")
        return Utf8ToWide("Last retry: "+entry.health.Reason()).c_str();
    return L"";
}

CStringW CFServerDlg::SourceNoteText(const ClientPresence::Entry& entry) const {
    const auto stamp=[](uint64_t when)->CStringW {
        if (!when || when>source_notes::MaxTime) return L"--";
        return CTime(static_cast<__time64_t>(when)).Format(L"%Y-%m-%d %H:%M:%S");
    };
    const auto field=[](const std::string& text) {
        return CStringW(Utf8ToWide(source_notes::Line(text)).c_str());
    };
    CStringW report=L"Client IP  ";
    report+=field(entry.ip);
    report+=L"\r\nWatch folder  "; report+=field(entry.relocatedRoot.empty()?entry.watchRoot:entry.relocatedRoot);
    if(!entry.relocatedRoot.empty()){report+=L"\r\nStorage mapping  ";report+=field(entry.watchRoot);}
    report+=L"\r\nStatus  "; report+=ClientStatusLabel(entry);
    if (entry.offlineSince) {report+=L"\r\nOffline since  ";report+=stamp(entry.offlineSince);}
    if (const auto* h=sourceNotes_.Find(entry.hostKey)) {
        bool first=true;
        for (const auto& r:*h) {
            const auto& n=r.note;
            if (first && !n.sourceId.empty()) {report+=L"\r\nService ID  ";report+=field(n.sourceId);}
            report+=L"\r\n\r\nReported code  "; report+=field(n.code);
            if (r.Advisory()) report+=L"  |  Path change reported";
            else if (!n.action.empty()) {report+=L"  |  "; report+=field(n.action);}
            if (n.error) report.AppendFormat(L"  |  Error %u",static_cast<unsigned>(n.error));
            if (!n.detail.empty()) { report+=L"\r\n"; report+=field(n.detail).Left(first?500:140); }
            report+=L"\r\nFirst  ";report+=stamp(r.first);
            report+=L"    Last  ";report+=stamp(n.when);
            report.AppendFormat(L"\r\nReports  %llu    Retries  %u",
                static_cast<unsigned long long>(r.count),static_cast<unsigned>(n.attempts));
            if (r.resolved) {report+=L"\r\nSync completed  ";report+=stamp(r.resolved);}
            first=false;
        }
    } else {
        report+=L"\r\n\r\nNo confirmed diagnostics recorded.";
        if (entry.health.known) {
            report+=L"\r\nPrevious reconnect  ";report+=field(entry.health.Reason());
        }
    }
    return report;
}

void CFServerDlg::ShowSourceNote(const ClientPresence::Entry& entry) {
    MessageBox(SourceNoteText(entry),L"Client folder diagnostics",MB_OK|MB_ICONINFORMATION);
}

CStringW CFServerDlg::ClientStatusLabel(const fsyn::ClientPresence::Entry& entry) const {
    const bool paused = pausedHosts_->IsPaused(entry.hostKey);
    if(!entry.online&&!paused) {
        if(!entry.offlineSince||entry.offlineSince>source_notes::MaxTime)return L"OFF --";
        return CTime(static_cast<__time64_t>(entry.offlineSince)).Format(L"OFF %Y-%m-%d %H:%M:%S");
    }
    switch (fsyn::HostRowStatus(entry.online, paused, entry.syncState)) {
        case fsyn::HostRowState::Syncing: return L"SYNCING";
        case fsyn::HostRowState::Done: return L"DONE";
        case fsyn::HostRowState::Error: return L"ERROR";
        case fsyn::HostRowState::Paused: return entry.online ? L"PAUSING" : L"PAUSED";
        default:return L"OFF --";
    }
}

void CFServerDlg::RefreshClientList() {
    // TrackPopupMenu runs a nested message loop. Keep its target row stable
    // until the operator chooses an action; do not reorder mid-menu.
    if(clientRowsUpdating_ || clientMenuOpen_) return;
    clientRowsUpdating_=true;
    const int oldSelected=listClients_.GetNextItem(-1,LVNI_SELECTED);
    const int oldFocused=listClients_.GetNextItem(-1,LVNI_FOCUSED);
    const auto oldKey=[&](int row) -> std::string {
        return row>=0 && static_cast<size_t>(row)<displayedClientKeys_.size()
            ? displayedClientKeys_[static_cast<size_t>(row)] : std::string{};
    };
    const auto selectedKey=oldKey(oldSelected), focusedKey=oldKey(oldFocused);
    std::vector<fsyn::ClientDisconnectInfo> disconnects;
    {
        std::lock_guard<std::mutex> lock(clientDisconnectMu_);
        disconnects.swap(clientDisconnects_);
    }
    const std::vector<fsyn::ClientConnectionInfo> live = engine_
        ? engine_->ClientListDetails() : std::vector<fsyn::ClientConnectionInfo>{};
    bool unhid=false;
    for(const auto& item:live) {
        if(hiddenHistory_->IsPaused(item.hostKey)) {
            hiddenHistory_->SetPaused(item.hostKey,false);
            unhid=true; // a reconnect deliberately restores the history row
        }
    }
    if(unhid && !PersistHostAdminLists())
        AppendLog("WARN: could not persist restored HostKey history; verify Windows registry write permissions");
    disconnects.erase(std::remove_if(disconnects.begin(), disconnects.end(),
        [&](const auto& notice) { return hiddenHistory_->IsPaused(notice.client.hostKey); }),
        disconnects.end());
    auto changed = clientPresence_.ReconcileDetailed(live, disconnects);
    if (!changed.empty()) {
        std::sort(changed.begin(), changed.end());
        changed.erase(std::unique(changed.begin(), changed.end()), changed.end());
        const auto profileSection = OfflineHistorySection(loadedTreeRoot_);
        const auto modeSection = SourceModeSection(loadedTreeRoot_);
        for (const auto row : changed) {
            const auto& entry = clientPresence_.Entries()[row];
            const auto hostKey = fsyn::Utf8ToWide(entry.hostKey);
            const fsyn::ClientPresence::OfflineHistory history{entry.offlineSince, entry.files};
            const auto value = fsyn::Utf8ToWide(history.Serialize());
            if (!AfxGetApp()->WriteProfileString(profileSection.c_str(), hostKey.c_str(), value.c_str()))
                AppendLog("WARN: could not persist Client offline history for current ServerRoot");
            if (!AfxGetApp()->WriteProfileInt(modeSection.c_str(), hostKey.c_str(), entry.centralManaged ? 1 : 0))
                AppendLog("WARN: could not persist Client installation mode for current ServerRoot");
        }
    }
    ReconcileSourceNotes();
    clientPresence_.SortGroupedForDisplay([&](const std::string& key){return pausedHosts_->IsPaused(key);});
    const auto& entries=clientPresence_.Entries();
    GetDlgItem(IDC_REBUILD_PROCESSED)->EnableWindow(running_&&inventory_&&!entries.empty());
    std::vector<std::string> nextKeys;
    nextKeys.reserve(entries.size());
    for(const auto& entry:entries) nextKeys.push_back(fsyn::ClientPresence::Identity(entry));
    const bool reordered=nextKeys!=displayedClientKeys_;
    if(reordered) listClients_.SetRedraw(FALSE);
    bool rebuild=false;
    for(const auto& entry:entries) {
        if(source_notes::Diagnostic(entry.hostKey))continue;
        const std::wstring host=fsyn::Utf8ToWide(entry.hostKey);
        const std::wstring root=fsyn::Utf8ToWide(entry.watchRoot);
        // An offline historical HostKey may have no WatchRoot. Never replace
        // an already authenticated Client path with an empty placeholder.
        if(!fsyn::ui_client_tree::HasClientDrivePath(
               fsyn::ui_client_tree::RootSegments(entry.ip,root))) continue;
        const auto found=storedHostRoots_.find(host);
        if(found==storedHostRoots_.end() || found->second!=root) {
            storedHostRoots_[host]=root;
            const auto section=fsyn::ui_host_root_scope::ProfileSection(loadedTreeRoot_);
            if (!AfxGetApp()->WriteProfileString(section.c_str(),host.c_str(),root.c_str()))
                AppendLog("WARN: could not persist HostKey Client path for current ServerRoot");
            rebuild=true;
        }
    }
    if(rebuild) RebuildTree();
    const auto healthNow=client_health::NowMs();
    const bool repeat=IsDlgButtonChecked(IDC_REPEAT_IP)==BST_CHECKED;
    hostRows_.resize(entries.size());
    hostCounts_={};
    bool alternate=false;
    unsigned group=0;
    for(size_t i=0;i<entries.size();++i) {
        const auto& e=entries[i];
        const auto& h=e.health;
        if(i&&e.ip!=entries[i-1].ip){alternate=!alternate;group=static_cast<unsigned>(i);}
        const bool diagnostic=source_notes::Diagnostic(e.hostKey);
        auto files=e.files;
        // A throttled recovery can still deliver live paths from the new
        // subtree. Hide provisional totals until the replacement inventory.
        if(e.online && files.partial && h.known &&
           (h.report.flags & client_health::kReconcile) &&
           h.Status(true,healthNow)!=client_health::Level::Stale)
            files=HostFileProgress::Loading();
        auto reason=WideToUtf8(NoteLabel(e).GetString());
        if(!diagnostic&&!e.online&&inventory_){
            if(running_)inventory_->Register(e.hostKey,e.watchRoot,e.files.known);
            const auto v=inventory_->Get(e.hostKey);
            auto note=v.note;
            if(v.replacing){
                // A stable binding keeps historical files across moves. A physical
                // recount can reduce confirmed OFF work after Retention, but it
                // cannot add files outside a completed client inventory.
                if(!e.relocatedRoot.empty()&&!e.files.known){
                    files={};
                    note="Waiting for client inventory";
                }else if(e.files.known&&v.files.known){
                    files=e.files;
                    files.copied=(std::min)(files.copied,v.files.copied);
                    files.updated=(std::min)(files.updated,files.copied);
                    note="Last client inventory";
                }else if(!e.files.known)files=v.files;
            }
            if(v.uncertain)hostCounts_.incomplete=true;
            if(!note.empty()){
                if(reason.empty()||reason=="No disconnect reason"||reason=="Inventory incomplete")reason=note;
                else reason=note+" | "+reason;
            }
        }
        if(e.online&&e.syncState==HostSyncState::Done&&files.known&&files.copied<files.total){
            if(!reason.empty())reason+=" | ";
            reason+="Missing on Server: "+host_report::Number(files.total-files.copied);
        }
        if(!diagnostic)hostCounts_.Add(files,e.online);
        std::string label=repeat?e.ip+" - ":"";
        if(diagnostic)label+="[Diagnostic] ";
        else if(latestOnlyRelayPolicy_->IsEnabled(e.ip))label+="[Latest only] ";
        const auto& shownRoot=e.relocatedRoot.empty()?e.watchRoot:e.relocatedRoot;
        label+=shownRoot.empty()?"(WatchRoot unavailable)":shownRoot;
        host_report::Row next;
        next.alternate=alternate;next.groupStart=group;
        next.state=HostRowStatus(e.online,pausedHosts_->IsPaused(e.hostKey),e.syncState);
        next.cells={e.ip,label,reason,WideToUtf8(ClientStatusLabel(e).GetString()),
            host_report::Files(files),e.queue.Label(),h.StatusLabel(e.online,healthNow),
            h.Usage(),h.WalSize(),h.WalPending(),h.DiskFree(),h.Attempts(),h.Reason(),
            WideToUtf8(HealthHeartbeatLabel(h.heartbeatWallSeconds).GetString()),
            e.online&&h.connected?client_health::Snapshot::Duration(h.uptimeSeconds/5*5):"--",
            (e.online&&h.connected?std::to_string(h.rxAgeSeconds/5*5)+"s":std::string("--"))+" / "+h.ReportAge(healthNow)};
        const int row=static_cast<int>(i);
        if(row>=listClients_.GetItemCount())listClients_.InsertItem(row,L"");
        for(size_t j=0;j<next.cells.size();++j){
            if(!reordered&&next.cells[j]==hostRows_[i].cells[j])continue;
            auto value=Utf8ToWide(next.cells[j]);
            if(j==3)value.insert(0,L"● ");
            listClients_.SetItemText(row,LogicalColumn(j),value.c_str());
        }
        hostRows_[i]=std::move(next);
    }
    // The history can shrink after Delete, ServerRoot changes or startup
    // reconciliation. Do not leave stale ListCtrl rows from the old view.
    while (listClients_.GetItemCount() > static_cast<int>(entries.size()))
        listClients_.DeleteItem(listClients_.GetItemCount()-1);
    displayedClientKeys_.swap(nextKeys);
    if(reordered) {
        for (auto it = checkedClientKeys_.begin(); it != checkedClientKeys_.end();) {
            if (clientPresence_.RowOf(*it) < 0) it = checkedClientKeys_.erase(it);
            else ++it;
        }
        for (int row = 0; row < listClients_.GetItemCount(); ++row)
            listClients_.SetCheck(row, checkedClientKeys_.count(displayedClientKeys_[row]) != 0);
        listClients_.SetItemState(-1,0,LVIS_SELECTED|LVIS_FOCUSED);
        const int selected=clientPresence_.RowOf(selectedKey);
        const int focused=clientPresence_.RowOf(focusedKey);
        if(selected>=0) listClients_.SetItemState(selected,LVIS_SELECTED,LVIS_SELECTED);
        if(focused>=0) listClients_.SetItemState(focused,LVIS_FOCUSED,LVIS_FOCUSED);
    }
    RefreshTransferProgress();
    if(reordered) {listClients_.SetRedraw(TRUE);listClients_.Invalidate(FALSE);}
    clientRowsUpdating_=false;
    UpdateDashboardCounts();
    UpdateHostActionButtons();
    if (reordered || displayedClientKeys_.empty()) UpdateClientExportControls();
}

// Each node stores its REAL ServerRoot-relative path separately from the
// visual (client-original) tree. Never pass D: display text to PathSanitizer.
void CFServerDlg::MarkExpandable(HTREEITEM node) {
    if(!node) return;
    TVITEMW item{};
    item.mask=TVIF_CHILDREN;
    item.hItem=node;
    item.cChildren=1; // lazy: do not enumerate huge server directories yet
    treeFiles_.SetItem(&item);
}

HTREEITEM CFServerDlg::TreeNode(const std::vector<std::wstring>& visible,
                               const std::wstring& storage,bool expandable) {
    if(visible.empty() || !treeRoot_) return nullptr;
    std::wstring key;
    HTREEITEM node=treeRoot_;
    for(size_t i=0;i<visible.size();++i) {
        if(!key.empty()) key+=L"\\";
        key+=visible[i];
        auto it=treeNodeCache_.find(key);
        if(it!=treeNodeCache_.end()) node=it->second;
        else {
            if(treeNodeCache_.size()>=kMaxUiTreeNodes) {
                treeOverflow_=true;
                return nullptr;
            }
            node=treeFiles_.InsertItem(visible[i].c_str(),node);
            if(!node) return nullptr;
            treeNodeCache_.emplace(key,node);
            treeDisplayPaths_[node]=key;
        }
    }
    if(!storage.empty()) treeStoragePaths_[node]=storage;
    if(expandable) MarkExpandable(node);
    return node;
}

// The UI display root is Client WatchRoot, while data on disk is now
// ServerRoot\IP\Drive\WatchRoot and Metadata mirrors that physical root.
// Read durable binding when available; fallback to legacy physical layout
// only for unmigrated historical entries (never invent a new data path).
static std::wstring UiPhysicalRootForHost(const std::wstring& serverRoot,
                                         const std::wstring& hostKey,
                                         const std::wstring& watchRoot) {
    const auto cut=hostKey.find(L'\\');
    if(cut==std::wstring::npos) return hostKey;
    const std::string ip=fsyn::WideToUtf8(hostKey.substr(0,cut));
    const std::string exe=fsyn::WideToUtf8(hostKey.substr(cut+1));
    std::wstring stored,fromClient,expected;
    const auto binding=fsyn::server_layout_binding::BindingPath(serverRoot,ip,exe);
    if(fsyn::server_layout_binding::Read(binding,stored,fromClient) &&
       fsyn::server_data_layout::DataRelative(ip,fromClient,expected) &&
       fsyn::server_layout_binding::EqualPath(expected,stored) &&
       fsyn::server_layout_binding::EqualPath(watchRoot,fromClient)) return expected;
    // A binding is required for active mirrored layouts. No guessed path.
    std::error_code ec;
    if(std::filesystem::exists(std::filesystem::path(serverRoot)/L".fsync_state"/
        L"layout_v8614"/L"ACTIVE_V8614",ec) || ec) return {};
    return hostKey;
}

void CFServerDlg::AddHostTreeRoute(const std::wstring& hostKey,
                                  const std::wstring& watchRoot) {
    std::wstring key;
    std::vector<std::wstring> tail;
    if(!fsyn::ui_client_tree::SplitStoragePath(hostKey,key,tail) || !tail.empty()) return;
    const auto slash=hostKey.find(L'\\');
    const std::string ip=fsyn::WideToUtf8(hostKey.substr(0,slash));
    if(fsyn::log_folder::ExcludedDirectory(watchRoot)) return;
    const auto visible=fsyn::ui_client_tree::RootSegments(ip,watchRoot);
    if(visible.empty()) return;
    const std::wstring physicalRoot=UiPhysicalRootForHost(loadedTreeRoot_,hostKey,watchRoot);
    // Always expose the real ServerRoot\IP folder on double-click.  When
    // the source path is unknown (old/offline HostKeys), do NOT show an extra
    // IP\ExeFolder sibling next to the true IP\D:\... route.
    TreeNode({visible[0]},visible[0],false);
    if(physicalRoot.empty() || !fsyn::ui_client_tree::HasClientDrivePath(visible)) return;
    const auto route=fsyn::ui_mirrored_tree::Make(ip,watchRoot,physicalRoot);
    for(size_t i=1;i<visible.size();++i) {
        std::vector<std::wstring> prefix(visible.begin(),visible.begin()+i+1);
        // D: is displayed, but D is the actual on-disk folder. Every
        // intermediate node maps EXACTLY to its real physical directory.
        const std::wstring mapped=i<route.storage.size()?route.storage[i]:
                                  (i+1==visible.size()?physicalRoot:L"");
        TreeNode(prefix,mapped,i+1==visible.size());
    }
}

void CFServerDlg::RebuildTree() {
    treeFiles_.SetRedraw(FALSE);
    treeFiles_.DeleteAllItems();
    treeRoot_=treeFiles_.InsertItem(L"Clients");
    treeNodeCache_.clear();treeStoragePaths_.clear();
    treeDisplayPaths_.clear();treeScanned_.clear();treeOverflow_=false;
    // Include on-disk historical HostKeys even when omitted from the Hosts list.
    for(const auto& route:storedHostRoots_) AddHostTreeRoute(route.first,route.second);
    treeFiles_.Expand(treeRoot_,TVE_EXPAND);
    treeFiles_.SetRedraw(TRUE);
    treeFiles_.Invalidate(FALSE);
}

void CFServerDlg::AddTreePath(const std::string& relPath) {
    const std::wstring physical=fsyn::Utf8ToWide(relPath);
    std::wstring host;
    std::vector<std::wstring> tail;
    if(!fsyn::ui_client_tree::SplitStoragePath(physical,host,tail)) return;
    // The first two components are a logical HostKey, not a source path.
    for(size_t i=0;i+1<tail.size();++i)
        if(fsyn::log_folder::DirectoryName(tail[i])) return;
    auto it=storedHostRoots_.find(host);
    if(it==storedHostRoots_.end()) {
        // A race between HELLO and the UI poll is possible; use safe fallback.
        storedHostRoots_[host]=L"";
        AddHostTreeRoute(host,L"");
        it=storedHostRoots_.find(host);
    }
    const auto sep=host.find(L'\\');
    auto visible=fsyn::ui_client_tree::RootSegments(
        fsyn::WideToUtf8(host.substr(0,sep)),it->second);
    if(visible.empty()) return;
    AddHostTreeRoute(host,it->second);
    // A completed file counts towards Synced IPs even if an offline HostKey
    // has no known WatchRoot. Do not invent an IP\ExeFolder subtree for it.
    if(!tail.empty() && syncedIPs_.insert(visible[0]).second) UpdateDashboardCounts();
    if(!fsyn::ui_client_tree::HasClientDrivePath(visible) ||
        fsyn::log_folder::ExcludedDirectory(it->second)) return;
    std::wstring current=UiPhysicalRootForHost(loadedTreeRoot_,host,it->second);
    if(current.empty())return;
    for(size_t i=0;i<tail.size();++i) {
        visible.push_back(tail[i]);
        current+=L"\\"+tail[i];
        if(!TreeNode(visible,current,i+1<tail.size())) break;
    }
}

void CFServerDlg::LoadStoredHosts() {
    if(!running_&&!stopping_)inventory_.reset();
    SaveSourceNotes(true);
    CStringW root;
    GetDlgItem(IDC_EDIT_ROOT)->GetWindowTextW(root);
    loadedTreeRoot_=static_cast<LPCWSTR>(root);
    LoadSourceNotes();
    {
        std::lock_guard<std::mutex> lock(clientDisconnectMu_);
        clientDisconnects_.clear();
        pendingSourceNotes_.clear();
    }
    storedHostRoots_.clear();syncedIPs_.clear();clientPresence_.Clear();checkedClientKeys_.clear();
    displayedClientKeys_.clear();hostRows_.clear();hostCounts_={};
    listClients_.DeleteAllItems();
    {
        std::lock_guard<std::mutex> lock(treeQueueMu_);
        treeQueue_.clear();
    }
    const std::filesystem::path base(static_cast<LPCWSTR>(root));
    std::error_code ec;
    if(!std::filesystem::is_directory(base,ec)) {
        RebuildTree();UpdateDashboardCounts();return;
    }
    const auto stateRoot=base/L".fsync_state";
    const auto layoutRoot=stateRoot/L"layout_v8614";
    const bool isV8614=std::filesystem::exists(layoutRoot/L"ACTIVE_V8614",ec) && !ec;
    ec.clear();
    const auto profileSection=fsyn::ui_host_root_scope::ProfileSection(loadedTreeRoot_);
    const auto historySection=OfflineHistorySection(loadedTreeRoot_);
    const auto modeSection=SourceModeSection(loadedTreeRoot_);
    const CStringW oldRoot=AfxGetApp()->GetProfileString(L"Server",L"Root",L"");
    const bool migrateLegacy=AfxGetApp()->GetProfileInt(
        L"Server",L"HostRootsScopedMigrationV8612",0)==0 &&
        fsyn::instance_identity::NormalizeDirectory(loadedTreeRoot_)==
        fsyn::instance_identity::NormalizeDirectory(static_cast<LPCWSTR>(oldRoot));
    // Host identity must come from its PRIVATE metadata directory or its
    // V8613 durable binding, not from the first physical folder under IP.
    // Otherwise IP\\Project and IP\\Release would be misread as two HostKeys.
    // Case-fold for deduplication: old metadata index directories are often
    // lowercased while authenticated HostKeys retain their original casing.
    // Prefer the binding's original-case HostKey when it exists.
    std::map<std::wstring,std::pair<std::wstring,std::wstring>> hosts;
    const auto add=[&](const std::wstring& ip,const std::wstring& exe,bool fromBinding) {
        if(!fsyn::ui_path::IsIpv4(fsyn::WideToUtf8(ip)) ||
           !fsyn::ui_tree::IsSafeComponent(exe)) return;
        const std::wstring host=ip+L"\\"+exe;
        const auto canonical=fsyn::server_data_layout::NormalizeComparable(host);
        auto it=hosts.find(canonical);
        if(it==hosts.end()) {
            if(hosts.size()<4096) hosts.emplace(canonical,std::make_pair(host,ip));
        } else if(fromBinding) it->second.first=host;
    };
    // The mirrored state root now contains IP/D/ClientPath. Scanning its
    // first child as an executable-folder HostKey would misidentify "D" as
    // a Client. V8.6.14 HostKeys MUST come from the durable bindings.
    if(!isV8614 && std::filesystem::is_directory(stateRoot,ec)) {
        for(std::filesystem::directory_iterator it(stateRoot,
            std::filesystem::directory_options::skip_permission_denied,ec),end;
            it!=end&&!ec;it.increment(ec)) {
            if(!it->is_directory(ec) || it->is_symlink(ec)) {ec.clear();continue;}
            const auto ip=it->path().filename().wstring();
            if(!fsyn::ui_path::IsIpv4(fsyn::WideToUtf8(ip)))continue;
            for(std::filesystem::directory_iterator jt(it->path(),
                std::filesystem::directory_options::skip_permission_denied,ec),jEnd;
                jt!=jEnd&&!ec;jt.increment(ec)) {
                if(jt->is_directory(ec) && !jt->is_symlink(ec))
                    add(ip,jt->path().filename().wstring(),false);
                ec.clear();
            }
            ec.clear();
        }
    }
    ec.clear();
    if(std::filesystem::is_directory(layoutRoot,ec)) {
        for(std::filesystem::directory_iterator it(layoutRoot,
            std::filesystem::directory_options::skip_permission_denied,ec),end;
            it!=end&&!ec;it.increment(ec)) {
            if(!it->is_directory(ec) || it->is_symlink(ec)) {ec.clear();continue;}
            const auto ip=it->path().filename().wstring();
            if(!fsyn::ui_path::IsIpv4(fsyn::WideToUtf8(ip)))continue;
            for(std::filesystem::directory_iterator jt(it->path(),
                std::filesystem::directory_options::skip_permission_denied,ec),jEnd;
                jt!=jEnd&&!ec;jt.increment(ec)) {
                if(jt->is_regular_file(ec) && fsyn::server_layout_binding::EqualPath(jt->path().extension().wstring(),L".binding"))
                    add(ip,jt->path().stem().wstring(),true);
                ec.clear();
            }
            ec.clear();
        }
    }
    // An empty/old server without private metadata still has historical
    // HostKey directories. Treat only names known from the profile as old
    // HostKeys, never blindly enumerate arbitrary physical subdirectories.
    for(const auto& entry:hosts) {
        const auto& hostKey=entry.second.first;
        const auto& ip=entry.second.second;
        const auto cut=hostKey.find(L'\\');
        const auto exe=hostKey.substr(cut+1);
        CStringW source=AfxGetApp()->GetProfileString(profileSection.c_str(),hostKey.c_str(),L"");
        std::wstring physical=hostKey;
        std::wstring boundPath,boundWatchRoot,expected;
        const std::string ip8=fsyn::WideToUtf8(ip),exe8=fsyn::WideToUtf8(exe);
        const auto binding=fsyn::server_layout_binding::BindingPath(loadedTreeRoot_,ip8,exe8);
        if(fsyn::server_layout_binding::Read(binding,boundPath,boundWatchRoot) &&
           fsyn::server_data_layout::DataRelative(ip8,boundWatchRoot,expected) &&
           fsyn::server_layout_binding::EqualPath(boundPath,expected)) {
            source=boundWatchRoot.c_str();physical=boundPath;
        } else if(isV8614) {
            // A damaged registry must not route a Tree node via stale profile data.
            source=L"";
            physical.clear();
        } else if(source.IsEmpty()&&migrateLegacy) {
            const CStringW old=AfxGetApp()->GetProfileString(L"HostRoots",hostKey.c_str(),L"");
            if(fsyn::ui_client_tree::HasClientDrivePath(
                fsyn::ui_client_tree::RootSegments(ip8,static_cast<LPCWSTR>(old)))) {
                source=old;
                AfxGetApp()->WriteProfileString(profileSection.c_str(),hostKey.c_str(),source);
            }
        }
        if(!fsyn::ui_client_tree::HasClientDrivePath(
            fsyn::ui_client_tree::RootSegments(ip8,static_cast<LPCWSTR>(source)))) source=L"";
        storedHostRoots_[hostKey]=static_cast<LPCWSTR>(source);
        if(!hiddenHistory_->IsPaused(fsyn::WideToUtf8(hostKey))) {
            const auto historyText = AfxGetApp()->GetProfileString(historySection.c_str(), hostKey.c_str(), L"");
            auto history = fsyn::ClientPresence::OfflineHistory::Parse(
                fsyn::WideToUtf8(static_cast<LPCWSTR>(historyText)));
            if(historyText.IsEmpty()){
                // Legacy OFF totals counted ACKs and cannot safely become unique counts.
                const auto legacy=profileSection+L"_OfflineV1";
                auto text=AfxGetApp()->GetProfileString(legacy.c_str(),hostKey.c_str(),L"");
                history.since=fsyn::ClientPresence::OfflineHistory::Parse(WideToUtf8(text.GetString())).since;
            }
            clientPresence_.RememberOffline(fsyn::WideToUtf8(hostKey),ip8,
                fsyn::WideToUtf8(static_cast<LPCWSTR>(source)), history,
                AfxGetApp()->GetProfileInt(modeSection.c_str(), hostKey.c_str(), 0) != 0,
                source.IsEmpty()?std::string{}:moves::Latest(loadedTreeRoot_,fsyn::WideToUtf8(hostKey)));
        }
        // Count IPs with physical data; do NOT count metadata-only directories.
        const auto dataDir=base/physical;
        ec.clear();
        if(!physical.empty() && std::filesystem::is_directory(dataDir,ec) && !std::filesystem::is_symlink(dataDir,ec)) {
            WIN32_FIND_DATAW fd{};
            HANDLE handle=FindFirstFileW((dataDir/L"*").wstring().c_str(),&fd);
            if(handle!=INVALID_HANDLE_VALUE) {
                do {
                    if(wcscmp(fd.cFileName,L".") && wcscmp(fd.cFileName,L"..") &&
                       !(fd.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)) {
                        syncedIPs_.insert(ip);break;
                    }
                }while(FindNextFileW(handle,&fd));
                FindClose(handle);
            }
        }
    }
    if(migrateLegacy && !AfxGetApp()->WriteProfileInt(
        L"Server",L"HostRootsScopedMigrationV8612",1))
        AppendLog("WARN: could not save legacy HostRoots profile migration marker");
    RebuildTree();UpdateDashboardCounts();
}
void CFServerDlg::OnTreeItemExpanding(NMHDR* hdr,LRESULT* result) {
    *result=0;
    const auto* event=reinterpret_cast<NMTREEVIEWW*>(hdr);
    if(!event || event->action!=TVE_EXPAND) return;
    const HTREEITEM node=event->itemNew.hItem;
    if (!node) return;
    const auto it=treeStoragePaths_.find(node);
    // The Clients root and IP nodes are VIRTUAL. Even though IP maps to a
    // real ServerRoot\IP folder for double-click, scanning it would create
    // physical HostKey siblings beside the virtual D: drive (screenshot bug).
    if (!fsyn::ui_tree_scan::ShouldEnumerate(
            node==treeRoot_, treeFiles_.GetParentItem(node)==treeRoot_,
            it!=treeStoragePaths_.end() && !it->second.empty())) return;
    if (!treeScanned_.insert(node).second) return;
    CStringW rawRoot;
    GetDlgItem(IDC_EDIT_ROOT)->GetWindowTextW(rawRoot);
    const std::wstring serverRoot=(running_||scheduleWaiting_)
        ?rootUtf16_:std::wstring(static_cast<LPCWSTR>(rawRoot));
    std::wstring folder;
    if(!fsyn::PathSanitizer::Validate(serverRoot,
        fsyn::WideToUtf8(it->second),folder)) return;
    DWORD attrs=GetFileAttributesW(folder.c_str());
    if(attrs==INVALID_FILE_ATTRIBUTES || !(attrs&FILE_ATTRIBUTE_DIRECTORY) ||
       (attrs&FILE_ATTRIBUTE_REPARSE_POINT)) return;
    const std::wstring parentStorage=it->second;
    if(fsyn::log_folder::ExcludedDirectory(parentStorage)) return;
    const auto visual=treeDisplayPaths_.find(node);
    if(visual==treeDisplayPaths_.end()) return;
    std::vector<std::wstring> prefix;
    std::wstring path=visual->second;
    size_t start=0;
    while(start<path.size()) {
        size_t end=path.find(L'\\',start);
        if(end==std::wstring::npos) end=path.size();
        prefix.push_back(path.substr(start,end-start));
        start=end+1;
    }
    // Enumerate only one expanded folder, never recursively traverse millions
    // of files. Use Explorer for directories with >2000 entries.
    WIN32_FIND_DATAW found{};
    const auto search=folder+L"\\*";
    HANDLE handle=FindFirstFileW(search.c_str(),&found);
    if(handle==INVALID_HANDLE_VALUE) return;
    size_t loaded=0;
    do {
        const std::wstring name(found.cFileName);
        if(name==L"."||name==L".." ||
           (name.size()>=10 && name.find(L".fsync.")!=std::wstring::npos) ||
           !fsyn::ui_tree::IsSafeComponent(name) ||
           (found.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        if((found.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) &&
           fsyn::log_folder::DirectoryName(name)) continue;
        if(!(found.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) &&
           fsyn::log_folder::ExcludedFile(name)) continue;
        if(loaded++>=2000) {
            treeFiles_.InsertItem(L"[More entries: double-click folder to open Explorer]",node);
            break;
        }
        auto components=prefix;
        components.push_back(name);
        const bool isDir=(found.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)!=0;
        if(!TreeNode(components,parentStorage+L"\\"+name,isDir)) {
            treeFiles_.InsertItem(L"[Tree limit reached - open folder in Explorer]",node);
            break;
        }
    } while(FindNextFileW(handle,&found));
    FindClose(handle);
}

void CFServerDlg::OnSelChangeClients(NMHDR* header,LRESULT* result) {
    *result=0;
    if(clientRowsUpdating_) return;
    const auto* change = reinterpret_cast<const NMLISTVIEW*>(header);
    if (change->iItem >= 0 && static_cast<size_t>(change->iItem) < displayedClientKeys_.size() &&
        (change->uChanged & LVIF_STATE) && ((change->uOldState ^ change->uNewState) & LVIS_STATEIMAGEMASK)) {
        const auto& key = displayedClientKeys_[change->iItem];
        if (listClients_.GetCheck(change->iItem)) checkedClientKeys_.insert(key);
        else checkedClientKeys_.erase(key);
        UpdateClientExportControls();
    }
    UpdateHostActionButtons();
}

void CFServerDlg::OnBnClickedHostPause() {
    const int row=listClients_.GetNextItem(-1,LVNI_SELECTED);
    const auto& entries=clientPresence_.Entries();
    if(row<0 || static_cast<size_t>(row)>=entries.size()) return;
    const auto entry=entries[static_cast<size_t>(row)];
    if(source_notes::Diagnostic(entry.hostKey)) return;
    const bool newPaused=!pausedHosts_->IsPaused(entry.hostKey);
    CStringW question;
    question.Format(newPaused
        ?L"Pause synchronization for this HostKey?\n\n%s\n\nActive session will stop; existing Server files stay untouched."
        :L"Resume synchronization for this HostKey?\n\n%s\n\nClient can reconnect automatically.",
        fsyn::Utf8ToWide(entry.ip+" | "+entry.watchRoot).c_str());
    if(MessageBox(question,L"Confirm HostKey policy",MB_YESNO|MB_ICONQUESTION)!=IDYES) return;
    if(!pausedHosts_->SetPaused(entry.hostKey,newPaused)) return;
    if(!PersistHostAdminLists()) {
        pausedHosts_->SetPaused(entry.hostKey,!newPaused);
        PersistHostAdminLists(); // best-effort restore former persistent state
        MessageBox(L"Could not save the HostKey pause policy. The change was cancelled."
                   L" Check Registry permissions for FileSync.",
                   L"Cannot persist HostKey policy",MB_ICONERROR);
        RefreshClientList();
        return;
    }
    AppendLog(std::string(newPaused?"Operator PAUSED HostKey ":"Operator RESUMED HostKey ")+entry.hostKey);
    RefreshClientList();
}

void CFServerDlg::OnBnClickedHostDelete() {
    const int row=listClients_.GetNextItem(-1,LVNI_SELECTED);
    const auto& entries=clientPresence_.Entries();
    if(row<0 || static_cast<size_t>(row)>=entries.size()) return;
    const auto entry=entries[static_cast<size_t>(row)];
    if(source_notes::Diagnostic(entry.hostKey)) return;
    if(entry.online || pausedHosts_->IsPaused(entry.hostKey)) {
        MessageBox(L"Only offline, non-paused history may be removed. Pause/Resume first as appropriate.",
                   L"Delete HostKey history",MB_ICONINFORMATION);
        return;
    }
    CStringW message;
    message.Format(L"Remove this OFFLINE HostKey from the history list?\n\n%s\n\n"
        L"The Server's synchronized files and metadata will NOT be deleted. "
        L"If the Client reconnects, it will reappear.",fsyn::Utf8ToWide(entry.ip+" | "+entry.watchRoot).c_str());
    if(MessageBox(message,L"Delete HostKey history",MB_YESNO|MB_ICONWARNING)!=IDYES) return;
    // The confirmation dialog pumps messages; the original row can move or
    // reconnect. Revalidate by identity, never by the saved row number.
    RefreshClientList();
    const int current=clientPresence_.RowOf(fsyn::ClientPresence::Identity(entry));
    if(current<0 || clientPresence_.Entries()[static_cast<size_t>(current)].online ||
       pausedHosts_->IsPaused(entry.hostKey)) return;
    hiddenHistory_->SetPaused(entry.hostKey,true); // hide across restarts only
    if(!PersistHostAdminLists()) {
        hiddenHistory_->SetPaused(entry.hostKey,false);
        PersistHostAdminLists();
        MessageBox(L"Cannot persist hidden history; delete was cancelled.",
                   L"Cannot delete HostKey history",MB_ICONERROR);
        return;
    }
    clientPresence_.Forget(entry.hostKey,entry.ip);
    if(sourceNotes_.Forget(entry.hostKey)){notesDirty_=true;SaveSourceNotes(true);}
    AppendLog("Operator removed OFFLINE HostKey history (data kept): "+entry.hostKey);
    RefreshClientList();
}

void CFServerDlg::ToggleLatestOnlyRelayIp(const std::string& ip) {
    if (exiting_ || !fsyn::ui_path::IsIpv4(ip)) return;
    const bool enable = !latestOnlyRelayPolicy_->IsEnabled(ip);
    const auto address = fsyn::Utf8ToWide(ip);
    CStringW question;
    question.Format(enable
        ? L"Enable Keep latest only for relay IP %s?\n\n"
          L"This applies to every Watch folder from this IP. Future verified changes replace the file at its original path."
        : L"Disable Keep latest only for relay IP %s?\n\n"
          L"Every Watch folder from this IP will return to standard versioning.",
        address.c_str());
    if (engine_) question += L"\n\nActive connections from this IP will reconnect.";
    if (MessageBox(question, L"Keep latest only for relay IP", MB_YESNO | MB_ICONQUESTION) != IDYES || exiting_)
        return;

    // Persist first so an active session cannot apply an unsaved change.
    fsyn::LatestOnlyRelayPolicy saved;
    saved.Load(latestOnlyRelayPolicy_->Serialize());
    if (!saved.SetEnabled(ip, enable)) return;
    if (!AfxGetApp()->WriteProfileString(L"Server", kLatestOnlyRelayIps,
            fsyn::Utf8ToWide(saved.Serialize()).c_str())) {
        MessageBox(L"Could not save Keep latest only for this IP.", L"Relay IP settings", MB_ICONERROR);
        return;
    }
    latestOnlyRelayPolicy_->SetEnabled(ip, enable);
    if (engine_) engine_->ReconnectLatestOnlyRelayIp(ip);
    AppendLog(std::string(enable ? "Keep latest only enabled for relay IP " :
                                  "Keep latest only disabled for relay IP ") + ip);
    RefreshClientList();
}

void CFServerDlg::OnRClickClients(NMHDR*,LRESULT* result) {
    *result=0;
    POINT pt{};GetCursorPos(&pt);
    CPoint local(pt);listClients_.ScreenToClient(&local);
    LVHITTESTINFO hit{};hit.pt=local;
    const int row=listClients_.SubItemHitTest(&hit);
    if(row<0 || static_cast<size_t>(row)>=clientPresence_.Entries().size()) return;
    listClients_.SetItemState(row,LVIS_SELECTED|LVIS_FOCUSED,LVIS_SELECTED|LVIS_FOCUSED);
    const auto& entry=clientPresence_.Entries()[static_cast<size_t>(row)];
    if(source_notes::Diagnostic(entry.hostKey)){ShowSourceNote(entry);return;}
    const bool paused=pausedHosts_->IsPaused(entry.hostKey);
    const auto ip=entry.ip;
    const auto target=fsyn::ClientPresence::Identity(entry);
    const auto menuRoot=loadedTreeRoot_;
    CMenu menu;menu.CreatePopupMenu();
    menu.AppendMenu(MF_STRING,5004,L"Client diagnostics...");
    menu.AppendMenu(MF_SEPARATOR);
    menu.AppendMenu(MF_STRING,5001,paused?L"Resume synchronization":L"Pause synchronization");
    menu.AppendMenu(MF_STRING | ((entry.online||paused)?MF_GRAYED:0),5002,
                     L"Delete OFFLINE history (keep data)");
    menu.AppendMenu(MF_SEPARATOR);
    const UINT relayFlags = MF_STRING |
        (fsyn::ui_path::IsIpv4(ip) ? MF_ENABLED : MF_GRAYED) |
        (latestOnlyRelayPolicy_->IsEnabled(ip) ? MF_CHECKED : MF_UNCHECKED);
    menu.AppendMenu(relayFlags, kLatestOnlyRelayMenu, L"Keep latest only for this relay IP");
    clientMenuOpen_=true;
    const UINT command=menu.TrackPopupMenu(TPM_LEFTALIGN|TPM_RETURNCMD|TPM_RIGHTBUTTON,
        pt.x,pt.y,this);
    clientMenuOpen_=false;
    RefreshClientList();
    if(!command || menuRoot!=loadedTreeRoot_) return;
    const int current=clientPresence_.RowOf(target);
    if(current<0) return;
    listClients_.SetItemState(current,LVIS_SELECTED|LVIS_FOCUSED,LVIS_SELECTED|LVIS_FOCUSED);
    if(command==5001) OnBnClickedHostPause();
    else if(command==5002) OnBnClickedHostDelete();
    else if(command==5004) ShowSourceNote(clientPresence_.Entries()[current]);
    else if(command==kLatestOnlyRelayMenu) ToggleLatestOnlyRelayIp(ip);
}

namespace {
std::wstring ExplainNetworkError(DWORD code) {
    wchar_t* systemMessage = nullptr;
    const DWORD length = ::FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<LPWSTR>(&systemMessage), 0, nullptr);
    std::wstring result;
    if (length && systemMessage) result.assign(systemMessage, length);
    if (systemMessage) ::LocalFree(systemMessage);
    while (!result.empty() && (result.back() == L'\r' || result.back() == L'\n'))
        result.pop_back();
    return result;
}
}

void CFServerDlg::OpenClientDataFolder(const fsyn::ClientPresence::Entry& entry) {
    // WatchRoot is informational only; it must never change ServerRoot or the
    // persistent hostKey/storage layout. The IP is the authenticated TCP peer.
    const std::wstring localRoot = fsyn::Utf8ToWide(entry.relocatedRoot.empty()?entry.watchRoot:entry.relocatedRoot);
    const auto paths = fsyn::ui_path::CandidateSharePaths(entry.ip, localRoot);
    if (paths.empty()) {
        CStringW msg;
        msg.Format(L"Cannot construct a safe SMB folder path.\n\n"
                   L"Client IP: %s\nClient WatchRoot: %s\n\n"
                   L"Only absolute drive paths are supported (e.g. D:\\Project_Codex). "
                   L"A normal SMB share (\\\\IP\\D\\...) is tried first. "
                   L"No Server folder will be opened as fallback.",
                   fsyn::Utf8ToWide(entry.ip).c_str(), localRoot.c_str());
        MessageBox(msg, L"Cannot open Client folder", MB_ICONWARNING);
        return;
    }

    // An Explorer process may start successfully and still open Documents if
    // passed a nonexistent UNC argument. Probe the *actual directory* on a
    // worker, then ShellExecuteEx the UNC itself only on success.
    const auto state = folderProbe_;
    bool busy = false;
    {
        std::lock_guard<std::mutex> guard(state->mu);
        busy = state->pending;
        if (!busy) {
            state->pending = true;
            state->ready = false;
            state->target = paths.front();
            state->attempts.clear();
            state->window = GetSafeHwnd();
        }
    }
    if (busy) {
        MessageBox(L"FileSync is still checking the previous Client network folder. "
                   L"Please retry after that check completes.",
                   L"Checking Client folder", MB_ICONINFORMATION);
        return;
    }

    try {
        std::thread([state, paths]() {
            std::wstring selected = paths.front();
            DWORD lastError = ERROR_PATH_NOT_FOUND;
            std::vector<std::pair<std::wstring, DWORD>> attempts;
            for (size_t i = 0; i < paths.size(); ++i) {
                const auto& path = paths[i];
                const DWORD attrs = ::GetFileAttributesW(path.c_str());
                const DWORD error = (attrs == INVALID_FILE_ATTRIBUTES)
                    ? ::GetLastError()
                    : ((attrs & FILE_ATTRIBUTE_DIRECTORY) ? ERROR_SUCCESS : ERROR_DIRECTORY);
                attempts.emplace_back(path, error);
                selected = path;
                lastError = error;
                if (error == ERROR_SUCCESS) break;
                // Only try D$ if the ordinary share seems to be absent.
                // Do NOT silently escalate/share-hop after ACCESS_DENIED or
                // when the target is a non-directory or has invalid syntax.
                if (i == 0 && error != ERROR_BAD_NET_NAME &&
                    error != ERROR_BAD_NETPATH && error != ERROR_PATH_NOT_FOUND &&
                    error != ERROR_FILE_NOT_FOUND) break;
            }
            {
                std::lock_guard<std::mutex> guard(state->mu);
                if (!state->alive) return;
                state->target = std::move(selected);
                state->attempts = std::move(attempts);
                state->error = lastError;
                state->ready = true;
                // Post while locked so OnDestroy cannot invalidate the HWND.
                if (!state->window ||
                    !::PostMessageW(state->window, WM_APP_CLIENT_FOLDER_RESULT, 0, 0)) {
                    state->pending = false;
                    state->ready = false;
                }
            }
        }).detach();
    } catch (const std::system_error&) {
        {
            std::lock_guard<std::mutex> guard(state->mu);
            state->pending = false;
            state->ready = false;
        }
        MessageBox(L"Could not start the background SMB directory check.",
                   L"Open Client folder", MB_ICONERROR);
    }
}

LRESULT CFServerDlg::OnAppClientFolderResult(WPARAM, LPARAM) {
    std::wstring unc;
    DWORD error = ERROR_SUCCESS;
    std::vector<std::pair<std::wstring, DWORD>> attempts;
    {
        std::lock_guard<std::mutex> guard(folderProbe_->mu);
        if (!folderProbe_->ready || !folderProbe_->alive) return 0;
        unc = folderProbe_->target;
        error = folderProbe_->error;
        attempts = std::move(folderProbe_->attempts);
        folderProbe_->ready = false;
        folderProbe_->pending = false;
    }
    if (error != ERROR_SUCCESS) {
        CStringW msg(L"Cannot access the Client's shared folder.\n\n");
        for (const auto& attempt : attempts) {
            CStringW line;
            line.Format(L"%s\nWindows error %lu: %s\n\n",
                        attempt.first.c_str(),
                        static_cast<unsigned long>(attempt.second),
                        ExplainNetworkError(attempt.second).c_str());
            msg += line;
        }
        msg += L"Check the Client's actual SMB share name, permissions, "
               L"network access and Windows firewall. FileSync will not "
               L"open Documents as fallback.";
        MessageBox(msg, L"Cannot access Client folder", MB_ICONWARNING);
        return 0;
    }

    // Open the folder ITSELF as the shell target. Do not invoke explorer.exe
    // with a command-line argument: that is the V8.6 Documents-fallback bug.
    SHELLEXECUTEINFOW launch{};
    launch.cbSize = sizeof(launch);
    launch.fMask = SEE_MASK_FLAG_NO_UI;
    launch.hwnd = GetSafeHwnd();
    launch.lpVerb = L"open";
    launch.lpFile = unc.c_str();
    launch.nShow = SW_SHOWNORMAL;
    if (!::ShellExecuteExW(&launch)) {
        const DWORD launchError = ::GetLastError();
        CStringW msg;
        msg.Format(L"Windows could not open this Client folder:\n\n%s\n\n"
                   L"Windows error %lu: %s",
                   unc.c_str(), static_cast<unsigned long>(launchError),
                   ExplainNetworkError(launchError).c_str());
        MessageBox(msg, L"Cannot open Client folder", MB_ICONWARNING);
    }
    return 0;
}

void CFServerDlg::OnNmDblClickClients(NMHDR* pNMHDR, LRESULT* pResult) {
    *pResult = 0;
    const auto* activation = reinterpret_cast<const NMITEMACTIVATE*>(pNMHDR);
    const int row = activation ? activation->iItem : -1;
    const auto& entries = clientPresence_.Entries();
    if (row < 0 || static_cast<size_t>(row) >= entries.size()) return;
    if (activation->iSubItem==LogicalColumn(2)) return; // NOTE is display-only.
    UINT hit = 0;
    listClients_.HitTest(activation->ptAction, &hit);
    // In full-row mode HitTest can return LVHT_ONITEM (all bits) over a subitem.
    if (activation->iSubItem==kIpColumn ||
        (activation->iSubItem==0 && (hit & LVHT_ONITEMSTATEICON))) return;
    const auto entry=entries[static_cast<size_t>(row)];
    if(source_notes::Diagnostic(entry.hostKey)){
        ShowSourceNote(entry);
        return;
    }
    OpenClientDataFolder(entry);
}

void CFServerDlg::OnNmDblClickTree(NMHDR*, LRESULT* pResult) {
    *pResult = 0;
    POINT cursor{};
    ::GetCursorPos(&cursor);
    treeFiles_.ScreenToClient(&cursor);
    UINT flags = 0;
    HTREEITEM node = treeFiles_.HitTest(CPoint(cursor), &flags);
    if (!node || node == treeRoot_ || !(flags & TVHT_ONITEM)) return;

    // The visible path contains the Client's original drive (e.g. D:),
    // which is not a valid ServerRoot component. Look up the separately
    // maintained physical mapping; never build filesystem paths from labels.
    // NEVER open the closest parent when a node has no physical mapping:
    // that incorrectly opens IP/D for every deeper Client folder.
    std::wstring relative;
    const auto mapped=treeStoragePaths_.find(node);
    if(mapped!=treeStoragePaths_.end()) relative=mapped->second;
    std::vector<std::wstring> segments;
    size_t cursorPosition=0;
    while(cursorPosition<relative.size()) {
        size_t end=relative.find(L'\\',cursorPosition);
        if(end==std::wstring::npos) end=relative.size();
        segments.push_back(relative.substr(cursorPosition,end-cursorPosition));
        cursorPosition=end+1;
    }
    if (!fsyn::ui_tree::BuildServerRelativePath(segments, relative)) {
        MessageBox(L"Invalid Server Tree path; folder was not opened.",
                   L"Open Server data folder", MB_ICONWARNING);
        return;
    }

    // The engine root is captured at Start. Never concatenate an untrusted
    // node directly with a drive path without canonical containment checks.
    // When stopped, use the currently configured root for browsing old data.
    CStringW configuredRoot;
    GetDlgItem(IDC_EDIT_ROOT)->GetWindowTextW(configuredRoot);
    const std::wstring serverRoot = running_ || scheduleWaiting_
        ? rootUtf16_ : std::wstring(static_cast<LPCWSTR>(configuredRoot));
    std::wstring serverPath;
    std::string reason;
    if (!fsyn::PathSanitizer::Validate(serverRoot, fsyn::WideToUtf8(relative),
                                       serverPath, &reason)) {
        CStringW message;
        message.Format(L"Invalid or unsafe path under ServerRoot.\n\nServerRoot: %s\nRelative: %s",
                       serverRoot.c_str(), relative.c_str());
        MessageBox(message, L"Open Server data folder", MB_ICONWARNING);
        return;
    }

    DWORD attrs = ::GetFileAttributesW(serverPath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        const DWORD code = ::GetLastError();
        CStringW message;
        message.Format(L"The data folder does not exist on the Server, or access was denied.\n\n"
                       L"Path: %s\nWindows error %lu: %s",
                       serverPath.c_str(), static_cast<unsigned long>(code),
                       ExplainNetworkError(code).c_str());
        MessageBox(message, L"Cannot open Server data folder", MB_ICONWARNING);
        return;
    }
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        // Tree can also contain file leaves. Open the containing directory,
        // never execute a data file merely because it was double-clicked.
        const auto lastSlash = serverPath.find_last_of(L"\\/");
        if (lastSlash == std::wstring::npos) return;
        serverPath.resize(lastSlash);
    }

    SHELLEXECUTEINFOW launch{};
    launch.cbSize = sizeof(launch);
    launch.fMask = SEE_MASK_FLAG_NO_UI;
    launch.hwnd = GetSafeHwnd();
    launch.lpVerb = L"open";
    launch.lpFile = serverPath.c_str();
    launch.nShow = SW_SHOWNORMAL;
    if (!::ShellExecuteExW(&launch)) {
        const DWORD code = ::GetLastError();
        CStringW message;
        message.Format(L"Cannot open Server data folder.\n\nPath: %s\nWindows error %lu: %s",
                       serverPath.c_str(), static_cast<unsigned long>(code),
                       ExplainNetworkError(code).c_str());
        MessageBox(message, L"Cannot open Server data folder", MB_ICONWARNING);
    }
}

void CFServerDlg::OnCancel() {
    OnClose();
}
