#pragma once
#include "resource.h"
#include <afxdialogex.h>
#include <shellapi.h>
#include "Callbacks.h"
#include "DashboardAppearance.h"
#include "FluentUi.h"
#include "DashboardRate.h"
#include "DialogActivityLog.h"
#include "ServerEngine.h"
#include "AbsoluteSchedule.h"
#include "ClientPresence.h"
#include "SourceNoteHistory.h"
#include "HostReport.h"
#include "HostKeyPolicy.h"
#include "LatestOnlyRelayPolicy.h"
#include <unordered_set>
#include <afxdtctl.h>
#include <afxcmn.h>
#include "TransferProgress.h"
#include <chrono>
#include <memory>
#include <string>
#include <deque>
#include <vector>
#include <utility>
#include <unordered_map>
#include <mutex>
#include <atomic>

class SimpleExeCopyDialog;
class HostListControl : public CListCtrl {
protected:
    BOOL OnNotify(WPARAM,LPARAM,LRESULT*) override;
};

class CFServerDlg : public CDialogEx, public fsyn::IUiCallbacks {
public:
    CFServerDlg(CWnd* pParent = nullptr);
    virtual ~CFServerDlg();
    enum { IDD = IDD_FILESERVER_DIALOG };

    // IUiCallbacks (gọi từ worker thread → PostMessage sang UI)
    void OnLog(fsyn::LogLevel lv, const std::string& line) override;
    void OnConnState(fsyn::ConnStateUi) override {}
    void OnClientListChanged() override;
    void OnClientDisconnected(const fsyn::ClientDisconnectInfo&) override;
    void OnSourceNote(const fsyn::SourceNote&) override;
    void OnTreeUpdate(const std::string& relPath) override;
    void OnRetentionSweep() override { retentionTreeDirty_.store(true); }

protected:
    virtual void DoDataExchange(CDataExchange* pDX);
    virtual BOOL OnInitDialog();
    virtual void OnCancel() override;
    DECLARE_MESSAGE_MAP()

