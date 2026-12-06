from pathlib import Path
root=Path(__file__).resolve().parent.parent
read=lambda name:(root/name).read_text(encoding='utf-8-sig')
ui=read('FileServer/CFServerDlg.cpp')
hdr=read('FileServer/CFServerDlg.h')
engine=read('Common/ServerEngine.cpp')
session=read('Common/ClientSession.cpp')
protocol=read('Common/Protocol.h')
resource=read('FileServer/FileServer.rc')
client=read('Common/ClientEngine.cpp')
checks={
    'V8.6.9 retry wire message preserved in v10': 'kVersion      = 13' in protocol and 'FILE_RETRY_FULL' in protocol,
    'V8.6.9 stable deferred sync retained': 'ProcessSourceRetries(fc)' in client and 'RetryBadReconstruction(done.relPath)' in session,
    'HostKey live policy shared between dialog and session': 'cfg.hostKeyPolicy = pausedHosts_' in ui and 'p.hostKeyPolicy = cfg_.hostKeyPolicy' in engine,
    'Pause gate after authentication and before HELLO_ACK': session.index('ConstantTimeEquals(hello.token') < session.index('hostKeyPolicy->IsPaused(key)') < session.index('MsgType::HELLO_ACK'),
    'Paused host uses retryable error, not permanent AuthFail': 'SendError(ErrorCode::Io,"HostKey paused by Server operator")' in session,
    'Pause checked during session and before file commit': session.count('hostKeyPolicy->IsPaused(HostKey())')>=4,
    'Persistent operator pause and hidden history': 'PausedHostKeysV1' in ui and 'HiddenHostHistoryV1' in ui,
    'Pausing state is not represented as already offline': 'L"PAUSING"' in ui and 'L"PAUSED"' in ui,
    'Right click and two visible admin buttons': all(x in ui for x in ('OnRClickClients','OnBnClickedHostPause','OnBnClickedHostDelete')) and all(x in resource for x in ('IDC_BTN_HOST_PAUSE','IDC_BTN_HOST_DELETE')),
    'Delete history operation does not delete files': 'clientPresence_.Forget(entry.hostKey,entry.ip)' in ui and 'hiddenHistory_->SetPaused(entry.hostKey,true)' in ui,
    'Delete limited to offline unpaused history': 'if(entry.online || pausedHosts_->IsPaused(entry.hostKey))' in ui,
    'UI count of online offline paused and synced IP': 'UpdateDashboardCounts' in ui and 'syncedIPs_.size()' in ui,
    'Original Client drive path display': 'ui_client_tree::RootSegments' in ui and 'storedHostRoots_' in hdr,
    'Virtual tree maps to physical Server paths independently': 'treeStoragePaths_' in ui and 'PathSanitizer::Validate' in ui,
    'Lazy directory expansion bounded per opened folder': 'OnTreeItemExpanding' in ui and 'loaded++>=2000' in ui and 'kMaxUiTreeNodes = 50000' in hdr,
    'Root switch resets old HostKey list': 'OnRootEditFinished' in ui and 'clientPresence_.Clear()' in ui and 'treeQueue_.clear()' in ui,
    'No log publisher or producer rotation features': not (root/'Tools/LiveLogPublisherWin.cpp').exists() and not (root/'Common/ProducerLogRotation.h').exists(),
    'Original Safe Deferred Sync remains intact': 'ProcessSourceRetries(fc)' in client,
}
for label,ok in checks.items():
    if not ok: raise AssertionError('FAIL '+label)
    print('PASS',label)
print('PASS V8.6.10 static source audit (not a Windows MFC build)')
