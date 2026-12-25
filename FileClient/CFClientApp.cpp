#include "pch.h"
#include "CFClientApp.h"
#include "CFClientDlg.h"
#include "ClientVisuals.h"
#include "ClientService.h"
#include "ManagedUpdateAgent.h"
#include "ServiceInstaller.h"
#include "../FileSyncManager/ManagerHost.h"
#include "WinSingleInstance.h"
#include <afxcmn.h>
#include <afxdlgs.h>
#include <shellapi.h>
#include <thread>
#include <algorithm>
#include <future>
#include <unordered_set>

#ifdef _DEBUG
#define new DEBUG_NEW
#endif

BEGIN_MESSAGE_MAP(CFClientApp, CWinApp)
END_MESSAGE_MAP()

namespace {
using fsyn::client_service::SourceStatus;
using fsyn::service_installer::ManagerAction;
constexpr UINT ServiceTrayMessage = WM_APP + 510;
constexpr UINT TrayOpen = 1, TrayExit = 2;
UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
UINT controllerOpen = fsyn::win_instance::OpenMessage();

enum class ServiceAction { Start, Stop };

class ServicePasswordDialog final : public CDialogEx {
public:
    ServicePasswordDialog(CWnd* parent, ServiceAction action, const std::vector<std::wstring>& ids)
        : CDialogEx(IDD_EXIT_PASSWORD, parent), action_(action), ids_(ids) {}
private:
    BOOL OnInitDialog() override {
        CDialogEx::OnInitDialog();
        fsyn::client_ui::Form(*this);
        GetDlgItem(IDC_EXIT_PASSWORD)->SendMessage(EM_LIMITTEXT, 128);
        const bool start = action_ == ServiceAction::Start;
        SetWindowTextW(start ? L"Start source services" : L"Stop source services");
        SetDlgItemTextW(IDOK, start ? L"Start" : L"Stop");
        CStringW prompt;
        prompt.Format(L"Enter the password for %zu source service(s).", ids_.size());
        SetDlgItemTextW(IDC_EXIT_PASSWORD_MESSAGE, prompt);
        return TRUE;
    }

    void OnOK() override {
        wchar_t password[129]{};
        const int length = GetDlgItemTextW(IDC_EXIT_PASSWORD, password, _countof(password));
        SetDlgItemTextW(IDC_EXIT_PASSWORD, L"");
        const std::wstring_view value{password, static_cast<size_t>(length)};
        const DWORD error = action_ == ServiceAction::Start ? fsyn::client_service::RequestStart(value, ids_) :
            fsyn::client_service::RequestStop(value, ids_);
        SecureZeroMemory(password, sizeof(password));
        if (error == ERROR_SUCCESS) {
            CDialogEx::OnOK();
            return;
        }
        CStringW message;
        if (error == ERROR_INVALID_PASSWORD) message = L"Incorrect password.";
        else if (error == ERROR_ACCESS_DENIED && action_ == ServiceAction::Start)
            message = L"To start a stopped service, open Control as administrator.";
        else if (error == ERROR_BUSY) message = L"Another service request is in progress.";
        else if (error == ERROR_NOT_FOUND) message = L"The selected folders have changed. Cancel and select again.";
        else message.Format(L"Request failed (Windows error %lu).", error);
        SetDlgItemTextW(IDC_EXIT_PASSWORD_MESSAGE, message);
        GetDlgItem(IDC_EXIT_PASSWORD)->SetFocus();
    }
    ServiceAction action_;
    const std::vector<std::wstring>& ids_;
};

struct ControllerSnapshot {
    DWORD listError = ERROR_SUCCESS;
    std::vector<SourceStatus> sources;
    std::vector<std::wstring> managerLabels;
};

// Query the shared service only once per refresh. A registered source can
// have a stopped Manager even while its own Client continues to synchronize.
std::wstring ManagerServiceLabel() {
    using ScHandle = std::unique_ptr<SC_HANDLE__, decltype(&CloseServiceHandle)>;
    const ScHandle scm(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT), CloseServiceHandle);
    if (!scm) return L"Unknown (" + std::to_wstring(GetLastError()) + L")";
    const ScHandle manager(OpenServiceW(scm.get(), L"FileSyncManager", SERVICE_QUERY_STATUS), CloseServiceHandle);
    if (!manager) {
        const auto error = GetLastError();
        if (error == ERROR_SERVICE_DOES_NOT_EXIST) return L"Service missing";
        return L"Unknown (" + std::to_wstring(error) + L")";
    }
    SERVICE_STATUS status{};
    if (!QueryServiceStatus(manager.get(), &status)) return L"Unknown (" + std::to_wstring(GetLastError()) + L")";
    switch (status.dwCurrentState) {
    case SERVICE_RUNNING: return L"Enabled / Running";
    case SERVICE_STOPPED: return L"Enabled / Stopped";
    case SERVICE_START_PENDING: return L"Starting...";
    case SERVICE_STOP_PENDING: return L"Stopping...";
    case SERVICE_PAUSED: return L"Paused";
    default: return L"Changing...";
    }
}

