#include "pch.h"
#include "CFClientApp.h"
#include "CFClientDlg.h"
#include "WinSingleInstance.h"

#ifdef _DEBUG
#define new DEBUG_NEW
#endif

BEGIN_MESSAGE_MAP(CFClientApp, CWinApp)
END_MESSAGE_MAP()

CFClientApp::CFClientApp() {}
CFClientApp theApp;

BOOL CFClientApp::InitInstance() {
    CWinApp::InitInstance();
    SetRegistryKey(_T("FileSync"));
    const auto dir=fsyn::win_instance::ExecutableDirectory();
    if (dir.empty()) {
        ::MessageBoxW(nullptr,L"Cannot determine the FileClient.exe directory.",L"FileClient",MB_ICONERROR);
        return FALSE;
    }
    if (!fsyn::win_instance::ClientGuard().AcquireOrShow(
            fsyn::instance_identity::ClientKeyForDirectory(dir),
            L"FileClient - same folder already running")) return FALSE;
    CFClientDlg dlg;
    m_pMainWnd = &dlg;
    dlg.DoModal();
    return FALSE;
}
