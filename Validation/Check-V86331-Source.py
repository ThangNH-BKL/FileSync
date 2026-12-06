#!/usr/bin/env python3
"""Reproducible V8.6.33.1 baseline/scope audit; this does not compile Windows code.

Example:
  python Validation/Check-V86331-Source.py --baseline /path/to/original/FileSync
  python Validation/Check-V86331-Source.py --baseline-zip /path/to/original.zip

Both inputs may be supplied to verify the extracted baseline against the ZIP.
Only an explicitly supplied --report file is written.
"""
import argparse
import difflib
import hashlib
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path
from zipfile import ZipFile


ZIP_SHA256 = "f333add57ef95a1cbc61b031ae0aa0a47194c64ca29fa0761833ffc0b2aba3f2"
APP_DIRS = {"Common", "FileClient", "FileServer"}
CHANGED_COMMON = {
    "Common/Callbacks.h", "Common/ClientEngine.cpp", "Common/ClientEngine.h",
    "Common/ClientSession.cpp", "Common/ClientSession.h", "Common/Protocol.h",
    "Common/ServerEngine.cpp", "Common/ServerEngine.h",
    "Common/Common.vcxproj", "Common/Common.vcxproj.filters",
}
CHANGED_APP = CHANGED_COMMON | {
    "FileClient/CFClientDlg.cpp", "FileClient/CFClientDlg.h",
    "FileClient/FileClient.rc", "FileClient/FileClient.vcxproj",
    "FileClient/FileClient.vcxproj.filters", "FileServer/CFServerDlg.cpp",
    "FileServer/CFServerDlg.h", "FileServer/FileServer.rc",
    "FileServer/FileServer.vcxproj", "FileServer/FileServer.vcxproj.filters",
    "FileServer/resource.h", "FileClient.sln", "FileSync.sln",
}
ADDED_APP = {
    "Common/ExeCopyPolicy.h", "Common/ExeCopyWin.h",
    "FileClient/ClientCopyGuard.h", "FileServer/SimpleExeCopy.h",
    "FileServer/SimpleExeCopyDialog.h", "FileServer/SimpleExeCopyDialog.cpp",
}
OBSERVATION = {
    "Common/Callbacks.h": "Adds an optional UI callback for the new Exit request.",
    "Common/ClientEngine.h": "Declares Exit dispatch and a read-only final Stop-health observer.",
    "Common/ClientEngine.cpp": "Observes existing WAL Stop health; dispatches the new frame in both receive loops. Existing synchronization branches are preserved.",
    "Common/ClientSession.h": "Adds one bounded pending Exit request, its deadline, and session-thread sender declarations.",
    "Common/ClientSession.cpp": "Queues/sends the new request on the existing session thread; readiness is tied to the existing handshake and cancellation.",
    "Common/Protocol.h": "Adds message ID 34 only; protocol version and pre-existing enum values remain unchanged.",
    "Common/ServerEngine.h": "Declares the exact HostKey/IP/watchRoot Exit dispatcher.",
    "Common/ServerEngine.cpp": "Adds the exact-session dispatcher; the rest of the file is unchanged.",
    "Common/Common.vcxproj": "Adds the two feature-header project entries.",
    "Common/Common.vcxproj.filters": "Adds the two feature-header filter entries.",
}


def check(condition, message):
    if not condition:
        raise AssertionError(message)


def decode(data):
    return data.decode("utf-8-sig").replace("\r\n", "\n")


def replace_once(text, before, after=""):
    check(text.count(before) == 1, "Expected one reviewed hook: " + repr(before[:95]))
    return text.replace(before, after, 1)


def remove_between(text, start, end):
    check(text.count(start) == 1, "Expected one new function start: " + start)
    begin = text.index(start)
    finish = text.index(end, begin)
    return text[:begin] + text[finish:]