ControllerSnapshot QueryControllerSnapshot() {
    ControllerSnapshot snapshot;
    snapshot.listError = fsyn::client_service::ListSources(snapshot.sources);
    if (snapshot.listError != ERROR_SUCCESS || snapshot.sources.empty()) return snapshot;
    const auto manager = ManagerServiceLabel();
    for (const auto& source : snapshot.sources) {
        bool enabled = false;
        const auto error = fsyn::service_installer::ReadManagerRegistration(source.id, enabled);
        if (error) snapshot.managerLabels.push_back(L"Unknown (" + std::to_wstring(error) + L")");
        else snapshot.managerLabels.push_back(enabled ? manager : L"Not enabled");
    }
    return snapshot;
}

CStringW SourceLabel(const SourceStatus& source) {
    if (source.state == fsyn::ConnStateUi::Stopping || (!source.enabled && source.running))
        return L"Stopping...";
    if (source.error != ERROR_SUCCESS) {
        CStringW text;
        text.Format(L"Error %lu", source.error);
        return text;
    }
    if (!source.enabled) return L"Stopped";
    if (!source.running) return L"Starting...";
    switch (source.state) {
    case fsyn::ConnStateUi::Connecting: return L"Connecting...";
    case fsyn::ConnStateUi::Syncing: return L"Synchronizing";
    case fsyn::ConnStateUi::ConnectedIdle: return L"Connected";
    case fsyn::ConnStateUi::ReconnectWait: return L"Reconnecting...";
    case fsyn::ConnStateUi::AuthFail: return L"Authentication failed";
    default: return L"Waiting";
    }
}

