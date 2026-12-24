"""Run with Python 3.9+ and C++17 (VS Developer Prompt, g++ or clang++).

Compile the current selection, dispatch and initial-start code with local stubs.
No real registry, service, UAC, UI, or sync activity. No administrator rights.
"""

from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / "FileClient/ServiceInstaller.cpp").read_text(encoding="utf-8-sig")
HEADER = (ROOT / "FileClient/ServiceInstaller.h").read_text(encoding="utf-8-sig")
HOST = (ROOT / "FileSyncManager/ManagerHost.h").read_text(encoding="utf-8-sig")


def fragment(start, end, source=SOURCE):
    first = source.index(start)
    return source[first:source.index(end, first + len(start))]


FIXTURE = r'''
#include <cassert>
#include <iostream>
#include <algorithm>
#include <vector>
#include <string>
#include <string_view>
#include <filesystem>
namespace fs = std::filesystem;
using DWORD = unsigned long;
constexpr DWORD ERROR_SUCCESS=0, ERROR_ACCESS_DENIED=5, ERROR_GEN_FAILURE=31, ERROR_NOT_ENOUGH_MEMORY=8,
    ERROR_INVALID_DATA=13, ERROR_INVALID_PARAMETER=87, ERROR_NOT_FOUND=1168, ERROR_ALREADY_EXISTS=183,
    ERROR_DUP_NAME=52, ERROR_FILE_INVALID=1006, ERROR_WRONG_DISK=34, ERROR_BUSY=170;
constexpr DWORD SERVICE_RUNNING=4, SERVICE_STOPPED=1, INVALID_FILE_ATTRIBUTES=0xffffffffu,
    FILE_ATTRIBUTE_DIRECTORY=0x10, FILE_ATTRIBUTE_REPARSE_POINT=0x400;
@ACTION@
namespace filesync_manager {
@ARGUMENTS@
}

namespace client_service {
struct SourceStatus {std::wstring id, watchRoot;};
constexpr size_t MaxSources=64;
std::vector<SourceStatus> paths;
DWORD listError=0;
DWORD RegisteredPaths(std::vector<SourceStatus>& all, bool skipUnreadable=false) {
    assert(skipUnreadable); // A different, unavailable source must not block this one.
    all=paths; return listError;
}
}
struct SetupError {std::wstring message; DWORD code;};
void Check(DWORD error,const std::wstring& message) {if(error)throw SetupError{message,error};}
bool PathEquals(const std::wstring& a,const std::wstring& b){return a==b;}
bool held=false, busy=false;
struct UpdateLock {
 explicit UpdateLock(DWORD){if(busy)throw SetupError{L"Busy",ERROR_BUSY};assert(!held);held=true;}
 ~UpdateLock(){assert(held);held=false;}
};
int checks=0,enables=0;
namespace filesync_manager {
 DWORD CheckSource(const std::wstring&,std::wstring& detail) noexcept{assert(held);++checks;detail=L"read-only";return ERROR_SUCCESS;}
 DWORD EnableForSource(const std::wstring&,std::wstring& detail) noexcept{assert(held);++enables;detail=L"failed";return ERROR_ACCESS_DENIED;}
}
void RequireElevatedAdmin(){}
void ValidateControlImage(int){}
int CurrentImage(){return 0;}
std::vector<client_service::SourceStatus> selected;
ManagerAction actionSeen=ManagerAction::Enable;
int dialogs=0, shown=0;
void ShowError(const SetupError&){++shown;}
struct ManagerDialog{
 ManagerDialog(const std::vector<client_service::SourceStatus>& s,ManagerAction a){selected=s;actionSeen=a;}
 int DoModal(){return ++dialogs;}
};
@DISPATCH@
@SELECTION@
@COMMAND@
    return false;
}
std::wstring Id(int i){auto x=std::to_wstring(i);return std::wstring(64-x.size(),L'A')+x;}
bool reject(std::wstring ids){
 int before=dialogs;
 try{AttachExisting(ids, ManagerAction::Enable);return false;}catch(const SetupError&){return before==dialogs;}
}
DWORD marker, managerErrorForTest, confirmError;
std::string calls;
DWORD Attributes(const fs::path&){return marker;}
void ConfigureRecovery(int){calls+='R';}
void EnableAutomatic(int){calls+='A';}
void StartAndWait(int){calls+='S';}
namespace filesync_manager {
 DWORD EnableNewSource(const std::wstring&,std::wstring&){calls+='M'; return managerErrorForTest;}
 DWORD ConfirmNewSource(const std::wstring&,std::wstring&){calls+='C'; return confirmError;}
}
@MARKER@
void newSource(bool alreadyPublished, std::wstring& managerWarning){
    struct {DWORD dwCurrentState;} status{SERVICE_STOPPED};
    struct {int get(){return 0;}} service;
    const fs::path logs=L"Logs";
    const std::wstring watch=L"D:\\Source", id=Id(0);
@NEW_SOURCE@
}
void testInitialStart(){
    auto run=[](bool published,DWORD attributes,DWORD tracking,DWORD readiness){
        marker=attributes;managerErrorForTest=tracking;confirmError=readiness;calls.clear();
        std::wstring warning;
        newSource(published,warning);
        return warning;
    };
    assert(run(true,INVALID_FILE_ATTRIBUTES,0,0).empty()&&calls.empty());
    assert(run(false,INVALID_FILE_ATTRIBUTES,0,0).empty()&&calls=="RMSAC");
    assert(run(false,0,0,0).empty()&&calls=="RMA"); // manual stop, no start
    assert(!run(false,0,ERROR_ACCESS_DENIED,0).empty()&&calls=="RMA");
    assert(!run(false,INVALID_FILE_ATTRIBUTES,ERROR_ACCESS_DENIED,0).empty()&&calls=="RMSA");
    assert(!run(false,INVALID_FILE_ATTRIBUTES,0,ERROR_BUSY).empty()&&calls=="RMSAC");
    for(DWORD e:{ERROR_ALREADY_EXISTS,ERROR_DUP_NAME,ERROR_WRONG_DISK,ERROR_BUSY,
                 ERROR_FILE_INVALID,ERROR_INVALID_DATA}){
        assert(!run(false,INVALID_FILE_ATTRIBUTES,e,0).empty()&&calls=="RM");
    }
    for(DWORD attr:{FILE_ATTRIBUTE_DIRECTORY,FILE_ATTRIBUTE_REPARSE_POINT}){
        try{run(false,attr,0,0);assert(false);}
        catch(const SetupError& e){assert(e.code==ERROR_INVALID_DATA&&calls=="RM");}
    }
    std::cout<<"PASS registration fallback, 6 conflicts, manual stop, invalid markers, readiness and preserved stopped services.\n";
}
int main(){
 testInitialStart();
 std::wstring ids;
 for(int i=0;i<64;++i){
  client_service::paths.push_back({Id(i),L"D:\\Folder "+std::to_wstring(i)});
  if(i)ids+=L",";
  ids+=Id(i);
  assert(ids.size()==65u*(i+1)-1);
  for(auto action : {ManagerAction::CheckOnly,ManagerAction::Enable}){
   std::wstring command = action==ManagerAction::CheckOnly? filesync_manager::checkArg : filesync_manager::adoptArg;
   assert(HandleSetupCommandLine(command+ids));
   assert(actionSeen==action && selected.size()==i+1);
   for(int j=0;j<=i;++j)assert(selected[j].id==Id(j));
  }
 }
 assert(dialogs==128 && shown==0);
 assert(!HandleSetupCommandLine(L"--unrelated"));
 assert(reject(L"")&&reject(L",")&&reject(Id(0)+L",")&&reject(Id(1)+L","+Id(1))&&reject(Id(1)+Id(2))&&reject(Id(0)+L";"+Id(1)));
 assert(reject(Id(65))&&reject(ids+L","+Id(65))&&reject(Id(0)+L",,"+Id(1))&&reject(Id(2).substr(1)));
 auto first=client_service::paths.front();
 auto r=ProcessManagerSource(first,ManagerAction::CheckOnly);
 assert(!held && !r.error && r.detail==L"read-only" && checks==1 && enables==0);
 r=ProcessManagerSource(first,ManagerAction::Enable);
 assert(!held && r.error==ERROR_ACCESS_DENIED && r.detail==L"failed" && enables==1);
 first.watchRoot=L"D:\\Replaced";
 assert(ProcessManagerSource(first,ManagerAction::Enable).error==ERROR_NOT_FOUND);
 client_service::listError=ERROR_INVALID_DATA;
 assert(ProcessManagerSource(first,ManagerAction::Enable).error==ERROR_INVALID_DATA);
 busy=true;
 assert(ProcessManagerSource(first,ManagerAction::Enable).error==ERROR_BUSY);
 assert(!held && checks==1 && enables==1);
 std::cout<<"PASS 128 valid selections (Check and Enable, 1..64), 10 invalid selections, read-only routing, lock, changed path, failed lookup and failed enable.\n";
}
'''


