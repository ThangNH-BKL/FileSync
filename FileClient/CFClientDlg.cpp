#include "pch.h"
#include "CFClientDlg.h"
#include "resource.h"
#include "Util.h"
#include "DefaultTokenPolicy.h"
#include "WinSingleInstance.h"
#include "ClientServerIpPolicy.h"
#include "ServerLimitSettings.h"
#include "UiNetworkPath.h"
#include <afxlayout.h>
#include <shlobj.h>
#include <shellapi.h>
#include <system_error>
#include <string_view>
#include <utility>
#include <vector>
#include <thread>
#include <new>
#pragma comment(lib, "Shell32.lib")

static UINT WM_TASKBARCREATED = ::RegisterWindowMessageW(L"TaskbarCreated");
static UINT WM_INSTANCE_EXIT = fsyn::win_instance::ExitMessage();
static UINT WM_INSTANCE_OPEN = fsyn::win_instance::OpenMessage();
#define WM_TRAY_ICON (WM_APP + 500)
#define WM_TRAY_STARTUP (WM_APP + 501)
#define TRAY_CMD_OPEN 510
#define TRAY_CMD_TOGGLE 511
#define TRAY_CMD_EXIT 512

// Always resolve against FileClient.exe, never the current working directory.
static CStringW FileClientExecutableDirectory() {
    std::vector<wchar_t> buf(512);
    for (;;) {
        const DWORD count = ::GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (count == 0) return {};
        if (count < static_cast<DWORD>(buf.size())) {
            std::wstring full(buf.data(), count);
            const auto slash = full.find_last_of(L"\\/");
            return slash == std::wstring::npos ? CStringW() : CStringW(full.substr(0, slash).c_str());
        }
        if (buf.size() >= 32768) return {};
        buf.resize(buf.size() * 2);
    }
}

using namespace fsyn;

#define WM_APP_STATE_MSG  (WM_APP + 202)
#define WM_APP_CLIENT_STOP_COMPLETE (WM_APP + 204)
#define WM_APP_COPY_EXIT (WM_APP + 205)

struct ClientCopyExitNotice {
    fsyn::exe_copy::Record request;
    ULONGLONG receivedMs=0;
};

CFClientDlg::CFClientDlg(CWnd* pParent)
    : CDialogEx(IDD_FILECLIENT_DIALOG, pParent) {}

CFClientDlg::~CFClientDlg() {
    if (stopWorker_.joinable()) stopWorker_.join();
    if (engine_) { engine_->Stop(); engine_.reset(); }
}

void CFClientDlg::DoDataExchange(CDataExchange* pDX) {
    CDialogEx::DoDataExchange(pDX);
    DDX_Control(pDX, IDC_LIST_LOG, listLog_);
}

BEGIN_MESSAGE_MAP(CFClientDlg, CDialogEx)
    ON_BN_CLICKED(IDC_BTN_START, &CFClientDlg::OnBnClickedBtnStart)
    ON_BN_CLICKED(IDC_BTN_STOP, &CFClientDlg::OnBnClickedBtnStop)
    ON_BN_CLICKED(IDC_BTN_BROWSE, &CFClientDlg::OnBnClickedBtnBrowse)
    ON_WM_WINDOWPOSCHANGING()
    ON_WM_SYSCOMMAND()
    ON_WM_CLOSE()
    ON_WM_DESTROY()
    ON_WM_TIMER()
    ON_MESSAGE(WM_TRAY_ICON, &CFClientDlg::OnTrayIcon)
    ON_MESSAGE(WM_TRAY_STARTUP, &CFClientDlg::OnTrayStartup)
    ON_REGISTERED_MESSAGE(WM_INSTANCE_EXIT, &CFClientDlg::OnInstanceExit)
    ON_REGISTERED_MESSAGE(WM_INSTANCE_OPEN, &CFClientDlg::OnInstanceOpen)
    ON_REGISTERED_MESSAGE(WM_TASKBARCREATED, &CFClientDlg::OnTaskbarCreated)
    ON_MESSAGE(WM_APP_STATE_MSG, &CFClientDlg::OnAppState)
    ON_MESSAGE(WM_APP_CLIENT_STOP_COMPLETE, &CFClientDlg::OnStopComplete)
    ON_MESSAGE(WM_APP_COPY_EXIT, &CFClientDlg::OnCopyExit)
    ON_WM_CTLCOLOR()
    ON_WM_SETTINGCHANGE()
    ON_WM_GETMINMAXINFO()
    ON_BN_CLICKED(IDC_SHOW_TOKEN, &CFClientDlg::OnToggleToken)