class ServiceControlDialog final : public CDialogEx {
public:
    ServiceControlDialog(fsyn::win_instance::Guard& guard, const std::wstring& directory)
        : CDialogEx(IDD_CLIENT_SERVICE), guard_(guard), directory_(directory) {}
private:
    BOOL OnInitDialog() override {
        CDialogEx::OnInitDialog();
        guard_.AttachWindow(GetSafeHwnd());
        // Only permit raising the window across UAC integrity levels.
        // Start/Stop and Exit remain subject to their normal authorization.
        if (controllerOpen) ChangeWindowMessageFilterEx(GetSafeHwnd(), controllerOpen, MSGFLT_ALLOW, nullptr);
        sources_.SubclassDlgItem(IDC_SERVICE_SOURCES, this);
        if (fsyn::service_installer::FolderService) {
            GetDlgItem(IDC_SERVICE_COPY_EXE)->ShowWindow(SW_HIDE);
            GetDlgItem(IDC_SERVICE_COPY_FOLDERS)->ShowWindow(SW_HIDE);
            // In the folder-only build the two Manager actions share this row.
            CRect left(22, 40, 268, 61), right(276, 40, 522, 61);
            ::MapDialogRect(m_hWnd, &left);
            ::MapDialogRect(m_hWnd, &right);
            GetDlgItem(IDC_SERVICE_CHECK_MANAGER)->MoveWindow(left);
            GetDlgItem(IDC_SERVICE_MANAGER)->MoveWindow(right);
        }
        sources_.SetExtendedStyle(LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT |
            LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
        CRect area;
        sources_.GetClientRect(&area);
        const int stateWidth = area.Width() / 6;
        const int serverWidth = area.Width() / 5;
        const int managerWidth = area.Width() / 6;
        sources_.InsertColumn(0, L"Watch folder", LVCFMT_LEFT,
            area.Width() - stateWidth - serverWidth - managerWidth - GetSystemMetrics(SM_CXVSCROLL));
        sources_.InsertColumn(1, L"Server", LVCFMT_LEFT, serverWidth);
        sources_.InsertColumn(2, L"Client status", LVCFMT_LEFT, stateWidth);
        sources_.InsertColumn(3, L"Manager", LVCFMT_LEFT, managerWidth);
        auto& surface = fsyn::fluent::Install(*this, IDC_SERVICE_START_SELECTED);
        surface.Title(IDC_STATIC_TITLE);
        surface.Heading(IDC_SOURCES_HEADING);
        surface.Subtle(IDC_SOURCES_HINT);
        surface.List(IDC_SERVICE_SOURCES);
        fsyn::client_ui::TwoCards(*this, surface, 69);
        UpdateActions();
        InstallTray();
        BeginRefresh();
        SetTimer(1, 500, nullptr);
        return TRUE;
    }

    void InstallTray() {
        tray_ = {};
        tray_.cbSize = sizeof(tray_);
        tray_.hWnd = GetSafeHwnd();
        tray_.uID = 1;
        tray_.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
        tray_.uCallbackMessage = ServiceTrayMessage;
        tray_.hIcon = ::LoadIconW(nullptr, IDI_INFORMATION);
        wcscpy_s(tray_.szTip, L"FileSync Client Service");
        trayInstalled_ = Shell_NotifyIconW(NIM_ADD, &tray_) != FALSE;
        if (trayInstalled_) {
            tray_.uVersion = NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION, &tray_);
        }
    }

    afx_msg LRESULT OnOpenController(WPARAM, LPARAM) {
        if (closing_) return 0;
        ShowWindow(SW_RESTORE);
        SetForegroundWindow();
        return 0;
    }

    afx_msg LRESULT OnTray(WPARAM, LPARAM parameter) {
        const UINT event = LOWORD(parameter);
        if (event == NIN_SELECT || event == NIN_KEYSELECT || event == WM_LBUTTONDBLCLK)
            return OnOpenController(0, 0);
        if (event != WM_CONTEXTMENU && event != WM_RBUTTONUP) return 0;
        POINT anchor{};
        ::GetCursorPos(&anchor);
        CMenu menu;
        if (!menu.CreatePopupMenu()) return 0;
        menu.AppendMenu(MF_STRING, TrayOpen, L"Open FileSync Client");
        menu.SetDefaultItem(TrayOpen);
        const bool canExit = !passwordDialog_ && GetDlgItem(IDC_SERVICE_EXIT)->IsWindowEnabled() != FALSE;
        menu.AppendMenu(MF_STRING | (canExit ? 0 : MF_GRAYED), TrayExit, L"Exit Control");
        SetForegroundWindow();
        const auto command = ::TrackPopupMenu(menu.GetSafeHmenu(), TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
            anchor.x, anchor.y, 0, GetSafeHwnd(), nullptr);
        if (closing_ || !::IsWindow(GetSafeHwnd())) return 0;
        PostMessage(WM_NULL);
        if (command == TrayOpen) OnOpenController(0, 0);
        else if (command == TrayExit) {
            OnOpenController(0, 0);
            OnExit();
        } else Shell_NotifyIconW(NIM_SETFOCUS, &tray_);
        return 0;
    }

