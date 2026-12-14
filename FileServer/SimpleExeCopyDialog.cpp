#include "pch.h"
#include "SimpleExeCopyDialog.h"
#include "Util.h"
#include <afxdlgs.h>
#include <set>
#include <string_view>
#include <tuple>

namespace copy = fsyn::exe_copy;

BEGIN_MESSAGE_MAP(SimpleExeCopyDialog, CDialogEx)
    ON_BN_CLICKED(IDC_COPY_ALL_ONLINE, &SimpleExeCopyDialog::OnAllOnline)
    ON_BN_CLICKED(IDC_COPY_ALL_KNOWN, &SimpleExeCopyDialog::OnAllKnown)
    ON_BN_CLICKED(IDC_COPY_CLEAR, &SimpleExeCopyDialog::OnClear)
    ON_BN_CLICKED(IDC_COPY_BROWSE, &SimpleExeCopyDialog::OnBrowse)
    ON_BN_CLICKED(IDC_COPY_CHECK, &SimpleExeCopyDialog::OnCheck)
    ON_BN_CLICKED(IDC_COPY_START, &SimpleExeCopyDialog::OnCopy)
    ON_NOTIFY(NM_DBLCLK, IDC_COPY_TARGETS, &SimpleExeCopyDialog::OnDetails)
    ON_WM_TIMER()
    ON_WM_CLOSE()
    ON_WM_CTLCOLOR()
    ON_WM_SETTINGCHANGE()
END_MESSAGE_MAP()

SimpleExeCopyDialog::~SimpleExeCopyDialog() {
    if(job_) job_->stop.store(true);
    if(worker_.joinable()) worker_.join();
}

BOOL SimpleExeCopyDialog::OnInitDialog() {
    CDialogEx::OnInitDialog();
    appearance_.Apply(*this, IDC_COPY_TITLE, {IDC_COPY_STATUS});
    if(!list_.SubclassDlgItem(IDC_COPY_TARGETS, this)) {
        EndDialog(IDCANCEL);
        return FALSE;
    }
    list_.SetExtendedStyle(LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT |
                           LVS_EX_LABELTIP | LVS_EX_DOUBLEBUFFER);
    list_.InsertColumn(0, L"HostKey", LVCFMT_LEFT, 210);
    list_.InsertColumn(1, L"Client folder / UNC", LVCFMT_LEFT, 300);
    list_.InsertColumn(2, L"Status", LVCFMT_LEFT, 150);
    list_.InsertColumn(3, L"Detail", LVCFMT_LEFT, 480);
    for(size_t i = 0; i < targets_.size(); ++i) {
        list_.InsertItem(static_cast<int>(i), fsyn::Utf8ToWide(targets_[i].hostKey).c_str());
        Render(i);
        if(i == initialSelection_ && !targets_[i].unc.empty())
            list_.SetCheck(static_cast<int>(i), TRUE);
    }
    SetDlgItemTextW(IDC_COPY_SOURCE_DETAIL,
        L"Choose the new FileClient.exe.");
    SetDlgItemTextW(IDC_COPY_STATUS, L"Choose EXE, check HostKeys, then Copy Selected.");
    SetBusy(false);
    return TRUE;
}

HBRUSH SimpleExeCopyDialog::OnCtlColor(CDC* dc, CWnd* control, UINT type) {
    auto brush = CDialogEx::OnCtlColor(dc, control, type);
    const int id = control->GetDlgCtrlID();
    if (type == CTLCOLOR_STATIC && (id == IDC_COPY_TITLE || id == IDC_COPY_STATUS))
        appearance_.ColorText(*dc, true);
    return brush;
}

void SimpleExeCopyDialog::OnSettingChange(UINT flags, LPCTSTR section) {
    CDialogEx::OnSettingChange(flags, section);
    appearance_.RefreshColors(*this);
}

