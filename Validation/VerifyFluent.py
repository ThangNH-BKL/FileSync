"""Compare this source tree with the supplied, unmodified upstream Source.zip.

Run python Validation/VerifyFluent.py path/to/Source.zip. No extraction or
application execution. The allowlist covers existing files with visual edits.
"""
from pathlib import Path
from zipfile import ZipFile
import re
import sys

root = Path(__file__).resolve().parents[1]
allowed = {
    "FileServer/CFServerDlg.cpp", "FileServer/CFServerDlg.h", "FileServer/FileServer.rc",
    "FileServer/SimpleExeCopyDialog.cpp", "FileServer/resource.h",
    "FileClient/CFClientApp.cpp", "FileClient/CFClientDlg.cpp", "FileClient/CFClientDlg.h",
    "FileClient/FileClient.rc", "FileClient/ServiceInstaller.cpp", "FileClient/resource.h"
}
def require(ok, message):
    if not ok:
        raise RuntimeError(message)

def controls(text):
    # Include native edits, pickers, buttons, list views and trees, in tab order.
    return [re.search(r"\b(?:IDC_\w+|IDOK|IDCANCEL)\b", s).group()
            for s in text.splitlines()
            if re.match(r"^\s*(CONTROL|EDITTEXT|PUSHBUTTON|DEFPUSHBUTTON|LISTBOX)\s", s)]

def ids(text):
    return dict(re.findall(r"^#define\s+(IDC_\w+|IDD_\w+)\s+(\S+)",text,re.M))

def callbacks(text):
    return re.findall(r"^\s*(ON_(?:BN_CLICKED|NOTIFY|COMMAND|MESSAGE|EN_CHANGE)\(.+?\))\s*$", text,re.M)

with ZipFile(sys.argv[1]) as z:
    files = [e.filename for e in z.infolist() if not e.is_dir()]
    changed = {n for n in files if n in allowed and (root/n).read_bytes() != z.read(n)}
    for n in files:
        require(n in allowed or (root/n).read_bytes() == z.read(n), "Unexpected edit: "+n)
    print("PASS",len(files)-len(changed),"of",len(files),"original files byte-identical")
    print("PASS changed originals limited to", len(changed), "reviewed UI files")
    for n in sorted(changed):
        old=z.read(n).decode("utf-8-sig").replace("\r\n","\n")
        new=(root/n).read_text(encoding="utf-8-sig")
        if n.endswith(".rc"):
            require(controls(old)==controls(new), n+": changed control order or identifier")
            print("PASS",n,len(controls(old)),"interactive IDs and order")
        if n.endswith("resource.h"):
            require(ids(old).items()<=ids(new).items(),n+": ID renumbered")
            print("PASS",n,"existing numeric IDs preserved")
        if n.endswith(".cpp"):
            require(callbacks(old)==callbacks(new),n+": changed command routing")
            if n.endswith("ServiceInstaller.cpp"):
                # Decorators are standalone additions to the existing dialog code.
                stripped="\n".join(line for line in new.split("\n") if not re.match(
                    r'^\s*(#include "ClientVisuals.h"|fsyn::client_ui::Form\(|surface_\.|fsyn::fluent::Surface surface_)', line))
                require(stripped==old,"Service code changed outside view decoration")
                print("PASS service installer only has additive view decorations")
    print("PASS command, notification and application message bindings")