    afx_msg LRESULT OnTaskbarCreated(WPARAM, LPARAM) {
        InstallTray();
        if (!trayInstalled_) OnOpenController(0, 0);
        return 0;
    }

    afx_msg void OnDestroy() {
        KillTimer(1);
        if (managerJob_) CloseHandle(managerJob_);
        if (trayInstalled_) Shell_NotifyIconW(NIM_DELETE, &tray_);
        guard_.DetachWindow(GetSafeHwnd());
        CDialogEx::OnDestroy();
    }

    void CloseController() {
        closing_ = true;
        ::EndMenu();
        if (passwordDialog_) passwordDialog_->EndDialog(IDCANCEL);
        else if (detailsDialog_) detailsDialog_->EndDialog(IDCANCEL);
        else EndDialog(IDCANCEL);
    }

    void BeginRefresh() {
        if (closing_ || snapshot_.valid()) return;
        try {
            std::packaged_task<ControllerSnapshot()> query(QueryControllerSnapshot);
            auto result = query.get_future();
            std::thread(std::move(query)).detach();
            snapshot_ = std::move(result);
        } catch (...) {
            SetDlgItemTextW(IDC_STATIC_STATUS, L"Cannot start a service status request.");
        }
    }

    void ApplySources(std::vector<SourceStatus> next, const std::vector<std::wstring>& managerLabels) {
        const bool rebuild = !std::equal(rows_.begin(), rows_.end(), next.begin(), next.end(),
            [](const SourceStatus& a, const SourceStatus& b) { return a.id == b.id; });
        updatingRows_ = true;
        if (rebuild) {
            std::unordered_set<std::wstring> checked;
            std::wstring focused;
            for (int row = 0; row < sources_.GetItemCount(); ++row) {
                if (sources_.GetCheck(row)) checked.insert(rows_[row].id);
                if (sources_.GetItemState(row, LVIS_FOCUSED)) focused = rows_[row].id;
            }
            sources_.SetRedraw(FALSE);
            sources_.DeleteAllItems();
            for (const auto& item : next) {
                const int row = sources_.InsertItem(sources_.GetItemCount(), item.watchRoot.c_str());
                if (row < 0) break;
                sources_.SetCheck(row, checked.count(item.id) != 0);
                if (item.id == focused)
                    sources_.SetItemState(row, LVIS_FOCUSED | LVIS_SELECTED, LVIS_FOCUSED | LVIS_SELECTED);
            }
            next.resize(sources_.GetItemCount());
        }
        rows_ = std::move(next);
        for (int row = 0; row < sources_.GetItemCount(); ++row) {
            const auto& item = rows_[row];
            const auto state = SourceLabel(item);
            CStringW server;
            if (!item.serverIp.empty()) server = (item.serverIp + L":" + std::to_wstring(item.port)).c_str();
            if (sources_.GetItemText(row, 0) != item.watchRoot.c_str())
                sources_.SetItemText(row, 0, item.watchRoot.c_str());
            if (sources_.GetItemText(row, 1) != server) sources_.SetItemText(row, 1, server);
            if (sources_.GetItemText(row, 2) != state) sources_.SetItemText(row, 2, state);
            if (sources_.GetItemText(row, 3) != managerLabels[row].c_str())
                sources_.SetItemText(row, 3, managerLabels[row].c_str());
        }
        if (rebuild) {
            sources_.SetRedraw(TRUE);
            sources_.Invalidate(FALSE);
        }
        updatingRows_ = false;
    }

    static bool CanStart(const SourceStatus& source) {
        return (!source.enabled || !source.running) && source.state != fsyn::ConnStateUi::Stopping;
    }

    static bool CanStop(const SourceStatus& source) {
        return source.enabled && source.state != fsyn::ConnStateUi::Stopping;
    }