def fixture():
    segments = {
        "ACTION": fragment("enum class ManagerAction", "}", HEADER) + "};",
        "ARGUMENTS": fragment("inline constexpr wchar_t adoptArg", "DWORD DispatchEmbedded", HOST),
        "DISPATCH": fragment("struct ManagerResult {", "// This dialog runs in the elevated helper."),
        "SELECTION": fragment("static void AttachExisting(", "static void OfferExisting("),
        "COMMAND": fragment("bool HandleSetupCommandLine(", "    if (arguments.rfind(EnrollmentArgument"),
        "MARKER": fragment("bool ManualStopMarker(", "void Enroll("),
        "NEW_SOURCE": fragment("if (alreadyPublished && status.dwCurrentState", "    } catch (...) {"),
    }
    code = FIXTURE
    for slot, segment in segments.items():
        if not segment or code.count(f"@{slot}@") != 1:
            raise ValueError(slot)
        code = code.replace(f"@{slot}@", segment)
    return code


def main():
    compiler = shutil.which("cl") or shutil.which("g++") or shutil.which("clang++")
    if not compiler:
        raise SystemExit("Use a Visual Studio Developer Prompt or install a C++17 compiler.")
    with tempfile.TemporaryDirectory(prefix="filesync-selection-") as directory:
        root = Path(directory)
        source = root / "SelectionTests.cpp"
        source.write_text(fixture(), encoding="utf-8")
        binary = root / "SelectionTests.exe"
        if Path(compiler).stem.lower() == "cl":
            flags = ["/nologo", "/std:c++17", "/EHsc", "/utf-8", "/UNDEBUG", f"/Fe{binary}"]
        else:
            flags = ["-std=c++17", "-UNDEBUG", "-o", str(binary)]
        subprocess.run([compiler, *flags, str(source)], cwd=root, check=True)
        subprocess.run([str(binary)], cwd=root, check=True)


if __name__ == "__main__":
    main()
