# Independent Client Exit and integration review

Scope: source review of `FileClient/ClientCopyGuard.h`, changes to `CFClientDlg.cpp/.h` against the uploaded V8.6.33 baseline, and the Server copy/dialog integration. This is a read-only review of those files; it is not a Windows runtime test.

## Findings

No new blocking defect was identified in the reviewed stop/receipt/lifetime path. The following properties are visible in the implementation:

1. Client startup holds the lifecycle record and executable read handles. `ClientCopyGuard` intentionally releases ownership without closing those last handles during C++ destruction, leaving Windows process teardown to close them. A published stop record alone therefore does not mean the process has exited.
2. A remote request must name the current root and boot instance, use the Request record type, match the active watch folder, and match the per-job intent file. The Client holds the accepted intent until process exit. An intent deleted after an ordinary Server timeout makes a delayed request a no-op if the Client has not accepted it already.
3. The UI callback posts a local receipt time and checks the 30-second local age before accepting the request. It enters the existing asynchronous Stop flow. The new remote-copy call disables the existing 10-second forced-exit watchdog; the local tray Exit behavior remains as it was in V8.6.33.
4. The stop worker samples `LastDurableStopHealthy()` after `ClientEngine::Stop()` returns and before destroying the engine. Stop reports success only when the actor's final status and the existing WAL-health flag are both healthy. The UI publishes a clean receipt only with that result.
5. If durable stop or receipt publication fails for a remote copy, the UI cancels the accepted request and keeps the Client process present. The Server cannot acquire the exclusive lifecycle handle and does not replace the EXE.
6. Server snapshots distinguish a shared Running record from an exclusive clean-stopped record. The running probe explicitly permits the Client's existing write access. Copy waits for an exclusive guard and a job-matching Stopped record, then observes at least five seconds and checks the destination exclusively before replacement.
7. Source preparation and UNC work run on the dialog worker. Its published rows are mutex-protected; completion is atomic and the UI joins the worker before using final results. Closing the dialog or Server finishes the current HostKey before closing. Engine dispatch lifetime is protected by a shared dispatch object and mutex; stop clears its engine pointer before destruction.
8. The new wire command uses the existing framing and receive owners. Main receive and the nested V5 literal-ACK loop both route Exit requests without changing ACK state. No second Client receiver, idle update poller, certificate flow, PowerShell, remote process launcher, or automatic restart was added.

## Practical limits that remain explicit

- The original V8.6.33 Client cannot understand the new Exit command or publish the lifecycle record. Install and open the patched Client once before using the new Server feature for that machine.
- A running but disconnected Client cannot receive a TCP Exit request. It must reconnect or be exited locally before copy. An already clean-stopped patched Client can be copied without a live session.
- Snapshot generation and long hash/planning operations do not add a new receive loop. An Exit request can wait in the TCP buffer; an ordinary Server timeout removes its unaccepted intent. If Client accepted just before timeout and holds the intent, the Server reports that it may still be stopping and leaves the executable untouched.
- Abrupt Server process death can leave an unaccepted intent file. The current design does not implement a cross-process lease or delete-on-close cancellation of that case. Do not claim that force-closing Server always cancels a buffered Exit request.
- Windows/SMB calls can block beyond the application's polling interval. The two-minute clean-stop polling window is not an end-to-end UNC I/O deadline.
- The portable tests cover the production policy and decoder, not the Win32/MFC/file-sharing implementation. Native Windows build, SMB behavior, and live-process tests were not run in this environment.

## Required native acceptance scenarios

1. Active sync, paused host, V5 literal transfer, and a snapshot lasting beyond the Server wait: request copy and observe graceful Stop, matching proof, or cancellation without replacement as applicable.
2. Force-kill or crash the Client before it writes a clean receipt: Server must refuse replacement even when the TCP connection has closed.
3. Simulate WAL/flush failure or prolonged stop: remote Exit must not use the forced watchdog; Server must not report COPIED without the matching clean receipt and released process guard.
4. Attempt to reopen Client during the five-second delay and replacement: startup must respect the held lifecycle guard, and Server must preserve its normal cleanup path.
5. Exercise access denied, lost SMB connection during staging/replacement, a locked destination, changed EXE, changed root/boot/job, and two sequential copies while the Client remains stopped. Preserve and report backup/recovery paths on uncertain replacement.
6. Close the copy dialog and request Server tray Exit during a long operation: finish the current transaction and join its worker without a freed engine/UI callback.

## Executed portable validation

`Tests/Portable/test_v86331_exe_copy.cpp` uses the production `ExeCopyPolicy.h` implementation. GCC 14.2 C++17 with `-Wall -Wextra -Werror -pedantic` passed 63,999 checks. The same 63,999 checks passed with AddressSanitizer and UndefinedBehaviorSanitizer; LeakSanitizer was disabled for the ptrace container. Actual commands and outputs, including a corrected test-fixture compilation warning from the first sanitizer build, are in `policy_tests.txt`.