    void UpdateActions() {
        int selected = 0;
        bool startSelected = false, stopSelected = false, stopAll = false;
        for (int row = 0; row < sources_.GetItemCount(); ++row) {
            stopAll = stopAll || CanStop(rows_[row]);
            if (!sources_.GetCheck(row)) continue;
            ++selected;
            startSelected = startSelected || CanStart(rows_[row]);
            stopSelected = stopSelected || CanStop(rows_[row]);
        }
        CheckDlgButton(IDC_SERVICE_SELECT_ALL, selected == 0 ? BST_UNCHECKED :
            selected == sources_.GetItemCount() ? BST_CHECKED : BST_INDETERMINATE);
        GetDlgItem(IDC_SERVICE_SELECT_ALL)->EnableWindow(!rows_.empty());
        const bool ready = listAvailable_ && !managerJob_;
        GetDlgItem(IDC_SERVICE_CHECK_MANAGER)->EnableWindow(ready && selected > 0);
        GetDlgItem(IDC_SERVICE_MANAGER)->EnableWindow(ready && selected > 0);
        GetDlgItem(IDC_SERVICE_START_SELECTED)->EnableWindow(ready && startSelected);
        GetDlgItem(IDC_SERVICE_STOP_SELECTED)->EnableWindow(ready && stopSelected);
        GetDlgItem(IDC_BTN_START)->EnableWindow(ready && stopAll);
        GetDlgItem(IDC_SERVICE_COPY_EXE)->EnableWindow(!managerJob_);
        GetDlgItem(IDC_SERVICE_COPY_FOLDERS)->EnableWindow(!managerJob_);
    }

    void RunManager(ManagerAction action) {
        if (!listAvailable_ || closing_ || managerJob_ || passwordDialog_ || detailsDialog_) return;
        std::wstring ids;
        for (int i = 0; i < sources_.GetItemCount(); ++i) {
            if (!sources_.GetCheck(i)) continue;
            if (!ids.empty()) ids += L",";
            ids += rows_[i].id;
        }
        if (ids.empty()) return;
        managerJob_ = fsyn::service_installer::ManageSelected(GetSafeHwnd(), ids, action);
        UpdateActions();
    }
    afx_msg void OnEnableManager() { RunManager(ManagerAction::Enable); }
    afx_msg void OnCheckManager() { RunManager(ManagerAction::CheckOnly); }
    void ApplySnapshot(ControllerSnapshot snapshot) {
        if (closing_) return;
        if (fsyn::client_service::CopyBlocksController(directory_)) {
            // Snapshot/probe also takes the guard briefly. Close only when the
            // exclusive claim persists. The copy waits for the executable to
            // be released even after the service's clean stop.
            if (copyGuardSeen_) {
                CloseController();
                return;
            }
            copyGuardSeen_ = true;
        } else copyGuardSeen_ = false;

        listAvailable_ = snapshot.listError == ERROR_SUCCESS;
        if (listAvailable_) ApplySources(std::move(snapshot.sources), snapshot.managerLabels);
        CStringW label;
        if (!listAvailable_) label.Format(L"Cannot read source services (Windows error %lu).", snapshot.listError);
        else if (managerJob_) label = L"Manager dialog open...";
        else if (rows_.empty()) label = L"Open FileClient.exe in a data folder to add a source.";
        else {
            const auto running = std::count_if(rows_.begin(), rows_.end(), [](const auto& source) {
                return source.running;
            });
            label.Format(L"%zu sources | %zu running",
                rows_.size(), static_cast<size_t>(running));
        }
        SetDlgItemTextW(IDC_STATIC_STATUS, label);
        UpdateActions();
    }