void SimpleExeCopyDialog::Render(size_t index) {
    const auto& target = targets_[index];
    const int row = static_cast<int>(index);
    list_.SetItemText(row, 1, (target.root + L" | " + target.unc).c_str());
    list_.SetItemText(row, 2, target.status.c_str());
    list_.SetItemText(row, 3, target.detail.c_str());
}

void SimpleExeCopyDialog::OnAllOnline() {
    if(job_) return;
    RefreshOnline();
    for(size_t i = 0; i < targets_.size(); ++i)
        list_.SetCheck(static_cast<int>(i), targets_[i].online && !targets_[i].unc.empty());
}
void SimpleExeCopyDialog::RefreshOnline() {
    const auto live = liveSnapshot_ ? liveSnapshot_() : std::vector<fsyn::ClientConnectionInfo>{};
    using Identity = std::tuple<std::string_view, std::string_view, std::string_view>;
    std::set<Identity> online;
    std::set<Identity> managed;
    for (const auto& session : live) {
        online.emplace(session.hostKey, session.ip, session.watchRoot);
        if (session.centralManaged) managed.emplace(session.hostKey, session.ip, session.watchRoot);
    }
    for(size_t i=0; i<targets_.size(); ++i) {
        auto& target=targets_[i];
        const Identity key{target.hostKey, target.ip, target.watchRoot};
        target.online = online.find(key) != online.end();
        if(!target.centralManaged && managed.find(key) != managed.end()) {
            target=fsyn::exe_copy::MakeTarget(target.hostKey, target.ip, target.watchRoot, target.online, true);
            list_.SetCheck(static_cast<int>(i), FALSE);
            Render(i);
        }
    }
}
void SimpleExeCopyDialog::OnAllKnown() {
    if(job_) return;
    for(size_t i = 0; i < targets_.size(); ++i)
        list_.SetCheck(static_cast<int>(i), !targets_[i].unc.empty());
}
void SimpleExeCopyDialog::OnClear() {
    if(job_) return;
    for(int i = 0; i < list_.GetItemCount(); ++i) list_.SetCheck(i, FALSE);
}
void SimpleExeCopyDialog::OnBrowse() {
    if(job_) return;
    CFileDialog picker(TRUE, L"exe", L"FileClient.exe",
                       OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST,
                       L"Executable (*.exe)|*.exe||", this);
    if(picker.DoModal() != IDOK) return;
    source_.reset();
    const std::wstring path = picker.GetPathName().GetString();
    SetDlgItemTextW(IDC_COPY_SOURCE, path.c_str());
    StartBrowse(path);
}

void SimpleExeCopyDialog::SetBusy(bool busy) {
    const int controls[] = {IDC_COPY_ALL_ONLINE, IDC_COPY_ALL_KNOWN,
        IDC_COPY_CLEAR, IDC_COPY_BROWSE, IDC_COPY_CHECK, IDC_COPY_TARGETS};
    for(int id : controls) if(auto* control = GetDlgItem(id)) control->EnableWindow(!busy);
    if(auto* control = GetDlgItem(IDC_COPY_START))
        control->EnableWindow(!busy && static_cast<bool>(source_));
    if(auto* control = GetDlgItem(IDCANCEL)) control->EnableWindow(TRUE);
    SetDlgItemTextW(IDCANCEL, busy ? L"Stop after current" : L"Close");
}
bool SimpleExeCopyDialog::StartTimer() {
    if(SetTimer(TimerId, 150, nullptr)) return true;
    job_.reset();
    SetBusy(false);
    SetDlgItemTextW(IDC_COPY_STATUS, L"Cannot start the status timer. Try again.");
    return false;
}