def without_copy_extensions(name, text):
    """Remove only reviewed new hooks, then compare all remaining source to V33.

    This deliberately fails when any other line changes. It does not infer that
    the new feature itself is correct; that requires separate review/tests.
    """
    if name in {"Common/Callbacks.h", "Common/ClientSession.h", "Common/ServerEngine.h"}:
        text = replace_once(text, '#include "ExeCopyPolicy.h"\n')
    if name == "Common/Callbacks.h":
        text = replace_once(text,
            "    // Client-only: a bounded request on the established Server connection.\n"
            "    // UI must validate the current installation/boot before orderly Exit.\n"
            "    virtual void OnClientExitForCopy(const exe_copy::Record&) {}\n\n")
    elif name == "Common/Protocol.h":
        text = replace_once(text,
            "    CLIENT_EXIT_FOR_COPY  = 34, // Server -> Client: fixed ExeCopyPolicy Request; UI owns safe Exit\n")
    elif name == "Common/ClientEngine.h":
        for part in [
            "    // Read after Stop, before destroying the engine. A disconnect is not this proof.\n"
            "    bool LastDurableStopHealthy() const { return lastDurableStopHealthy_.load(); }\n",
            "    void HandleExitForCopy(const std::vector<uint8_t>& payload);\n",
            "    std::atomic<bool>     lastDurableStopHealthy_{false};\n",
        ]:
            text = replace_once(text, part)
    elif name == "Common/ClientEngine.cpp":
        for part in [
            "#include <algorithm>\n",
            "    lastDurableStopHealthy_.store(false);\n",
            "    // A healthy durable Stop is required only for the new EXE-copy receipt.\n"
            "    // Normal sync/Stop behavior is unchanged. RAM-only/test queues cannot\n"
            "    // attest that pending events survived process exit.\n"
            "    bool durableStopHealthy=false;\n",
            "        durableStopHealthy=walHealthy_.load()&&st.healthy;\n",
            "    lastDurableStopHealthy_.store(durableStopHealthy);\n",
            "        case MsgType::CLIENT_EXIT_FOR_COPY:\n"
            "            HandleExitForCopy(payload);\n"
            "            break;\n",
        ]:
            text = replace_once(text, part)
        text = remove_between(text,
            "void ClientEngine::HandleExitForCopy(", "void ClientEngine::HandleFrame(")
        text = replace_once(text,
            "                if (type == MsgType::CLIENT_EXIT_FOR_COPY) {\n"
            "                    // This nested receive loop owns the socket while waiting\n"
            "                    // for V5_NEED. Preserve its ACK state until UI Stop cancels\n"
            "                    // the transfer, or keep waiting if the UI rejects the job.\n"
            "                    HandleExitForCopy(resp);\n"
            "                    continue;\n"
            "                } else if (type == MsgType::HEARTBEAT) {\n",
            "                if (type == MsgType::HEARTBEAT) {\n")
    elif name == "Common/ClientSession.h":
        for part in [
            "#include <chrono>\n", "class FrameCodec;\n",
            "    // Bounded enqueue only; the owning session thread performs network I/O.\n"
            "    bool EnqueueExitForCopy(const exe_copy::Record& request,std::string& error);\n",
            "    bool SendPendingExitForCopy(FrameCodec& codec);\n",
            "    std::atomic<bool> exitCopyReady_{false};\n"
            "    std::mutex exitCopyMu_;\n"
            "    exe_copy::Record exitCopyRequest_{};\n"
            "    bool exitCopyPending_=false,exitCopyOutstanding_=false;\n"
            "    std::chrono::steady_clock::time_point exitCopyDeadline_{};\n",
        ]:
            text = replace_once(text, part)
    elif name == "Common/ClientSession.cpp":
        for part in [
            "    exitCopyReady_.store(false);\n",
            "    exitCopyReady_.store(true);\n",
            "        if(!SendPendingExitForCopy(fc))break;\n",
        ]:
            text = replace_once(text, part)
        text = remove_between(text,
            "bool ClientSession::EnqueueExitForCopy(", "void ClientSession::SetInWindow(")
    elif name == "Common/ServerEngine.h":
        text = replace_once(text,
            "    // True means queued on one matching live session, never that Client exited.\n"
            "    bool RequestClientExitForCopy(const std::string& hostKey,const std::string& peerIp,\n"
            "        const std::string& watchRoot,const exe_copy::Record& request,std::string& error);\n")
    elif name == "Common/ServerEngine.cpp":
        text = remove_between(text,
            "\n\nbool ServerEngine::RequestClientExitForCopy(", "\n} // namespace fsyn")
    elif name == "Common/Common.vcxproj":
        for header in ["ExeCopyPolicy.h", "ExeCopyWin.h"]:
            text = replace_once(text, '    <ClInclude Include="' + header + '" />\n')
    elif name == "Common/Common.vcxproj.filters":
        for header in ["ExeCopyPolicy.h", "ExeCopyWin.h"]:
            text = replace_once(text,
                '    <ClInclude Include="' + header + '"><Filter>Header</Filter></ClInclude>\n')
    else:
        raise AssertionError("No reviewed removal rule for " + name)
    return text


def directory_files(root):
    return {p.relative_to(root).as_posix(): p.read_bytes()
            for p in root.rglob("*") if p.is_file() and "__pycache__" not in p.parts}