    afx_msg void OnTimer(UINT_PTR) {
        if (managerJob_ && WaitForSingleObject(managerJob_, 0) != WAIT_TIMEOUT) {
            CloseHandle(managerJob_);
            managerJob_ = nullptr;
            UpdateActions();
        }
        if (snapshot_.valid() && snapshot_.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
            try { ApplySnapshot(snapshot_.get()); }
            catch (...) { SetDlgItemTextW(IDC_STATIC_STATUS, L"Cannot read service status."); }
        }
        BeginRefresh();
    }
    afx_msg void OnStopAll() { RunAction(ServiceAction::Stop, true); }
    void RunAction(ServiceAction action, bool all = false) {
        if (passwordDialog_ || closing_ || !listAvailable_ || managerJob_) return;
        std::vector<std::wstring> ids;
        for (int row = 0; row < sources_.GetItemCount(); ++row) {
            const auto& item = rows_[row];
            if ((all || sources_.GetCheck(row)) && (action == ServiceAction::Start ? CanStart(item) : CanStop(item)))
                ids.push_back(item.id);
        }
        if (ids.empty()) return;
        ServicePasswordDialog password(this, action, ids);
        passwordDialog_ = &password;
        password.DoModal();
        passwordDialog_ = nullptr;
        if (closing_) {
            EndDialog(IDCANCEL);
            return;
        }
        UpdateActions();
        BeginRefresh();
    }
    afx_msg void OnStartSelected() { RunAction(ServiceAction::Start); }
    afx_msg void OnStopSelected() { RunAction(ServiceAction::Stop); }
    void ChooseRelease(bool folders) {
        if (passwordDialog_ || closing_ || managerJob_) return;
        CFileDialog picker(TRUE, L"exe", L"FileClient.exe",
            OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST, L"Executable (*.exe)|*.exe||", this);
        if (picker.DoModal() != IDOK) return;
        CWaitCursor wait;
        const std::wstring path = picker.GetPathName().GetString();
        if (folders) fsyn::service_installer::CopyStoppedClientFolders(GetSafeHwnd(), path);
        else fsyn::service_installer::ChooseInstalledClientCopy(GetSafeHwnd(), path);
    }
    afx_msg void OnCopyClientExe() { ChooseRelease(false); }
    afx_msg void OnCopyClientFolders() { ChooseRelease(true); }
    afx_msg void OnExit() { CloseController(); }
    afx_msg void OnSelectAll() {
        const bool check = IsDlgButtonChecked(IDC_SERVICE_SELECT_ALL) != BST_CHECKED;
        updatingRows_ = true;
        for (int row = 0; row < sources_.GetItemCount(); ++row) sources_.SetCheck(row, check);
        updatingRows_ = false;
        UpdateActions();
    }
    afx_msg void OnSelectionChanged(NMHDR*, LRESULT* result) {
        *result = 0;
        if (!updatingRows_) UpdateActions();
    }
    afx_msg void OnSourceClicked(NMHDR* header, LRESULT* result) {
        *result = 0;
        const auto& click = *reinterpret_cast<const NMITEMACTIVATE*>(header);
        if (click.iSubItem != 0 || !listAvailable_ || closing_ || detailsDialog_ || passwordDialog_ || managerJob_) return;
        UINT hit = 0;
        const int row = sources_.HitTest(click.ptAction, &hit);
        if (row < 0 || static_cast<size_t>(row) >= rows_.size() ||
            (hit & LVHT_ONITEMSTATEICON) || !(hit & LVHT_ONITEMLABEL)) return;

        const auto source = rows_[row];
        const auto status = [this, id=source.id] {
            const auto match = std::find_if(rows_.begin(), rows_.end(),
                [&](const auto& item) { return item.id == id; });
            if (match != rows_.end()) return *match;
            SourceStatus missing;
            missing.error = ERROR_NOT_FOUND;
            return missing;
        };
        const auto action = [this, id=source.id](bool start) {
            if (closing_ || passwordDialog_) return;
            const std::vector<std::wstring> ids{id};
            ServicePasswordDialog password(detailsDialog_, start ? ServiceAction::Start : ServiceAction::Stop, ids);
            passwordDialog_ = &password;
            password.DoModal();
            passwordDialog_ = nullptr;
            if (closing_) detailsDialog_->EndDialog(IDCANCEL);
            else BeginRefresh();
        };
        CFClientDlg detail(this, source, status, action);
        detailsDialog_ = &detail;
        detail.DoModal();
        detailsDialog_ = nullptr;
        if (closing_) EndDialog(IDCANCEL);
    }
    void OnOK() override {}
    void OnCancel() override {
        if (trayInstalled_) ShowWindow(SW_HIDE);
        else CDialogEx::OnCancel();
    }
    afx_msg void OnClose() { OnCancel(); }
    DECLARE_MESSAGE_MAP()
    fsyn::win_instance::Guard& guard_;
    const std::wstring& directory_;
    ServicePasswordDialog* passwordDialog_ = nullptr;
    CFClientDlg* detailsDialog_ = nullptr;
    CListCtrl sources_;
    std::vector<SourceStatus> rows_;
    std::future<ControllerSnapshot> snapshot_;
    HANDLE managerJob_ = nullptr;
    NOTIFYICONDATAW tray_{};
    bool trayInstalled_ = false;
    bool copyGuardSeen_ = false;
    bool closing_ = false;
    bool updatingRows_ = false;
    bool listAvailable_ = false;
};