END_MESSAGE_MAP()

BOOL CFClientDlg::OnInitDialog() {
    CDialogEx::OnInitDialog();
    appearance_.Apply(*this, IDC_STATIC_TITLE, {IDC_STATIC_LOG_HEADER, IDC_STATIC_STATUS});
    InitLayout();
    if (!fsyn::win_instance::ClientGuard().AttachWindow(GetSafeHwnd())) {
        MessageBox(L"Cannot register the single-instance window. Replacement may be unavailable.",
                   L"FileClient", MB_OK | MB_ICONWARNING);
    }
    listLog_.InitStorage(5000, 256);
    if(!copyGuard_.Init(static_cast<LPCWSTR>(FileClientExecutableDirectory()))) {
        MessageBox(L"Server is currently copying this Client EXE. Wait for the copy to finish before opening Client.",
                   L"FileClient",MB_OK|MB_ICONINFORMATION);
        EndDialog(IDCANCEL);return FALSE;
    }
    AppendLog(WideToUtf8(copyGuard_.Detail()));
    SetTimer(kLogTimerId, 250, nullptr); // Drain a bounded batch; no PostMessage storm.
    LoadSettings();
    EnableConfig(true);
    UpdateStatus(_T("Status: Idle"));
    InstallTrayIcon();
    // Defer auto-start and hiding until the dialog has finished initializing.
    PostMessage(WM_TRAY_STARTUP, 0, 0);
    return TRUE;
}