def xml_structure(root, baseline, lines):
    ns = {"m": "http://schemas.microsoft.com/developer/msbuild/2003"}
    for folder in ["Common", "FileClient", "FileServer"]:
        project = root / folder / (folder + ".vcxproj")
        for path in [project, Path(str(project) + ".filters")]:
            doc = ET.parse(path)
            for tag in ["ClInclude", "ClCompile", "ResourceCompile", "ProjectReference"]:
                for node in doc.findall(".//m:" + tag, ns):
                    include = node.get("Include")
                    if include:
                        check((path.parent / include.replace("\\", "/")).is_file(),
                              str(path) + " references missing " + include)
            lines.append("PASS XML/source inputs: " + path.relative_to(root).as_posix())
        old = ET.fromstring(baseline[project.relative_to(root).as_posix()])
        new = ET.parse(project).getroot()
        for tag in ["Target", "Import", "PreBuildEvent", "PostBuildEvent", "CustomBuild"]:
            a = [ET.tostring(x).strip() for x in old.findall(".//m:" + tag, ns)]
            b = [ET.tostring(x).strip() for x in new.findall(".//m:" + tag, ns)]
            check(a == b, "Build tool/action/import changed: " + folder + "/" + tag)
    for path in sorted(root.glob("*.sln")):
        text = path.read_text(encoding="utf-8-sig")
        check(text.rstrip().endswith("EndGlobal"), "Trailing solution content: " + path.name)
        original = decode(baseline[path.name])
        check(text.rstrip() == original[:original.index("\nEndGlobal") + len("\nEndGlobal")].rstrip(),
              "Solution project/configuration data changed: " + path.name)
        lines.append("PASS solution prefix preserved, clean EndGlobal: " + path.name)
    resource = (root / "FileServer/resource.h").read_text(encoding="utf-8-sig")
    values = {}
    names = set()
    for name, value in re.findall(r"^#define\s+(\w+)\s+(\d+)\s*$", resource, re.M):
        check(value not in values, "Duplicate resource ID: " + name + "/" + values.get(value, ""))
        values[value] = name
        names.add(name)
    rc = (root / "FileServer/FileServer.rc").read_text(encoding="utf-8-sig")
    referenced = set(re.findall(r"\b(?:IDC_COPY_\w+|IDC_BTN_EXE_COPY|IDD_SIMPLE_EXE_COPY)\b", rc))
    check(referenced <= names, "Undefined copy dialog/control resource IDs")
    check("IDD_SIMPLE_EXE_COPY" in referenced and "IDC_BTN_EXE_COPY" in referenced,
          "Missing copy dialog or Server button")
    lines.append("PASS Server resource IDs unique and copy dialog IDs defined.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path, help="Extracted original V33 FileSync directory")
    parser.add_argument("--baseline-zip", type=Path, help="Original user-uploaded V33 ZIP")
    parser.add_argument("--report", type=Path, help="Write source-audit evidence here")
    args = parser.parse_args()
    if not args.baseline and not args.baseline_zip:
        parser.error("Supply --baseline or --baseline-zip. The original V33 is required for a meaningful comparison.")
    root = Path(__file__).resolve().parents[1]
    lines = ["V8.6.33.1 baseline and change-scope source audit", "",
             "Native Windows/MSVC/MFC build and live TCP/SMB tests: NOT RUN.",
             "Baseline ZIP SHA256: " + ZIP_SHA256]
    baseline = directory_files(args.baseline) if args.baseline else None
    if args.baseline_zip:
        check(hashlib.sha256(args.baseline_zip.read_bytes()).hexdigest() == ZIP_SHA256,
              "Original ZIP SHA256 mismatch")
        with ZipFile(args.baseline_zip) as archive:
            entries = [x for x in archive.infolist() if not x.is_dir()]
            check(all(x.filename.startswith("FileSync/") for x in entries), "Unexpected ZIP roots")
            zipped = {x.filename[len("FileSync/"):]: archive.read(x) for x in entries}
        check(len(zipped) == 416, "Unexpected ZIP file count")
        if baseline is not None:
            check(baseline == zipped, "Extracted baseline differs from the verified original ZIP")
            lines.append("PASS extracted baseline matches all 416 original ZIP files byte for byte.")
        else:
            baseline = zipped
        lines.append("PASS original ZIP provenance verified by SHA256.")
    else:
        lines.append("ZIP hash supplied as reference; ZIP provenance not checked in this invocation.")
    current = directory_files(root)
    changed = sorted(name for name in baseline.keys() & current.keys() if baseline[name] != current[name])
    added = sorted(current.keys() - baseline.keys())
    removed = sorted(baseline.keys() - current.keys())
    check(not removed, "Baseline files removed: " + repr(removed))
    app_changed = {name for name in changed if name.split("/")[0] in APP_DIRS or name.endswith(".sln")}
    app_added = {name for name in added if name.split("/")[0] in APP_DIRS}
    check(app_changed == CHANGED_APP, "Unexpected/missing application changes: " + repr(app_changed ^ CHANGED_APP))
    check(app_added == ADDED_APP, "Unexpected/missing application additions: " + repr(app_added ^ ADDED_APP))
    lines += ["PASS no baseline files deleted.",
              "PASS exactly 23 reviewed application/solution files changed; exactly 6 feature files added.", ""]
    common_changed = {name for name in changed if name.startswith("Common/")}
    check(common_changed == CHANGED_COMMON, "Unexpected changed Common files")
    for name in sorted(CHANGED_COMMON):
        check(without_copy_extensions(name, decode(current[name])) == decode(baseline[name]),
              "Existing Common logic/build content changed outside reviewed additions: " + name)
    lines.append("PASS removing only reviewed Exit/observer additions restores all 8 modified Common code files exactly to V33 (UTF-8/BOM/newline normalized).")
    lines.append("PASS removing the two added header entries restores both Common project files exactly to V33.")
    common_unchanged = sorted(name for name in baseline if name.startswith("Common/") and name not in CHANGED_COMMON)
    check(all(baseline[name] == current[name] for name in common_unchanged), "Common core changed")
    lines.append("PASS all other " + str(len(common_unchanged)) + " original Common files are byte-for-byte unchanged.")
    lines.append("PASS existing protocol version, enum values, frame codec, and wire serializers remain unchanged; new message ID is 34.")
    lines += ["", "Actual Common changes and their scope:"]
    for name in sorted(CHANGED_COMMON):
        lines.append("- " + name + ": " + OBSERVATION[name])
    added_lines = []
    for name in sorted(app_changed | app_added):
        after = decode(current[name]).splitlines()
        before = decode(baseline[name]).splitlines() if name in baseline else []
        for line in difflib.unified_diff(before, after):
            if line.startswith("+") and not line.startswith("+++"):
                added_lines.append(name + ":" + line[1:])
    forbidden = re.compile(
        r"\b(?:WinVerifyTrust|CertOpenStore|CertOpenSystemStore[AW]?|CreateProcess[AW]?|"
        r"CreateProcessAsUser[AW]?|ShellExecute[AW]?|ShellExecuteEx[AW]?|WinExec|system|_wsystem|_?popen)\s*\("
        r"|Get-AuthenticodeSignature|Set-AuthenticodeSignature|\bsigntool\b|FileSyncSigning"
        r"|RemoteExitOperatorSid|FileSync\.SimpleUpdate|Invoke-Command|Enable-PSRemoting"
        r"|\b(?:powershell|pwsh|python3?)\.exe\b", re.I)
    check(not [line for line in added_lines if forbidden.search(line)],
          "New signing/credential/script/process-launch API detected")
    check(not [name for name in app_added if re.search(r"(?:V8[._]6[._](?:3[4-9]|4[01])|RemoteDeployment)", name, re.I)],
          "Later updater source imported")
    lines += ["", "PASS added application lines contain no signing/certificate-store, WinRM/PowerShell, Python launch, or process-start API from the later updater versions.",
              "The application source additions are restricted to the six V33 copy/Exit files. Existing baseline APIs are preserved.",
              "This text/API scan supports the reviewed diff; it is not a runtime test or an exhaustive security proof.", ""]
    xml_structure(root, baseline, lines)
    lines += ["", "All modified existing files:"] + ["- " + name for name in changed]
    lines += ["", "All added files at audit time:"] + ["- " + name for name in added]
    lines += ["", "Unchanged original Common files (SHA256):"]
    lines += [hashlib.sha256(current[name]).hexdigest() + "  " + name for name in common_unchanged]
    lines += ["", "Conclusion: WAL/queue/index, watcher, snapshot, delta, commit, retry/reconnect, retention, and health algorithms remain the V33 baseline. The modified receive loops recognize one additional Exit-control frame, and completed Stop exposes its health to the new lifecycle receipt.",
              "No claim is made that native Windows compilation, SMB replacement, GUI behavior, or fault scenarios passed."]
    report = "\n".join(lines) + "\n"
    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(report, encoding="utf-8")
    print(report)


if __name__ == "__main__":
    try:
        main()
    except (AssertionError, OSError, ValueError, ET.ParseError) as error:
        print("FAIL SOURCE AUDIT: " + str(error), file=sys.stderr)
        sys.exit(1)
