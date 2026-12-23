// Build as a standalone test, never as part of the service. The scenarios
// use only private test fixtures and a fake transition table. No SCM writes.
#define wmain FileSyncManagerConsoleEntry
#include "Manager.cpp"
#undef wmain
#include <fstream>
#include <stdexcept>

namespace {
using namespace filesync_manager;
int checks=0;
void Test(bool result,int line){
    if(!result)throw std::runtime_error("failed check "+std::to_string(line));
    ++checks;
}
#define TEST(x) Test((x),__LINE__)
template<class F> void Throws(F f,DWORD code){
    try{f();}catch(const Problem& e){TEST(e.code==code);return;}
    throw std::runtime_error("expected exception");
}
// The workspace is user-writable. Inspect real file IDs without approving
// any user-owned directory as an actual service location.
struct FixturePin {
    Text Directory(const Text& path){
        Handle h(CreateFileW(path.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE,
            nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        Win(static_cast<bool>(h),L"open test directory");
        BY_HANDLE_FILE_INFORMATION info{};
        Win(GetFileInformationByHandle(h.h,&info),L"identify test directory");
        Require((info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)==0,L"symlink unexpected");
        return Fingerprint(info);
    }
};
struct FakeTransaction {
    int fail=0,step=0;
    Text old=L"D:\\Models\\Old",path=old,display=old,stable=old,wal=L"protected-WAL-001",next=L"D:\\Models\\New";
    bool journal=false,stopped=false,rollback=false;
    void Next(){if(++step==fail)throw Problem{ERROR_WRITE_FAULT,L"injected failure"};}
    void Prepare(){journal=true;stopped=true;}
    void Apply(){Next();path=next;Next();display=next;Next();}
    void Verify(){Next();stopped=false;}
    void Complete(){Next();journal=false;}
    void Rollback(){rollback=true;path=display=old;stopped=true;journal=false;}
};
void Rights(){
    constexpr auto changed=FILE_ADD_FILE|FILE_DELETE_CHILD|FILE_WRITE_ATTRIBUTES|DELETE|WRITE_DAC|WRITE_OWNER;
    for(auto pair:{std::make_pair(L"D:(A;;FA;;;BA)(A;;FR;;;BU)",true),
        std::make_pair(L"D:(A;ID;FA;;;BU)(A;;FA;;;BA)",false),
        std::make_pair(L"D:(A;OICI;FA;;;AU)",false),
        std::make_pair(L"D:(A;OICIIO;FA;;;AU)(A;;FR;;;AU)",true)}){
        PSECURITY_DESCRIPTOR sd=nullptr;
        Win(ConvertStringSecurityDescriptorToSecurityDescriptorW(pair.first,SDDL_REVISION_1,&sd,nullptr),L"ACL fixture");
        Local free(sd,LocalFree);
        PACL acl=nullptr;BOOL present=FALSE,defaulted=FALSE;
        Win(GetSecurityDescriptorDacl(sd,&present,&acl,&defaulted),L"Test ACL");
        const auto d=fsyn::installation_acl::Inspect(acl,changed,[](PSID sid){return IsWellKnownSid(sid,WinBuiltinAdministratorsSid);});
        TEST((d.error==ERROR_SUCCESS)==pair.second);
    }
}
void Files(){
    const auto base=fs::current_path()/(L"manager-fixture-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    TEST(fs::create_directory(base));
    auto a=base/L"Original",b=base/L"After move",c=base/L"Clone";
    TEST(fs::create_directory(a));
    const Text id(64,L'A');
    auto write=[&](fs::path file,const std::string& value){std::ofstream s(file,std::ios::binary|std::ios::trunc);s<<value;s.close();TEST(s.good());};
    write(a/marker,AsciiId(id));
    write(a/L"FileClient.exe","synthetic fixture bytes");
    auto crypto=[&](const fs::path& file){
        auto h=exe::OpenRead(file.wstring());
        exe::Digest d{};
        TEST(h&&exe::Hash(h.h,d));
        return d;
    };
    const auto hash=crypto(a/L"FileClient.exe");
    const auto before=FixturePin{}.Directory(a.wstring());
    TEST(before.size()==40);
    TEST(fsyn::source_retry::ProbeDirectory(a.wstring(),before)==ERROR_SUCCESS);
    TEST(fs::weakly_canonical(a).parent_path()==fs::weakly_canonical(base));
    TEST(!fs::exists(b));
    fs::rename(a,b);
    TEST(!fs::exists(a));
    TEST(FixturePin{}.Directory(b.wstring())==before);
    TEST(fsyn::source_retry::ProbeDirectory(b.wstring(),before)==ERROR_SUCCESS);
    auto all=[&]{
        return ScanCandidates<FixturePin>(base.wstring(),id,[](const Text& dir){return ReadIdentity(dir,false);});
    };
    TEST(Select(all(),{},base.wstring())==b.wstring());
    TEST(Select(all(),b.wstring(),base.wstring())==b.wstring());
    TEST(crypto(b/L"FileClient.exe")==hash);
    TEST(WorkerCommand((b/L"FileClient.exe").wstring(),id)==L"\""+(b/L"FileClient.exe").wstring()+L"\" --source-service "+id);
    TEST(fs::create_directory(c));
    write(c/marker,AsciiId(id));
    Throws([&]{Select(all(),{},base.wstring());},ERROR_DUP_NAME);
    TEST(fsyn::source_retry::ProbeDirectory(c.wstring(),before)==ERROR_FILE_INVALID);
    write(c/marker,"broken");
    Throws([&]{all();},ERROR_INVALID_DATA);
    TEST(fs::remove(c/marker));TEST(fs::remove(c));
    // D:\A -> D:\A\B with a recreated parent. Only the original directory
    // fingerprint, protected marker and enrolled image are eligible.
    fs::rename(b,a);
    TEST(fs::create_directory(b));
    const auto nested=b/L"Child";
    fs::rename(a,nested);
    TEST(fsyn::source_retry::ProbeDirectory(b.wstring(),before)==ERROR_FILE_INVALID);
    TEST(fsyn::source_retry::ProbeDirectory(nested.wstring(),before)==ERROR_SUCCESS);
    TEST(Equal(LocateDirectory(b.wstring(),before),nested.wstring()));
    TEST(Equal(LocateDirectory(a.wstring(),before),nested.wstring()));
    Text fake=before;fake[39]=fake[39]=='0'?'1':'0';
    Throws([&]{LocateDirectory(b.wstring(),fake);},ERROR_FILE_INVALID);
    fake=before;fake[0]=fake[0]=='0'?'1':'0';
    Throws([&]{LocateDirectory(b.wstring(),fake);},ERROR_WRONG_DISK);
    Throws([&]{LocateDirectory(b.wstring(),L"");},ERROR_INVALID_DATA);
    const auto found=ScanCandidates<FixturePin>(b.wstring(),id,[](const Text& dir){return ReadIdentity(dir,false);});
    TEST(Select(found,{},b.wstring())==nested.wstring());
    TEST(crypto(nested/L"FileClient.exe")==hash);
    write(nested/L"FileClient.exe","different fixture bytes");
    TEST(crypto(nested/L"FileClient.exe")!=hash);
    TEST(fs::remove(nested/L"FileClient.exe"));TEST(fs::remove(nested/marker));
    TEST(fs::remove(nested));
    try{LocateDirectory(b.wstring(),before);TEST(false);}catch(const Problem&){TEST(true);}
    TEST(fs::remove(b));TEST(fs::remove(base));
}
}
int wmain(){
    using namespace filesync_manager;
    try{
        TEST(ValidId(Text(64,L'A'))&&!ValidId(Text(64,L'G')));
        TEST(Overlap(L"D:\\Model",L"d:\\Model\\Build02"));
        TEST(!Overlap(L"D:\\Model",L"D:\\Model02"));
        TEST(!Overlap(L"E:\\Model",L"D:\\Model"));
        TEST(!ShouldRestart(false,false,false,true,ERROR_SUCCESS,true));
        TEST(!ShouldRestart(true,true,false,true,ERROR_PATH_NOT_FOUND,true));
        TEST(!ShouldRestart(true,false,true,true,ERROR_SUCCESS,true));
        TEST(ShouldRestart(true,false,false,true,ERROR_SUCCESS,true));
        TEST(ShouldRestart(false,false,false,true,ERROR_FILE_NOT_FOUND,true));
        TEST(!ShouldRestart(false,false,false,true,ERROR_FILE_NOT_FOUND,false));
        TEST(!ShouldRestart(false,true,false,true,ERROR_FILE_NOT_FOUND,true));
        TEST(!ShouldRestart(false,false,true,true,ERROR_PATH_NOT_FOUND,true));
        TEST(!ShouldRestart(false,false,false,false,ERROR_FILE_NOT_FOUND,true));
        TEST(!ShouldRestart(false,false,false,true,ERROR_ACCESS_DENIED,true));
        TEST(ShouldReport(L"READY|INFO|Watch folder accessible again",true));
        TEST(!ShouldReport(L"READY|INFO|Watch folder accessible again",false));
        TEST(ShouldReport(L"MOVED|INFO|Moved to E:\\A",true));
        TEST(!ShouldReport(L"MOVED|INFO|Moved to E:\\A",false));
        TEST(!ShouldReport(L"READY|RECOVERED|Legacy state",false));
        TEST(ShouldReport(L"PATH_MISSING|BLOCKED|Missing source",false));
        TEST(ShouldReport(L"NOT_READY|RETRYING|Worker started",false));
        Throws([]{Normalize(L"D:\\");},ERROR_BAD_PATHNAME);
        Throws([]{Normalize(L"D:\\data\\..\\other");},ERROR_BAD_PATHNAME);
        Throws([]{Normalize(L"\\\\host\\share\\data");},ERROR_BAD_PATHNAME);
        Throws([]{Select({},L"",L"C:\\Model");},ERROR_PATH_NOT_FOUND);
        Throws([]{Select({L"E:\\Wrong"},{},L"D:\\Data");},ERROR_BAD_PATHNAME);
        for(int fail=0;fail<=5;++fail){
            FakeTransaction f;f.fail=fail;
            if(fail)Throws([&]{Commit(f);},ERROR_WRITE_FAULT);
            else Commit(f);
            TEST(f.path==(fail?f.old:f.next)&&f.display==f.path);
            TEST(f.rollback==(fail!=0)&&f.stopped==(fail!=0)&&!f.journal);
            TEST(f.wal==L"protected-WAL-001" && f.stable==f.old);
        }
        Rights();Files();
        std::printf("PASS %d checks: NTFS move, clone, ID, hashes, paths, ACL inheritance, stop preservation and simulated rollback\n",checks);
        return 0;
    }catch(const Problem& p){std::fwprintf(stderr,L"%ls (code %lu)\n",p.message.c_str(),p.code);}
    catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());}
    return 2;
}
