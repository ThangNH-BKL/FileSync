from pathlib import Path
root=Path(__file__).resolve().parent.parent
r=lambda p:(root/p).read_text(encoding='utf-8-sig')
server=r('FileServer/CFServerDlg.cpp')
client=r('FileClient/CFClientDlg.cpp')
server_app=r('FileServer/CFServerApp.cpp')
client_app=r('FileClient/CFClientApp.cpp')
guard=r('Common/WinSingleInstance.h')
checks={
 'V8.6.12 server UI label': 'FileServer V8.6.33 - File Sync' in server,
 'V8.6.12 client UI label': 'FileClient V8.6.33 - File Sync' in client,
 'IP Tree virtualization before disk enumeration': 'ui_tree_scan::ShouldEnumerate' in server and 'node==treeRoot_, treeFiles_.GetParentItem(node)==treeRoot_' in server,
 'ServerRoot-scoped cached HostRoots avoid cross-root phantom paths': 'ProfileSection(loadedTreeRoot_)' in server and 'HostRootsScopedMigrationV8612' in server,
 'Tree clears nodes and storage cache each reload': all(x in server for x in ('treeFiles_.DeleteAllItems()', 'treeNodeCache_.clear()', 'treeStoragePaths_.clear()', 'storedHostRoots_.clear()', 'clientPresence_.Clear()', 'treeQueue_.clear()')),
 'HostKey list removes stale rows': 'listClients_.GetItemCount()-1' in server,
 'Client 9000 -> 9797 migration': 'MigrateLegacyClientPort' in client and 'savedPort=L"9797"' in client and 'WriteProfileString(L"Client",L"Port",savedPort)' in client,
 'Server unchanged port settings': 'GetProfileString(L"Server", L"Port", L"9000")' in server,
 'Separate machine-wide Server and Client-by-dir guards': 'ServerKey()' in server_app and 'ClientKeyForDirectory(dir)' in client_app,
 'Server startup guard before dialog': server_app.index('AcquireOrReplace') < server_app.index('CFServerDlg dlg'),
 'Client startup opens the running instance before creating a dialog': client_app.index('AcquireOrShow') < client_app.index('CFClientDlg dlg'),
 'Guard window identity on both dialogs': 'ServerGuard().AttachWindow' in server and 'ClientGuard().AttachWindow' in client,
 'Guard window cleanup on both dialogs': 'ServerGuard().DetachWindow' in server and 'ClientGuard().DetachWindow' in client,
 'Both apps process replacement messages': all("ON_REGISTERED_MESSAGE(WM_INSTANCE_EXIT" in c for c in (server,client)) and "ExitApplication();" in server and 'ExitApplication("instance exit request");' in client,
 'Both tray Exit starts watchdog and normal Stop': all(all(x in c for x in ('ArmExitWatchdog()', 'OnClose();')) for c in (server,client)),
 'Informed consent before bounded forced exit': 'MB_YESNO|MB_ICONWARNING|MB_DEFBUTTON2' in guard and '::TerminateProcess(process' in guard,
 'Watchdog terminates THIS process, not all background apps': '::TerminateProcess(::GetCurrentProcess()' in guard,
 'Mutex abandons/crash recovery': 'wait==WAIT_ABANDONED' in guard,
 'No publisher or log rotation': not (root/'Tools/LiveLogPublisherWin.cpp').exists() and not (root/'Common/ProducerLogRotation.h').exists(),
 'Protocol v10 (explicit retention ACK)': 'kVersion      = 13' in r('Common/Protocol.h'),
}
for label,ok in checks.items():
 if not ok:raise AssertionError('FAIL '+label)
 print('PASS',label)