void CFClientDlg::InitLayout() {
    EnableDynamicLayout();
    if (auto* layout = GetDynamicLayout()) {
        using Layout = CMFCDynamicLayout;
        layout->AddItem(IDC_EDIT_WATCH, Layout::MoveNone(), Layout::SizeHorizontal(100));
        layout->AddItem(IDC_BTN_BROWSE, Layout::MoveHorizontal(100), Layout::SizeNone());
        layout->AddItem(IDC_STATIC_QUEUE, Layout::MoveNone(), Layout::SizeHorizontal(100));
        layout->AddItem(IDC_LIST_LOG, Layout::MoveNone(), Layout::SizeHorizontalAndVertical(100, 100));
        layout->AddItem(IDC_STATIC_STATUS, Layout::MoveVertical(100), Layout::SizeHorizontal(100));
    }
    CRect window;
    GetWindowRect(&window);
    RECT minArea{0, 0, 544, 186};
    CRect client;
    GetClientRect(&client);
    if (::MapDialogRect(GetSafeHwnd(), &minArea)) {
        minTrackSize_.cx = minArea.right + window.Width() - client.Width();
        minTrackSize_.cy = minArea.bottom + window.Height() - client.Height();
    }
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (::GetMonitorInfoW(::MonitorFromWindow(GetSafeHwnd(), MONITOR_DEFAULTTONEAREST), &monitor)) {
        const CRect work(monitor.rcWork);
        const int width = (std::min)(window.Width(), work.Width());
        const int height = (std::min)(window.Height(), work.Height());
        SetWindowPos(nullptr, work.left + (work.Width() - width) / 2,
            work.top + (work.Height() - height) / 2, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

void CFClientDlg::OnGetMinMaxInfo(MINMAXINFO* info) {
    CDialogEx::OnGetMinMaxInfo(info);
    if (minTrackSize_.cx > 0) info->ptMinTrackSize.x = minTrackSize_.cx;
    if (minTrackSize_.cy > 0) info->ptMinTrackSize.y = minTrackSize_.cy;
}

HBRUSH CFClientDlg::OnCtlColor(CDC* dc, CWnd* control, UINT type) {
    auto brush = CDialogEx::OnCtlColor(dc, control, type);
    if (type == CTLCOLOR_STATIC && control->IsWindowEnabled()) {
        const int id = control->GetDlgCtrlID();
        appearance_.ColorText(*dc, id == IDC_STATIC_TITLE || id == IDC_STATIC_STATUS);
    }
    return brush;
}

void CFClientDlg::OnSettingChange(UINT flags, LPCTSTR section) {
    CDialogEx::OnSettingChange(flags, section);
    appearance_.RefreshColors(*this);
}

void CFClientDlg::OnToggleToken() {
    fsyn::SetTokenVisible(*GetDlgItem(IDC_EDIT_TOKEN), IsDlgButtonChecked(IDC_SHOW_TOKEN) == BST_CHECKED);
}

void CFClientDlg::LoadSettings() {
    CWinApp* app = AfxGetApp();
    // An existing Registry profile overrides GetProfileString's default.
    // Resolve and persist the old localhost default before tray auto-start.
    const CStringW savedIp = app->GetProfileString(L"Client", L"ServerIp", L"");
    const CStringW resolvedIp(fsyn::client_server_ip::Resolve(
        static_cast<LPCWSTR>(savedIp)).c_str());
    GetDlgItem(IDC_EDIT_IP)->SetWindowTextW(resolvedIp);
    if (resolvedIp != savedIp) {
        if (!app->WriteProfileString(L"Client", L"ServerIp", resolvedIp)) {
            AppendLog("WARN: cannot save migrated ServerIp; using resolved IP for this session.");
        }
    }
    // Migrate ONLY the legacy 9000 value; preserve any explicit custom port.
    CStringW savedPort=app->GetProfileString(L"Client",L"Port",L"9797");
    savedPort.Trim();
    if(fsyn::instance_identity::MigrateLegacyClientPort(static_cast<LPCWSTR>(savedPort))) {
        savedPort=L"9797";
        app->WriteProfileString(L"Client",L"Port",savedPort);
    }
    GetDlgItem(IDC_EDIT_PORT)->SetWindowTextW(savedPort);
    // Explicit requirement: default to the directory containing FileClient.exe
    // every time the application starts. Browse remains an optional session override.
    CStringW exeDir = FileClientExecutableDirectory();
    GetDlgItem(IDC_EDIT_WATCH)->SetWindowTextW(exeDir.IsEmpty()
        ? app->GetProfileString(L"Client", L"WatchRoot", L"") : exeDir);
    // Migrate the legacy default before automatic startup; preserve custom tokens.
    const CStringW savedToken = app->GetProfileString(L"Client", L"Token", L"");
    const CStringW resolvedToken(fsyn::default_token::Resolve(
        static_cast<LPCWSTR>(savedToken)).c_str());
    GetDlgItem(IDC_EDIT_TOKEN)->SetWindowTextW(resolvedToken);
    if (resolvedToken != savedToken) {
        if (!app->WriteProfileString(L"Client", L"Token", resolvedToken)) {
            AppendLog("WARN: cannot save migrated Token; using resolved token for this session.");
        }
    }
}

void CFClientDlg::SaveSettings() {
    CWinApp* app = AfxGetApp();
    CString s;
    GetDlgItem(IDC_EDIT_IP)->GetWindowTextW(s);      app->WriteProfileString(L"Client", L"ServerIp", s);
    GetDlgItem(IDC_EDIT_PORT)->GetWindowTextW(s);    app->WriteProfileString(L"Client", L"Port", s);
    GetDlgItem(IDC_EDIT_WATCH)->GetWindowTextW(s);   app->WriteProfileString(L"Client", L"WatchRoot", s);
    GetDlgItem(IDC_EDIT_TOKEN)->GetWindowTextW(s);   app->WriteProfileString(L"Client", L"Token", s);
}

void CFClientDlg::EnableConfig(bool enabled) {
    GetDlgItem(IDC_EDIT_IP)->EnableWindow(enabled);
    GetDlgItem(IDC_EDIT_PORT)->EnableWindow(enabled);
    GetDlgItem(IDC_EDIT_WATCH)->EnableWindow(enabled);
    GetDlgItem(IDC_EDIT_TOKEN)->EnableWindow(enabled);
    GetDlgItem(IDC_BTN_BROWSE)->EnableWindow(enabled);
    GetDlgItem(IDC_BTN_START)->EnableWindow(enabled);
    GetDlgItem(IDC_BTN_STOP)->EnableWindow(!enabled);
}

void CFClientDlg::UpdateStatus(const CString& s) {
    SetDlgItemText(IDC_STATIC_STATUS, s);
}

void CFClientDlg::AppendLog(const std::string& line) {
    listLog_.Append(line);
}

void CFClientDlg::OnBnClickedBtnBrowse() {
    BROWSEINFOW bi{};
    bi.lpszTitle = L"Chọn thư mục theo dõi";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
    if (pidl) {
        wchar_t path[MAX_PATH] = { 0 };
        if (SHGetPathFromIDListW(pidl, path)) {
            GetDlgItem(IDC_EDIT_WATCH)->SetWindowTextW(path);
        }
        CoTaskMemFree(pidl);
    }
}

void CFClientDlg::OnBnClickedBtnStart() {
    if (running_ || stopping_ || exiting_) return;

    CString sIp, sPort, sWatch, sToken;
    GetDlgItem(IDC_EDIT_IP)->GetWindowTextW(sIp);
    GetDlgItem(IDC_EDIT_PORT)->GetWindowTextW(sPort);
    GetDlgItem(IDC_EDIT_WATCH)->GetWindowTextW(sWatch);
    GetDlgItem(IDC_EDIT_TOKEN)->GetWindowTextW(sToken);

    sIp.Trim();
    if (!fsyn::ui_path::IsIpv4(std::wstring_view(sIp.GetString(), sIp.GetLength()))) {
        MessageBox(L"Nhập địa chỉ IPv4 của máy chủ, ví dụ 192.168.1.10.", L"Địa chỉ máy chủ", MB_ICONERROR);
        GetDlgItem(IDC_EDIT_IP)->SetFocus();
        return;
    }
    if (sWatch.IsEmpty()) {
        MessageBox(L"Vui lòng chọn thư mục theo dõi.", L"Lỗi", MB_ICONERROR);
        return;
    }
    DWORD attr = GetFileAttributesW(sWatch);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        MessageBox(L"Thư mục theo dõi không tồn tại.", L"Lỗi", MB_ICONERROR);
        return;
    }
    unsigned port = 0;
    if (!fsyn::ui_server_limits::Parse(sPort.GetString(), 1, 65535, port)) {
        MessageBox(L"Port phải là số nguyên từ 1 đến 65535.", L"Cổng kết nối", MB_ICONERROR);
        GetDlgItem(IDC_EDIT_PORT)->SetFocus();
        return;
    }
    if (sToken.IsEmpty()) {
        MessageBox(L"Token không được rỗng.", L"Lỗi", MB_ICONERROR);
        return;
    }

    ClientEngine::Config cfg;
    cfg.serverIp        = std::string(CStringA(sIp).GetString());
    cfg.port            = static_cast<uint16_t>(port);
    cfg.watchRootUtf16  = (LPCWSTR)sWatch;
    cfg.token           = std::string(CStringA(sToken).GetString());
    // hostname rỗng → ClientEngine tự lấy GetLocalHostname()

    SaveSettings();

    engine_ = std::make_unique<ClientEngine>(cfg, this);
    if (!engine_->Start()) {
        MessageBox(L"Không khởi động được client. Xem log.", L"Lỗi", MB_ICONERROR);
        lastStopHealthy_=engine_->LastDurableStopHealthy();
        engine_.reset();
        return;
    }

    running_ = true;
    lastStopHealthy_=false; // only completed Stop can publish a clean receipt
    EnableConfig(false);
    UpdateStatus(_T("Status: Connecting..."));
    AppendLog("Client started.");
}

void CFClientDlg::OnBnClickedBtnStop() {
    if (stopping_ || !running_) return;
    const HWND hwnd = GetSafeHwnd();
    const char* reason = exiting_ ? exitReason_ : "Stop button/tray";
    try {
        stopWorker_ = std::thread([engine = engine_.get(), hwnd, reason] {
            engine->Stop(reason);
            ::PostMessageW(hwnd, WM_APP_CLIENT_STOP_COMPLETE, engine->LastDurableStopHealthy(), 0);
        });
    } catch (const std::system_error&) {
        if (copyExit_) copyGuard_.CancelAccepted();
        copyExit_ = false;
        exiting_ = false;
        UpdateStatus(L"Status: Cannot start shutdown. Try Stop or Exit again.");
        AppendLog("Client stop failed: could not start the shutdown worker.");
        ShowMainWindow();
        return;
    }
    stopping_ = true;
    running_ = false;
    EnableConfig(false);
    UpdateStatus(_T("Status: Stopping..."));
    AppendLog("Client stop requested.");
}

void CFClientDlg::OnWindowPosChanging(WINDOWPOS* lpwndpos) {
    // MFC DoModal may show a new dialog after WM_INITDIALOG. Block that
    // initial show while the tray icon is installed; no brief flashing window.
    if (trayInstalled_ && !allowDialogVisible_ && (lpwndpos->flags & SWP_SHOWWINDOW)) {
        lpwndpos->flags &= ~SWP_SHOWWINDOW;
        lpwndpos->flags |= SWP_HIDEWINDOW;
    }
    CDialogEx::OnWindowPosChanging(lpwndpos);
}

LRESULT CFClientDlg::OnStopComplete(WPARAM healthy, LPARAM) {
    if (!stopWorker_.joinable()) return 0;
    stopWorker_.join();
    engine_.reset();
    stopping_ = false;
    lastStopHealthy_=healthy!=0;
    AppendLog("Client stopped.");
    EnableConfig(true);
    UpdateStatus(_T("Status: Stopped"));
    if (exiting_) FinishExit();
    return 0;
}

void CFClientDlg::OnSysCommand(UINT command, LPARAM parameter) {
    if ((command & 0xFFF0) == SC_CLOSE) {
        OnClose();
        return;
    }
    CDialogEx::OnSysCommand(command, parameter);
}

void CFClientDlg::OnClose() {
    if (exiting_) return;
    InstallTrayIcon();
    allowDialogVisible_ = !trayInstalled_;
    ShowWindow(trayInstalled_ ? SW_HIDE : SW_MINIMIZE);
}

void CFClientDlg::FinishExit() {
    if (!CompleteExitForCopy()) return;
    RemoveTrayIcon();
    // Exit may finish while handling a worker or tray message. EndDialog
    // explicitly ends DoModal so Windows releases the process's copy guard.
    EndDialog(IDCANCEL);
}

void CFClientDlg::OnDestroy() {
    fsyn::win_instance::ClientGuard().DetachWindow(GetSafeHwnd());
    KillTimer(kLogTimerId);
    RemoveTrayIcon();
    CDialogEx::OnDestroy();
}

void CFClientDlg::InstallTrayIcon() {
    if (trayInstalled_) return;
    trayIcon_ = {};
    trayIcon_.cbSize = sizeof(trayIcon_);
    trayIcon_.hWnd = GetSafeHwnd();
    trayIcon_.uID = 1;
    trayIcon_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    trayIcon_.uCallbackMessage = WM_TRAY_ICON;
    trayIcon_.hIcon = ::LoadIconW(nullptr, IDI_INFORMATION);
    wcscpy_s(trayIcon_.szTip, _countof(trayIcon_.szTip), L"FileClient - FileSync");
    trayInstalled_ = Shell_NotifyIconW(NIM_ADD, &trayIcon_) != FALSE;
    if (trayInstalled_) {
        trayIcon_.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &trayIcon_);
    }
}

void CFClientDlg::RemoveTrayIcon() {
    if (trayInstalled_) {
        Shell_NotifyIconW(NIM_DELETE, &trayIcon_);
        trayInstalled_ = false;
    }
}

void CFClientDlg::ShowMainWindow() {
    allowDialogVisible_ = true;
    ShowWindow(SW_SHOW);
    ShowWindow(SW_RESTORE);
    SetForegroundWindow();
}

bool CFClientDlg::CompleteExitForCopy() {
    const bool stopped=copyGuard_.MarkStopped(lastStopHealthy_);
    if(copyExit_&&!stopped) {
        // Keep the process present if safe stop cannot be established. The
        // Server times out and leaves the existing EXE untouched.
        copyGuard_.CancelAccepted();
        copyExit_=false;exiting_=false;exitReason_="explicit exit";
        AppendLog("COPY EXE CANCELLED: durable stop or clean-stop receipt failed; existing EXE must not be replaced.");
        InstallTrayIcon();ShowMainWindow();
        return false;
    }
    return true;
}

void CFClientDlg::ExitApplication(const char* reason) {
    if (exiting_) return;
    exiting_ = true;
    exitReason_ = reason;
    if (running_) OnBnClickedBtnStop();
    else if (!stopping_) FinishExit();
}

void CFClientDlg::OnClientExitForCopy(const fsyn::exe_copy::Record& request) {
    auto notice=new(std::nothrow) ClientCopyExitNotice{request,GetTickCount64()};
    if(notice&&!PostMessage(WM_APP_COPY_EXIT,0,reinterpret_cast<LPARAM>(notice)))delete notice;
}

LRESULT CFClientDlg::OnCopyExit(WPARAM, LPARAM payload) {
    std::unique_ptr<ClientCopyExitNotice> notice(reinterpret_cast<ClientCopyExitNotice*>(payload));
    if (!notice || exiting_ ||
        !fsyn::exe_copy::LocalRequestFresh(notice->receivedMs, GetTickCount64())) return 0;

    CStringW watch;
    GetDlgItem(IDC_EDIT_WATCH)->GetWindowTextW(watch);
    if (!copyGuard_.Accept(notice->request, watch.GetString())) {
        AppendLog("COPY EXE: ignored stale or mismatched Exit request.");
        return 0;
    }
    copyExit_ = true;
    AppendLog("COPY EXE: Server requested a normal Exit; waiting for the durable queue to stop.");
    ExitApplication("Server copy EXE");
    return 0;
}

LRESULT CFClientDlg::OnInstanceExit(WPARAM, LPARAM) {
    ExitApplication("instance exit request");
    return 0;
}

LRESULT CFClientDlg::OnInstanceOpen(WPARAM, LPARAM) {
    if (!exiting_) ShowMainWindow();
    return 0;
}

void CFClientDlg::ShowTrayMenu() {
    CMenu menu;
    if (!menu.CreatePopupMenu()) return;
    menu.AppendMenuW(MF_STRING, TRAY_CMD_OPEN, L"Open " L"FileClient");
    menu.AppendMenuW(MF_STRING, TRAY_CMD_TOGGLE, running_ ? L"Stop sync" : L"Start sync");
    menu.AppendMenuW(MF_SEPARATOR);
    menu.AppendMenuW(MF_STRING, TRAY_CMD_EXIT, L"Exit");
    POINT pt{};
    ::GetCursorPos(&pt);
    SetForegroundWindow();
    UINT cmd = menu.TrackPopupMenu(TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                                   pt.x, pt.y, this);
    if (cmd == TRAY_CMD_OPEN) ShowMainWindow();
    else if (cmd == TRAY_CMD_TOGGLE) {
        if (running_) OnBnClickedBtnStop();
        else OnBnClickedBtnStart();
    } else if (cmd == TRAY_CMD_EXIT) ExitApplication("tray exit");
}

LRESULT CFClientDlg::OnTrayIcon(WPARAM, LPARAM lp) {
    // NOTIFYICON_VERSION_4 delivers the mouse event in LOWORD(lParam).
    const UINT eventCode = LOWORD(static_cast<DWORD_PTR>(lp));
    if (eventCode == WM_LBUTTONDBLCLK || eventCode == NIN_SELECT || eventCode == NIN_KEYSELECT)
        ShowMainWindow();
    else if (eventCode == WM_RBUTTONUP || eventCode == WM_CONTEXTMENU)
        ShowTrayMenu();
    return 0;
}

LRESULT CFClientDlg::OnTrayStartup(WPARAM, LPARAM) {
    // Hide the window and start synchronization using saved settings.
    if (trayInstalled_ && !allowDialogVisible_) {
        allowDialogVisible_ = false;
        ShowWindow(SW_HIDE);
    } else {
        // Don't strand a hidden process if Windows notification area failed.
        ShowMainWindow();
    }
    OnBnClickedBtnStart();
    return 0;
}

LRESULT CFClientDlg::OnTaskbarCreated(WPARAM, LPARAM) {
    // Windows Explorer can restart; recreate our icon in the new tray.
    trayInstalled_ = false;
    InstallTrayIcon();
    return 0;
}

// ---------- IUiCallbacks (worker thread) ----------
void CFClientDlg::OnLog(LogLevel, const std::string& line) {
    if (!::IsWindow(GetSafeHwnd())) return;
    std::lock_guard<std::mutex> guard(logQueueMu_);
    // Bound UI memory; Logger still records warnings/errors on disk.
    if (logQueue_.size() >= 10000) logQueue_.pop_front();
    logQueue_.push_back(line);
}

void CFClientDlg::OnTimer(UINT_PTR nIDEvent) {
    if (nIDEvent == kLogTimerId) {
        std::deque<std::string> batch;
        {
            std::lock_guard<std::mutex> guard(logQueueMu_);
            for (size_t i = 0; i < 100 && !logQueue_.empty(); ++i) {
                batch.push_back(std::move(logQueue_.front()));
                logQueue_.pop_front();
            }
        }
        listLog_.Append(batch);
        CStringW txt = L"WAL pending: --";
        if (engine_) {
            const auto q = engine_->GetQueueStatus();
            txt.Format(L"WAL: %llu (%llu MiB) | Hot/RAM: %llu | Retry pending: %llu | Oldest: %llus | Attempts: %llu | %s",
                static_cast<unsigned long long>(q.wal),static_cast<unsigned long long>(q.walBytes/(1024*1024)),static_cast<unsigned long long>(q.ram),
                static_cast<unsigned long long>(q.deferred),static_cast<unsigned long long>(q.oldestSeconds),
                static_cast<unsigned long long>(q.retries),q.walHealthy?L"OK":(q.walPressure?L"PRESSURE":L"RECOVERY"));
            if (running_ && !engine_->IsWatcherMonitoring()) txt.Insert(0, L"Folder watch: RECOVERING | ");
        }
        if (txt != queueLabel_) {
            queueLabel_ = txt;
            SetDlgItemTextW(IDC_STATIC_QUEUE, queueLabel_);
        }
        return;
    }
    CDialogEx::OnTimer(nIDEvent);
}

void CFClientDlg::OnConnState(ConnStateUi state) {
    if (!::IsWindow(GetSafeHwnd())) return;
    PostMessage(WM_APP_STATE_MSG, (WPARAM)state, 0);
}

// ---------- Handlers UI ----------
LRESULT CFClientDlg::OnAppState(WPARAM wp, LPARAM) {
    ConnStateUi s = (ConnStateUi)wp;
    CString txt;
    switch (s) {
        case ConnStateUi::Idle:          txt = L"Status: Idle"; break;
        case ConnStateUi::Connecting:    txt = L"Status: Connecting..."; break;
        case ConnStateUi::Syncing:       txt = L"Status: Syncing..."; break;
        case ConnStateUi::ConnectedIdle: txt = L"Status: Connected"; break;
        case ConnStateUi::ReconnectWait: txt = L"Status: Reconnecting (backoff)..."; break;
        case ConnStateUi::AuthFail:      txt = L"Status: Auth failed - kiểm tra token"; break;
        case ConnStateUi::Stopping:      txt = L"Status: Stopping..."; break;
    }
    UpdateStatus(txt);
    return 0;
}

void CFClientDlg::OnCancel() {
    OnClose();
}