BEGIN_MESSAGE_MAP(ServiceControlDialog, CDialogEx)
    ON_WM_TIMER()
    ON_WM_DESTROY()
    ON_WM_CLOSE()
    ON_MESSAGE(ServiceTrayMessage, &ServiceControlDialog::OnTray)
    ON_REGISTERED_MESSAGE(taskbarCreated, &ServiceControlDialog::OnTaskbarCreated)
    ON_REGISTERED_MESSAGE(controllerOpen, &ServiceControlDialog::OnOpenController)
    ON_BN_CLICKED(IDC_BTN_START, &ServiceControlDialog::OnStopAll)
    ON_BN_CLICKED(IDC_SERVICE_START_SELECTED, &ServiceControlDialog::OnStartSelected)
    ON_BN_CLICKED(IDC_SERVICE_STOP_SELECTED, &ServiceControlDialog::OnStopSelected)
    ON_BN_CLICKED(IDC_SERVICE_COPY_EXE, &ServiceControlDialog::OnCopyClientExe)
    ON_BN_CLICKED(IDC_SERVICE_COPY_FOLDERS, &ServiceControlDialog::OnCopyClientFolders)
    ON_BN_CLICKED(IDC_SERVICE_MANAGER, &ServiceControlDialog::OnEnableManager)
    ON_BN_CLICKED(IDC_SERVICE_CHECK_MANAGER, &ServiceControlDialog::OnCheckManager)
    ON_BN_CLICKED(IDC_SERVICE_SELECT_ALL, &ServiceControlDialog::OnSelectAll)
    ON_NOTIFY(LVN_ITEMCHANGED, IDC_SERVICE_SOURCES, &ServiceControlDialog::OnSelectionChanged)
    ON_NOTIFY(NM_CLICK, IDC_SERVICE_SOURCES, &ServiceControlDialog::OnSourceClicked)
    ON_BN_CLICKED(IDC_SERVICE_EXIT, &ServiceControlDialog::OnExit)
END_MESSAGE_MAP()
}

CFClientApp::CFClientApp() {}
CFClientApp theApp;