void SimpleExeCopyDialog::StartBrowse(const std::wstring& path) {
    job_ = std::make_shared<Job>();
    job_->action = Action::Browse;
    auto job = job_;
    SetBusy(true);
    SetDlgItemTextW(IDC_COPY_SOURCE_DETAIL, L"Reading the selected EXE...");
    SetDlgItemTextW(IDC_COPY_STATUS, L"Checking the source file...");
    if(!StartTimer()) return;
    try {
        worker_ = std::thread([job, path] {
            try {
                auto source = std::make_shared<copy::Source>();
                job->sourceOK = copy::OpenSource(path, *source);
                job->detail = source->detail;
                if(job->sourceOK) job->source = std::move(source);
            } catch(...) {
                job->detail = L"Cannot prepare the source EXE. Check the path and available resources, then Browse again.";
                job->sourceOK = false;
            }
            job->done.store(true);
        });
    } catch(...) {
        KillTimer(TimerId);
        job_.reset();
        SetBusy(false);
        SetDlgItemTextW(IDC_COPY_SOURCE_DETAIL, L"Cannot start the file-reading worker. Browse again.");
    }
}

void SimpleExeCopyDialog::Publish(const std::shared_ptr<Job>& job, const RowResult& row) {
    std::lock_guard<std::mutex> lock(job->mutex);
    // Two records at most per selected target; the UI drains every 150 ms.
    job->results.push_back(row);
}
void SimpleExeCopyDialog::OnCheck() { StartBatch(Action::Check); }
void SimpleExeCopyDialog::OnCopy() { StartBatch(Action::Copy); }

void SimpleExeCopyDialog::StartBatch(Action action) {
    if(job_) return;
    if(action == Action::Copy && !source_) {
        SetDlgItemTextW(IDC_COPY_STATUS, L"Browse an EXE and wait for the source check first.");
        return;
    }
    RefreshOnline();
    std::vector<RowResult> selected;
    for(size_t i = 0; i < targets_.size(); ++i) {
        if(!list_.GetCheck(static_cast<int>(i))) continue;
        if(targets_[i].centralManaged) {
            list_.SetCheck(static_cast<int>(i), FALSE);
            continue;
        }
        if(targets_[i].unc.empty()) {
            targets_[i].status = L"BLOCKED";
            targets_[i].detail = L"This HostKey has no supported Client UNC folder.";
            Render(i);
            continue;
        }
        selected.push_back({i, targets_[i]});
    }
    if(selected.empty()) {
        SetDlgItemTextW(IDC_COPY_STATUS, L"Check at least one HostKey with a supported Client folder.");
        return;
    }
    job_ = std::make_shared<Job>();
    job_->action = action;
    job_->selected = selected.size();
    auto job = job_;
    auto source = source_; // the same read-locked source is used for the whole batch
    auto requestExit = requestExit_;
    SetBusy(true);
    SetDlgItemTextW(IDC_COPY_STATUS, action == Action::Copy
        ? L"Preparing copy and waiting for safe Client Exit. Stop finishes the current HostKey."
        : L"Checking selected Client folders...");
    if(!StartTimer()) return;
    try {
        worker_ = std::thread([job, source, requestExit, selected = std::move(selected), action]() mutable {
            try { for(auto row : selected) {
                if(job->stop.load()) break;
                row.target.status = action == Action::Copy ? L"COPYING / WAITING" : L"CHECKING";
                row.target.detail = action == Action::Copy
                    ? L"Preparing the file, requesting safe Exit if running, then copying after the 5-second delay."
                    : L"Reading the Client folder and process state.";
                Publish(job, row);
                bool ok = false;
                try {
                    ok = action == Action::Copy
                        ? copy::Copy(row.target, *source, requestExit)
                        : copy::Probe(row.target);
                } catch(...) {
                    row.target.status = L"FAILED";
                    row.target.detail = L"Unexpected copy/check failure. Inspect this Client and the backup before retrying.";
                }
                Publish(job, row);
                ++job->completed;
                if(ok) ++job->succeeded;
                else {
                    job->failed = true;
                    // Do not repeat a potentially unsafe operation on more PCs.
                    if(action == Action::Copy) break;
                }
            }} catch(...) {
                job->failed = true;
                // Do not allow an exception outside the operation body to
                // escape a std::thread and terminate the Server process.
            }
            job->done.store(true);
        });
    } catch(...) {
        KillTimer(TimerId);
        job_.reset();
        SetBusy(false);
        SetDlgItemTextW(IDC_COPY_STATUS, L"Cannot start the copy worker. Try again.");
    }
}

