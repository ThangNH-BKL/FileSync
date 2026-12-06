#pragma once
#include "resource.h"
#include <afxdialogex.h>
#include <shellapi.h>
#include "Callbacks.h"
#include "DashboardAppearance.h"
#include "DialogActivityLog.h"
#include "ClientEngine.h"
#include "ClientCopyGuard.h"
#include <memory>
#include <string>
#include <deque>
#include <mutex>
#include <thread>

class CFClientDlg : public CDialogEx, public fsyn::IUiCallbacks {
public:
    CFClientDlg(CWnd* pParent = nullptr);
    virtual ~CFClientDlg();
    enum { IDD = IDD_FILECLIENT_DIALOG };

    // IUiCallbacks (worker thread)
    void OnLog(fsyn::LogLevel lv, const std::string& line) override;
    void OnConnState(fsyn::ConnStateUi state) override;
    void OnClientExitForCopy(const fsyn::exe_copy::Record& request) override;

protected:
    virtual void DoDataExchange(CDataExchange* pDX);
    virtual BOOL OnInitDialog();
    void OnOK() override {}
    virtual void OnCancel() override;
    DECLARE_MESSAGE_MAP()

    afx_msg void OnBnClickedBtnStart();
    afx_msg void OnBnClickedBtnStop();
    afx_msg void OnBnClickedBtnBrowse();
    afx_msg void OnWindowPosChanging(WINDOWPOS* lpwndpos);
    afx_msg void OnSysCommand(UINT command, LPARAM parameter);
    afx_msg void OnClose();
    afx_msg void OnDestroy();
    afx_msg void OnTimer(UINT_PTR nIDEvent);
    afx_msg LRESULT OnTrayIcon(WPARAM, LPARAM);
    afx_msg LRESULT OnTrayStartup(WPARAM, LPARAM);
    afx_msg LRESULT OnInstanceExit(WPARAM, LPARAM);
    afx_msg LRESULT OnInstanceOpen(WPARAM, LPARAM);
    afx_msg LRESULT OnStopComplete(WPARAM, LPARAM);
    afx_msg LRESULT OnCopyExit(WPARAM, LPARAM);
    afx_msg LRESULT OnTaskbarCreated(WPARAM, LPARAM);
    afx_msg LRESULT OnAppState(WPARAM, LPARAM);
    afx_msg HBRUSH OnCtlColor(CDC* dc, CWnd* control, UINT type);
    afx_msg void OnSettingChange(UINT flags, LPCTSTR section);
    afx_msg void OnGetMinMaxInfo(MINMAXINFO* info);
    afx_msg void OnToggleToken();

private:
    void InstallTrayIcon();
    void RemoveTrayIcon();
    void ShowMainWindow();
    void ShowTrayMenu();
    void InitLayout();
    void ExitApplication(const char* reason);
    void FinishExit();
    bool CompleteExitForCopy();
    fsyn::exe_copy::ClientCopyGuard copyGuard_;
    bool copyExit_=false;
    bool lastStopHealthy_=true;
    NOTIFYICONDATAW trayIcon_{};
    bool trayInstalled_ = false;
    bool exiting_ = false;
    const char* exitReason_ = "explicit exit";
    bool stopping_ = false;
    bool allowDialogVisible_ = false; // Startup stays in tray until explicit Open
    void AppendLog(const std::string& line);
    void LoadSettings();
    void SaveSettings();
    void EnableConfig(bool enabled);
    void UpdateStatus(const CString& s);

    std::unique_ptr<fsyn::ClientEngine> engine_;
    std::thread stopWorker_;
    fsyn::DashboardAppearance appearance_;
    fsyn::DialogActivityLog listLog_;
    CSize minTrackSize_{};
    CStringW queueLabel_;
    bool running_ = false;
    // Logger writes to disk independently; only the UI queue is bounded.
    std::mutex logQueueMu_;
    std::deque<std::string> logQueue_;
    static constexpr UINT_PTR kLogTimerId = 9201;
};