BOOL CFClientApp::InitInstance() {
    constexpr std::wstring_view workerArgument = L"--source-service ";
    constexpr std::wstring_view verifyArgument = L"--verify-source ";
    const std::wstring_view arguments(m_lpCmdLine);
    if(arguments==filesync_manager::serviceArg)
        ::ExitProcess(filesync_manager::DispatchEmbedded());
#ifndef FILESYNC_FOLDER_SERVICE
    if (arguments == fsyn::managed_update::AgentArgument)
        ::ExitProcess(fsyn::service_installer::RunNativeUpdateAgent());
    const auto command = [arguments](std::wstring_view name) {
        return arguments == name || (arguments.size() > name.size() &&
            arguments.substr(0, name.size()) == name && arguments[name.size()] == L' ');
    };
    if (command(fsyn::managed_update::SetupArgument))
        ::ExitProcess(fsyn::service_installer::RunNativeUpdateSetup(false));
    if (command(fsyn::managed_update::ApproveArgument))
        ::ExitProcess(fsyn::service_installer::RunNativeUpdateSetup(true));
    if (command(fsyn::service_installer::CopyInstalledArgument))
        ::ExitProcess(fsyn::service_installer::RunInstalledClientCopy());
    constexpr auto managedControl = fsyn::service_installer::ManagedControlArgument;
    if (command(managedControl)) {
        auto parameters = arguments.substr(managedControl.size());
        if (!parameters.empty()) parameters.remove_prefix(1);
        ::ExitProcess(fsyn::service_installer::RunManagedUpdateControl(parameters));
    }
#endif
    if (arguments.substr(0, verifyArgument.size()) == verifyArgument)
        ::ExitProcess(fsyn::client_service::VerifyWorkerReady(arguments.substr(verifyArgument.size())));
    if (arguments.substr(0, workerArgument.size()) == workerArgument)
        ::ExitProcess(fsyn::client_service::RunDispatcher(arguments.substr(workerArgument.size())));
    if (!fsyn::service_installer::FolderService && wcscmp(m_lpCmdLine, L"--service") == 0) {
        ::ExitProcess(fsyn::client_service::RunDispatcher());
    }
    if (!fsyn::service_installer::FolderService && arguments.empty() && fsyn::service_installer::IsStagedUpdateImage())
        ::ExitProcess(fsyn::service_installer::RunStagedUpdate());
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&controls);
    CWinApp::InitInstance();
    SetRegistryKey(_T("FileSync"));
    if (fsyn::service_installer::HandleSetupCommandLine(m_lpCmdLine)) return FALSE;
    const auto dir=fsyn::win_instance::ExecutableDirectory();
    if (dir.empty()) {
        ::MessageBoxW(nullptr,L"Cannot determine the FileClient.exe directory.",L"FileClient",MB_ICONERROR);
        return FALSE;
    }
    const auto serviceDir = fsyn::client_service::LocalDirectory(dir);
    using fsyn::service_installer::FolderLaunch;
    const bool standaloneControl = fsyn::service_installer::IsInstalledControlImage() ||
        (!fsyn::service_installer::FolderService && fsyn::client_service::OwnsDirectory(serviceDir));
    const auto launch = standaloneControl ? FolderLaunch::Controller :
        serviceDir.empty() ? FolderLaunch::Desktop : fsyn::service_installer::EnrollCurrentFolder();
    if (launch == FolderLaunch::Handled) return FALSE;
    if (launch == FolderLaunch::Controller) {
        if (fsyn::client_service::CopyBlocksController(serviceDir)) return FALSE;
        DWORD session = 0;
        ProcessIdToSessionId(GetCurrentProcessId(), &session);
        fsyn::win_instance::Guard controller;
        if (!controller.AcquireOrShow(L"FileSync_Client_Control_" + std::to_wstring(session),
                L"FileSync Client Service", true)) return FALSE;
        ServiceControlDialog dialog(controller, serviceDir);
        m_pMainWnd = &dialog;
        dialog.DoModal();
        return FALSE;
    }
    if (!fsyn::win_instance::ClientGuard().AcquireOrShow(
            fsyn::instance_identity::ClientKeyForDirectory(dir),
            L"FileClient - same folder already running")) return FALSE;
    CFClientDlg dlg(nullptr, launch == FolderLaunch::ReviewDesktop);
    m_pMainWnd = &dlg;
    dlg.DoModal();
    return FALSE;
}
