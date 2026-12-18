#pragma once
// Process-lifetime guard and clean-stop receipt for FileClient updates.
#include "ExeCopyWin.h"
#include "ClientLaunchProfile.h"

namespace fsyn { namespace exe_copy {
class ClientCopyGuard {
    Handle guard_,image_,intent_;
    Record running_{},request_{};
    std::wstring root_,detail_;
    bool enabled_=false,accepted_=false,stopped_=false;
public:
    ~ClientCopyGuard() {
        // A clean receipt must not be confused with actual process death.
        // Keep the process's last guard/image/request handles until Windows
        // tears down this process, including MFC/global destruction.
        if(enabled_) {guard_.release();image_.release();intent_.release();}
    }
    // False only when normal startup must stop to respect an active copy.
    // An unavailable feature is logged; it does not rewrite synchronization.
    bool Init(const std::wstring& directory) {
        root_=NormalizeRoot(directory);
        wchar_t image[32768]{};
        const DWORD count=GetModuleFileNameW(nullptr,image,_countof(image));
        if(root_.empty()||!PlainRoot(root_)||!count||count>=_countof(image)||
           (Fold(std::wstring(image,count))!=Fold(ExePath(root_)) &&
            Fold(std::wstring(image,count))!=Fold(root_+L"\\"+client_launch::ZlineImage))) {
            detail_=L"Copy EXE unavailable: run FileClient.exe from a normal local folder.";
            return true;
        }
        const auto logs=root_+L"\\Logs";
        if(!PlainRoot(logs) &&
           ((!CreateDirectoryW(logs.c_str(),nullptr)&&GetLastError()!=ERROR_ALREADY_EXISTS)||
            !PlainRoot(logs))) {
            detail_=L"Copy EXE unavailable: cannot access the local Logs folder.";
            return true;
        }
        guard_.reset(CreateFileW(GuardPath(root_).c_str(),GENERIC_READ|GENERIC_WRITE,
            FILE_SHARE_READ,nullptr,OPEN_ALWAYS,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        if(!guard_) {
            const DWORD error=GetLastError();
            detail_=L"Copy EXE guard unavailable; Windows error "+std::to_wstring(error)+L".";
            return error!=ERROR_SHARING_VIOLATION&&error!=ERROR_LOCK_VIOLATION;
        }
        if(!PlainHandle(guard_.h)||!RootDigest(root_,running_.root)||
           !Random(running_.boot)||!WriteRecord(guard_.h,running_)) {
            detail_=L"Copy EXE unavailable: cannot initialize the lifecycle record.";
            guard_.reset();return true;
        }
        image_=OpenRead(image);
        if(!image_) {
            detail_=L"Copy EXE unavailable: cannot keep a read lock on FileClient.exe.";
            guard_.reset();return true;
        }
        enabled_=true;detail_=L"Copy EXE ready. Updates require a clean Exit.";
        return true;
    }
    const std::wstring& Detail()const{return detail_;}
    const std::wstring& Root() const { return root_; }
    bool CanAccept(const Record& request, const std::wstring& watchRoot) const {
        return enabled_ && !accepted_ && !stopped_ && AcceptRequest(request, running_) &&
               Fold(NormalizeRoot(watchRoot)) == Fold(root_);
    }
    bool Accept(const Record& request,const std::wstring& watchRoot) {
        if (!CanAccept(request, watchRoot)) return false;
        // Server may cancel a command while it is waiting in the TCP receive
        // buffer during a long snapshot. A deleted intent makes it a no-op.
        Record published{},current{};
        auto intent=OpenRead(IntentPath(root_,request.job));
        if(!intent||!ReadRecord(intent.h,published)||!SameRecord(published,request)||
           !ReadRecord(guard_.h,current)||!SameRecord(current,running_))return false;
        intent_=std::move(intent);request_=request;accepted_=true;
        return true;
    }
    void CancelAccepted() {
        if(stopped_)return;
        accepted_=false;request_={};intent_.reset();
    }
    bool MarkStopped(bool durableStopHealthy) {
        if(!enabled_)return true; // feature disabled; no stop proof is published
        if(!durableStopHealthy)return false;
        if(stopped_)return true;
        Record receipt=accepted_?request_:running_;
        receipt.kind=accepted_?Kind::Stopped:Kind::CleanStopped;
        if(!WriteRecord(guard_.h,receipt))return false;
        stopped_=true;return true;
    }
};
}} // namespace fsyn::exe_copy