void SimpleExeCopyDialog::FinishWorker() {
    if(worker_.joinable()) worker_.join();
    auto finished = job_;
    job_.reset();
    KillTimer(TimerId);
    if(finished->action == Action::Browse) {
        source_ = finished->sourceOK ? finished->source : nullptr;
        SetDlgItemTextW(IDC_COPY_SOURCE_DETAIL, finished->detail.c_str());
        SetDlgItemTextW(IDC_COPY_STATUS, finished->sourceOK
            ? L"Source ready. Check HostKeys, then Copy Selected."
            : L"Source is not ready. See the detail above.");
    } else {
        CStringW text;
        text.Format(L"%s: %llu / %llu successful; %llu selected.%s",
            finished->action == Action::Copy ? L"Copy" : L"Check",
            static_cast<unsigned long long>(finished->succeeded),
            static_cast<unsigned long long>(finished->completed),
            static_cast<unsigned long long>(finished->selected),
            finished->failed ? L" See the failed row." :
                finished->stop.load() ? L" Stopped between HostKeys." : L"");
        SetDlgItemTextW(IDC_COPY_STATUS, text);
    }
    SetBusy(false);
    if(closeWhenDone_) CDialogEx::OnCancel();
}
void SimpleExeCopyDialog::OnTimer(UINT_PTR timer) {
    if(timer != TimerId || !job_) {
        CDialogEx::OnTimer(timer);
        return;
    }
    std::deque<RowResult> ready;
    {
        std::lock_guard<std::mutex> lock(job_->mutex);
        ready.swap(job_->results);
    }
    for(auto& row : ready) {
        if(row.index >= targets_.size()) continue;
        targets_[row.index] = std::move(row.target);
        Render(row.index);
    }
    if(job_->done.load()) {
        // One last drain after join covers a result published after the first
        // swap but before the completion flag became visible.
        if(worker_.joinable()) worker_.join();
        {
            std::lock_guard<std::mutex> lock(job_->mutex);
            ready.clear();
            ready.swap(job_->results);
        }
        for(auto& row : ready) {
            if(row.index >= targets_.size()) continue;
            targets_[row.index] = std::move(row.target);
            Render(row.index);
        }
        FinishWorker();
    }
}
void SimpleExeCopyDialog::OnDetails(NMHDR* header, LRESULT* result) {
    *result = 0;
    const auto* item = reinterpret_cast<NMITEMACTIVATE*>(header);
    if(item->iItem < 0 || static_cast<size_t>(item->iItem) >= targets_.size()) return;
    const auto& target = targets_[static_cast<size_t>(item->iItem)];
    const auto detail = fsyn::Utf8ToWide(target.hostKey) + L"\r\n" + target.unc +
        L"\r\n\r\n" + target.status + L"\r\n\r\n" + target.detail;
    MessageBox(detail.c_str(), L"Client EXE Copy - HostKey details", MB_OK | MB_ICONINFORMATION);
}
void SimpleExeCopyDialog::OnCancel() {
    if(job_) {
        job_->stop.store(true);
        SetDlgItemTextW(IDC_COPY_STATUS, L"Stopping after the current HostKey finishes. No additional HostKey will start.");
        if(auto* button = GetDlgItem(IDCANCEL)) button->EnableWindow(FALSE);
        return;
    }
    CDialogEx::OnCancel();
}
void SimpleExeCopyDialog::RequestClose() {
    closeWhenDone_ = true;
    OnCancel();
}
void SimpleExeCopyDialog::OnClose() { RequestClose(); }