    afx_msg void OnBnClickedBtnStart();
    afx_msg void OnBnClickedBtnStop();
    afx_msg void OnBnClickedBtnBrowse();
    afx_msg void OnRootEditFinished();
    afx_msg void OnBnClickedScheduleToggle();
    afx_msg void OnBnClickedRetention();
    afx_msg void OnBnClickedNoResync();
    afx_msg void OnBnClickedVerificationOptions();
    afx_msg void OnBnClickedSkipLog();
    afx_msg void OnBnClickedFilterOption(UINT nID);
    afx_msg void OnNmDblClickClients(NMHDR* pNMHDR, LRESULT* pResult);
    afx_msg void OnBnClickedHostPause();
    afx_msg void OnBnClickedHostDelete();
    afx_msg void OnBnClickedExeCopy();
    afx_msg void OnToggleAllClientExports();
    afx_msg void OnExportClients();
    afx_msg void OnRebuildProcessed();
    void StartInventory();
    void SaveInventory();
    std::wstring inventorySection_;
    std::shared_ptr<fsyn::inventory::Coordinator> inventory_;
    afx_msg void OnRClickClients(NMHDR* pNMHDR,LRESULT* pResult);
    afx_msg void OnSelChangeClients(NMHDR* pNMHDR,LRESULT* pResult);
    afx_msg void OnTreeItemExpanding(NMHDR* pNMHDR,LRESULT* pResult);
    afx_msg void OnNmDblClickTree(NMHDR* pNMHDR, LRESULT* pResult);
    afx_msg void OnClose();
    afx_msg void OnDestroy();
    afx_msg LRESULT OnTrayIcon(WPARAM, LPARAM);
    afx_msg LRESULT OnTrayStartup(WPARAM, LPARAM);
    afx_msg LRESULT OnInstanceExit(WPARAM, LPARAM);
    afx_msg LRESULT OnTaskbarCreated(WPARAM, LPARAM);
    afx_msg LRESULT OnAppClientFolderResult(WPARAM, LPARAM);
    afx_msg LRESULT OnAppStopComplete(WPARAM, LPARAM);
    afx_msg void OnTimer(UINT_PTR nIDEvent);
    afx_msg void OnClientHealthDraw(NMHDR* pNMHDR,LRESULT* pResult);
    afx_msg void OnSize(UINT nType, int cx, int cy);
    afx_msg void OnGetMinMaxInfo(MINMAXINFO* info);
    afx_msg HBRUSH OnCtlColor(CDC* dc, CWnd* control, UINT type);
    afx_msg void OnSettingChange(UINT flags, LPCTSTR section);
    afx_msg void OnToggleToken();

private:
    void FitWindowToWorkArea();
    void LayoutDashboard();
    fsyn::DashboardAppearance appearance_;
    fsyn::fluent::Surface surface_;
    fsyn::dashboard::Estimate estimate_;
    CStringW shownEstimate_;
    struct Field { HWND window; CRect original; };
    std::vector<Field> settingsFields_;
    bool layoutReady_ = false;
    void InstallTrayIcon();
    void RemoveTrayIcon();
    void ShowMainWindow();
    void ShowTrayMenu();
    void ExitApplication();
    NOTIFYICONDATAW trayIcon_{};
    bool trayInstalled_ = false;
    bool exiting_ = false;
    void AppendLog(const std::string& line);
    void RefreshClientList();
    void LoadSourceNotes();
    void ReconcileSourceNotes();
    void SaveSourceNotes(bool force);
    CStringW NoteLabel(const fsyn::ClientPresence::Entry&) const;
    CStringW SourceNoteText(const fsyn::ClientPresence::Entry&) const;
    void ShowSourceNote(const fsyn::ClientPresence::Entry&);
    CStringW ClientStatusLabel(const fsyn::ClientPresence::Entry&) const;
    afx_msg void OnClientGroupClick(NMHDR*,LRESULT*);
    afx_msg void OnRepeatIp();
    void AddTreePath(const std::string& relPath);
    void AddHostTreeRoute(const std::wstring& hostKey,const std::wstring& root);
    HTREEITEM TreeNode(const std::vector<std::wstring>& visible,const std::wstring& storage,
                       bool expandable);
    void MarkExpandable(HTREEITEM node);
    void RebuildTree();
    void LoadStoredHosts();
    void UpdateDashboardCounts();
    void UpdateHostActionButtons();
    void UpdateClientExportControls();
    bool PersistHostAdminLists();
    void ToggleLatestOnlyRelayIp(const std::string& ip);
    void RefreshTransferProgress();
    void LoadSettings();
    void CheckRetentionRoot();
    std::wstring retentionApprovedRoot_;
    std::wstring noResyncApprovedRoot_;
    std::atomic<bool> retentionTreeDirty_{false};
    void SaveSettings();
    void EnableConfig(bool enabled);
    void UpdateStatus(const CString& s);
    void UpdateScheduleControls();
    void UpdateFilterControls();
    bool BuildSelectedFilter(CStringW& result, CStringW& validationMessage);
    void OpenClientDataFolder(const fsyn::ClientPresence::Entry& entry);
    struct ClientFolderProbe {
        std::mutex mu;
        bool alive = true;
        bool pending = false;
        bool ready = false;
        DWORD error = ERROR_SUCCESS;
        HWND window = nullptr;
        std::wstring target;
        std::vector<std::pair<std::wstring, DWORD>> attempts;
    };
    // Shared lifetime lets a blocked SMB check finish safely after UI closes.
    std::shared_ptr<ClientFolderProbe> folderProbe_ = std::make_shared<ClientFolderProbe>();
    void SetScheduleDefaults();
    bool ReadPickerDateTime(const CDateTimeCtrl& datePicker,
                            const CDateTimeCtrl& timePicker,
                            fsyn::AbsoluteScheduleWindow::Clock::time_point& out) const;
    bool PutPickerDateTime(CDateTimeCtrl& datePicker, CDateTimeCtrl& timePicker,
                           fsyn::AbsoluteScheduleWindow::Clock::time_point when);
    bool StartEngineNow();
    void BeginSchedule(bool autoLaunch);
    void CheckSchedule();
    void RequestStop(bool scheduledFinish);


