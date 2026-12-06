#pragma once
#include "resource.h"
#include <afxdialogex.h>
#include <afxcmn.h>
#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
#include "SimpleExeCopy.h"
#include "ClientConnectionInfo.h"
#include "DashboardAppearance.h"

// The GUI owns selection and rendering. The worker owns every UNC operation;
// it publishes bounded result records rather than touching MFC controls.
class SimpleExeCopyDialog : public CDialogEx {
public:
    using LiveSnapshot = std::function<std::vector<fsyn::ClientConnectionInfo>()>;
    SimpleExeCopyDialog(std::vector<fsyn::exe_copy::Target> targets,
                        fsyn::exe_copy::ExitRequester requestExit,
                        LiveSnapshot liveSnapshot,
                        size_t initialSelection, CWnd* parent = nullptr)
        : CDialogEx(IDD_SIMPLE_EXE_COPY, parent), targets_(std::move(targets)),
          requestExit_(std::move(requestExit)), liveSnapshot_(std::move(liveSnapshot)),
          initialSelection_(initialSelection) {}
    ~SimpleExeCopyDialog() override;
    void RequestClose(); // UI thread; finish the active HostKey before closing.

protected:
    BOOL OnInitDialog() override;
    void OnOK() override {} // Enter must not start a deployment accidentally.
    void OnCancel() override;
    DECLARE_MESSAGE_MAP()
    afx_msg void OnAllOnline();
    afx_msg void OnAllKnown();
    afx_msg void OnClear();
    afx_msg void OnBrowse();
    afx_msg void OnCheck();
    afx_msg void OnCopy();
    afx_msg void OnDetails(NMHDR* header, LRESULT* result);
    afx_msg void OnTimer(UINT_PTR timer);
    afx_msg void OnClose();
    afx_msg HBRUSH OnCtlColor(CDC* dc, CWnd* control, UINT type);
    afx_msg void OnSettingChange(UINT flags, LPCTSTR section);

private:
    enum class Action { Browse, Check, Copy };
    struct RowResult { size_t index; fsyn::exe_copy::Target target; };
    struct Job {
        Action action = Action::Browse;
        std::atomic<bool> done{false}, stop{false};
        std::mutex mutex;
        std::deque<RowResult> results;
        std::shared_ptr<fsyn::exe_copy::Source> source;
        std::wstring detail;
        size_t completed = 0, succeeded = 0, selected = 0;
        bool sourceOK = false, failed = false;
    };
    static void Publish(const std::shared_ptr<Job>& job, const RowResult& row);
    void Render(size_t index);
    void RefreshOnline();
    void SetBusy(bool busy);
    void StartBrowse(const std::wstring& path);
    void StartBatch(Action action);
    void FinishWorker();
    bool StartTimer();

    static constexpr UINT_PTR TimerId = 33010;
    std::vector<fsyn::exe_copy::Target> targets_;
    fsyn::exe_copy::ExitRequester requestExit_;
    LiveSnapshot liveSnapshot_;
    size_t initialSelection_ = static_cast<size_t>(-1);
    CListCtrl list_;
    fsyn::DashboardAppearance appearance_;
    std::shared_ptr<fsyn::exe_copy::Source> source_;
    std::shared_ptr<Job> job_;
    std::thread worker_;
    bool closeWhenDone_ = false;
};
