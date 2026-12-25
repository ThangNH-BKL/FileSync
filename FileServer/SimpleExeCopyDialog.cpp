#include "pch.h"
#include "SimpleExeCopyDialog.h"
#include "FluentUi.h"
#include "Util.h"
#include <afxdlgs.h>
#include <set>



namespace copy = fsyn::exe_copy;

BEGIN_MESSAGE_MAP(SimpleExeCopyDialog, CDialogEx)
    ON_BN_CLICKED(IDC_COPY_ALL_ONLINE, &SimpleExeCopyDialog::OnAllOnline)
    ON_BN_CLICKED(IDC_COPY_ALL_KNOWN, &SimpleExeCopyDialog::OnAllKnown)
    ON_BN_CLICKED(IDC_COPY_CLEAR, &SimpleExeCopyDialog::OnClear)
    ON_BN_CLICKED(IDC_COPY_BROWSE, &SimpleExeCopyDialog::OnBrowse)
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
    auto& surface=fsyn::fluent::Install(*this,IDC_COPY_START);
    surface.Title(IDC_COPY_TITLE);
    surface.List(IDC_COPY_TARGETS);
    CRect targets(5,24,515,197),source(5,198,515,310);
    MapDialogRect(targets);
    MapDialogRect(source);
    surface.Cards({targets,source});
    list_.SetExtendedStyle(LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT |
                           LVS_EX_LABELTIP | LVS_EX_DOUBLEBUFFER);
    list_.InsertColumn(0, L"PC address", LVCFMT_LEFT, 148);
    list_.InsertColumn(1, L"Destination", LVCFMT_LEFT, 362);
    list_.InsertColumn(2, L"Status", LVCFMT_LEFT, 150);
    list_.InsertColumn(3, L"Detail", LVCFMT_LEFT, 480);
    for(size_t i = 0; i < targets_.size(); ++i) {
        list_.InsertItem(static_cast<int>(i), fsyn::Utf8ToWide(targets_[i].ip).c_str());
        Render(i);
        if(i == initialSelection_ && !targets_[i].unc.empty())
            list_.SetCheck(static_cast<int>(i), TRUE);
    }
    SetDlgItemTextW(IDC_COPY_SOURCE_DETAIL,
        L"Choose the new FileClient.exe.");
    SetDlgItemTextW(IDC_COPY_STATUS, L"Choose an EXE, check the targets, then Copy Selected.");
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
    list_.SetItemText(row, 1, target.unc.c_str());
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
    std::set<std::string> online;
    for (const auto& session : live) online.insert(session.ip);
    for (auto& target : targets_) target.online = online.count(target.ip) != 0;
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
                       L"FileClient.exe|FileClient.exe||", this);
    if(picker.DoModal() != IDOK) return;
    source_.reset();
    const std::wstring path = picker.GetPathName().GetString();
    SetDlgItemTextW(IDC_COPY_SOURCE, path.c_str());
    StartBrowse(path);
}

void SimpleExeCopyDialog::SetBusy(bool busy) {
    const int controls[] = {IDC_COPY_ALL_ONLINE, IDC_COPY_ALL_KNOWN,
        IDC_COPY_CLEAR, IDC_COPY_BROWSE, IDC_COPY_TARGETS};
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
void SimpleExeCopyDialog::OnCopy() {
    if (job_ || !source_) return;
    std::vector<RowResult> selected;
    for(size_t i = 0; i < targets_.size(); ++i) {
        if(!list_.GetCheck(static_cast<int>(i))) continue;
        if(targets_[i].unc.empty()) {
            targets_[i].status = L"BLOCKED";
            targets_[i].detail = L"A valid IPv4 address is required for C$.";
            Render(i);
            continue;
        }
        selected.push_back({i, targets_[i]});
    }
    if(selected.empty()) {
        SetDlgItemTextW(IDC_COPY_STATUS, L"Check at least one available target.");
        return;
    }
    if (MessageBox(L"Replace the installed FileClient.exe on the checked PCs?",
                   L"Copy Client EXE", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
    job_ = std::make_shared<Job>();
    job_->action = Action::Copy;
    job_->selected = selected.size();
    auto job = job_;
    auto source = source_;
    SetBusy(true);
    SetDlgItemTextW(IDC_COPY_STATUS, L"Copying FileClient.exe...");
    if(!StartTimer()) return;
    try {
        worker_ = std::thread([job, source, selected = std::move(selected)]() mutable {
            try { for(auto row : selected) {
                if(job->stop.load()) break;
                row.target.status = L"COPYING";
                row.target.detail = L"Replacing the installed FileClient.exe.";
                Publish(job, row);
                bool ok = false;
                try {
                    ok = copy::Copy(row.target, *source);
                } catch(...) {
                    row.target.status = L"FAILED";
                    row.target.detail = L"Unexpected copy failure. Check the destination before retrying.";
                }
                Publish(job, row);
                ++job->completed;
                if(ok) ++job->succeeded;
                else job->failed = true;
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
            ? L"Source ready. Select the PCs and click Copy Selected."
            : L"Source is not ready. See the detail above.");
    } else {
        CStringW text;
        text.Format(L"%s: %llu / %llu successful; %llu selected.%s",
            L"Copy",
            static_cast<unsigned long long>(finished->succeeded),
            static_cast<unsigned long long>(finished->completed),
            static_cast<unsigned long long>(finished->selected),
            finished->failed ? L" See the failed row." :
                finished->stop.load() ? L" Stopped between targets." : L"");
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
    const auto detail = fsyn::Utf8ToWide(target.ip) + L"\r\n" + target.unc +
        L"\r\n\r\n" + target.status + L"\r\n\r\n" + target.detail;
    MessageBox(detail.c_str(), L"Client EXE Copy", MB_OK | MB_ICONINFORMATION);
}
void SimpleExeCopyDialog::OnCancel() {
    if(job_) {
        job_->stop.store(true);
        SetDlgItemTextW(IDC_COPY_STATUS, L"Stopping after the current target finishes.");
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