    std::unique_ptr<fsyn::ServerEngine> engine_;
    // A worker may request Exit while the scheduled Server stop is running.
    // Clear this pointer under the same mutex before moving/destroying engine_.
    SimpleExeCopyDialog* copyDialog_ = nullptr; // UI-thread-only, modal stack lifetime
    bool exitAfterCopyDialog_ = false;
    std::wstring rootUtf16_;
    CButton scheduleCheckbox_;
    CDateTimeCtrl scheduleStartDate_;
    CDateTimeCtrl scheduleStartTime_;
    CDateTimeCtrl scheduleEndDate_;
    CDateTimeCtrl scheduleEndTime_;
    fsyn::ServerEngine::Config queuedEngineConfig_;
    fsyn::AbsoluteScheduleWindow scheduledWindow_;
    bool scheduleArmed_ = false;
    bool scheduleWaiting_ = false;
    bool scheduleStoppedAtEnd_ = false;
    HostListControl listClients_;
    CImageList hostSpacing_;
    CFont clientBold_;
    std::vector<fsyn::host_report::Row> hostRows_;
    fsyn::host_report::Counts hostCounts_;
    CStringW lastHeadline_;
    fsyn::ClientPresence clientPresence_;
    std::vector<std::string> displayedClientKeys_;
    std::unordered_set<std::string> checkedClientKeys_;
    bool clientRowsUpdating_ = false;
    bool clientMenuOpen_ = false;
    std::shared_ptr<fsyn::HostKeyPolicy> pausedHosts_ = std::make_shared<fsyn::HostKeyPolicy>();
    std::shared_ptr<fsyn::HostKeyPolicy> hiddenHistory_ = std::make_shared<fsyn::HostKeyPolicy>();
    std::shared_ptr<fsyn::LatestOnlyRelayPolicy> latestOnlyRelayPolicy_ =
        std::make_shared<fsyn::LatestOnlyRelayPolicy>();
    std::unordered_map<std::wstring,std::wstring> storedHostRoots_;
    std::unordered_set<std::wstring> syncedIPs_;
    std::wstring loadedTreeRoot_;
    ULONGLONG   clientLastPollMs_ = 0;
    ULONGLONG   diskPollMs_=0;
    void ToggleDisk();
    void ShowDisk(const fsyn::disk::Status& status);
    std::atomic<bool> clientListDirty_{false};
    std::mutex clientDisconnectMu_;
    std::vector<fsyn::ClientDisconnectInfo> clientDisconnects_;
    std::deque<fsyn::SourceNote> pendingSourceNotes_; // protected by clientDisconnectMu_
    fsyn::source_notes::Book sourceNotes_; // UI thread only
    bool notesDirty_=false,notesSaveWarning_=false;
    ULONGLONG notesLastSave_=0;
    CTreeCtrl   treeFiles_;
    CProgressCtrl progressFiles_;
    fsyn::TransferProgress lastProgress_{};
    bool progressInitialized_ = false;
    fsyn::DialogActivityLog listLog_;
    HTREEITEM   treeRoot_ = nullptr;
    bool        running_ = false;
    bool        stopping_ = false;
    std::mutex logQueueMu_;
    std::deque<std::string> logQueue_;
    std::mutex treeQueueMu_;
    std::deque<std::string> treeQueue_;
    std::unordered_map<std::wstring, HTREEITEM> treeNodeCache_;
    std::unordered_map<HTREEITEM, std::wstring> treeStoragePaths_;
    std::unordered_map<HTREEITEM, std::wstring> treeDisplayPaths_;
    std::unordered_set<HTREEITEM> treeScanned_;
    // TreeView must NOT scale linearly with 100M synchronized files.
    static constexpr size_t kMaxUiTreeNodes = 50000;
    bool treeOverflow_ = false;
    static constexpr UINT_PTR kTreeTimerId = 9001;
};
