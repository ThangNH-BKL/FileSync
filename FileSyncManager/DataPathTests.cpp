// Compile separately. All filesystem writes stay inside a new test directory.
// The registry and SCM are not accessed. No elevation is required.
#define wmain DataPathConsoleEntry
#include "Manager.cpp"
#undef wmain
#include <stdexcept>

namespace {
using namespace filesync_manager;
unsigned checks=0;
void Test(bool result,int line){
    if(!result)throw std::runtime_error("failed check at line "+std::to_string(line));
    ++checks;
}
#define TEST(x) Test((x),__LINE__)
template<class F> void Reject(F fn,DWORD code,std::initializer_list<Text> parts={}){
    try{fn();}catch(const Problem& e){
        if(e.code!=code)throw;
        TEST(e.code==code);
        for(const auto& part:parts)TEST(e.message.find(part)!=Text::npos);
        return;
    }
    throw std::runtime_error("unsafe fixture was accepted");
}
Local Descriptor(const wchar_t* sddl){
    PSECURITY_DESCRIPTOR sd=nullptr;
    Win(ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl,SDDL_REVISION_1,&sd,nullptr),L"Invalid test descriptor");
    return Local(sd,LocalFree);
}
void Inspect(const wchar_t* sddl,SE_OBJECT_TYPE type,DWORD bits,const Text& path){
    auto sd=Descriptor(sddl);
    PACL acl=nullptr;PSID owner=nullptr;BOOL present=FALSE,ignored=FALSE;
    Win(GetSecurityDescriptorOwner(sd.get(),&owner,&ignored),L"Cannot read owner");
    Win(GetSecurityDescriptorDacl(sd.get(),&present,&acl,&ignored),L"Cannot read DACL");
    TEST(present);
    CheckProtectedAccess(owner,acl,type,bits,path);
}
void PolicyChecks(){
    const Text name=L"C:\\NEWMODEL";
    const Text reg=L"HKLM\\SYSTEM\\CurrentControlSet\\Services\\Test\\Parameters";
    Reject([&]{Inspect(L"O:BUD:P(A;;FA;;;BA)",SE_FILE_OBJECT,fileRights,name);},ERROR_ACCESS_DENIED,
        {name,L"Owner:",L"S-1-5-32-545"});
    Reject([&]{Inspect(L"O:BAD:P(A;;GA;;;AU)",SE_FILE_OBJECT,WRITE_DAC|FILE_DELETE_CHILD,name);},
        ERROR_ACCESS_DENIED,{name,L"Owner:",L"S-1-5-32-544",L"S-1-5-11",L"WRITE_DAC",L"DELETE_CHILD"});
    Reject([&]{Inspect(L"O:SYD:P(A;;KW;;;BU)",SE_REGISTRY_KEY,KEY_SET_VALUE|KEY_CREATE_SUB_KEY,reg);},
        ERROR_ACCESS_DENIED,{reg,L"S-1-5-18",L"KEY_SET_VALUE",L"KEY_CREATE_SUB_KEY"});
    Inspect(L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FR;;;AU)",SE_FILE_OBJECT,fileRights,name);
    Inspect(L"O:SYD:P(A;;KA;;;BA)(A;;KR;;;BU)",SE_REGISTRY_KEY,KEY_SET_VALUE|KEY_CREATE_SUB_KEY,reg);
}
void FixtureChecks(){
    const auto root=(fs::current_path()/(L"ordinary-owner-"+std::to_wstring(GetCurrentProcessId()))).wstring();
    const auto data=root+L"\\Source Data",denied=root+L"\\ReadOnly",mark=data+L"\\"+marker,copy=data+L"\\copy";
    const Text id(64,L'A');
    // Include an untrusted explicit write ACE so strict checks also reject
    // the test tree if launched with an administrator's token.
    auto sd=Descriptor(L"D:P(A;;FA;;;OW)(A;;0x00000040;;;AU)");
    SECURITY_ATTRIBUTES sa{sizeof(sa),sd.get(),FALSE};
    Win(CreateDirectoryW(root.c_str(),&sa),L"Cannot create fixture");
    Win(CreateDirectoryW(data.c_str(),nullptr),L"Cannot create data folder");
    auto readonly=Descriptor(L"D:P(D;;0x00000002;;;WD)(A;;FA;;;OW)");
    sa.lpSecurityDescriptor=readonly.get();
    Win(CreateDirectoryW(denied.c_str(),&sa),L"Cannot create read-only source");
    {
        Pinned pin;
        const auto identity=pin.Source(data,false);
        TEST(identity.size()==40);
        TEST(fsyn::source_retry::ProbeDirectory(data,identity)==ERROR_SUCCESS);
        TEST(ReadIdentity(data).empty());
        pin.CheckMarkerAccess(data);
        TEST(fs::is_empty(data));
        Reject([&]{pin.CheckMarkerAccess(denied);},ERROR_BAD_PATHNAME,{denied});
        Reject([&]{Pinned{}.Source(data,true);},ERROR_ACCESS_DENIED);
        Reject([&]{Pinned{}.Directory(data,true);},ERROR_ACCESS_DENIED);
        Pinned ro;
        TEST(ro.Source(denied,false)!=identity);
        Reject([&]{ro.CheckMarkerAccess(denied);},ERROR_ACCESS_DENIED,{denied,L"FILE_ADD_FILE"});
        TEST(fs::is_empty(denied));
        TEST(!MoveFileW(data.c_str(),(data+L"-renamed").c_str()));
        TEST(Exists(data));
        Text created=L"stale";
        Reject([&]{EnrollIdentity(data,L"bad",&created);},ERROR_INVALID_DATA);
        TEST(created.empty()&&fs::is_empty(data));
        // Stand-in marker with correct content but editable DACL.
        auto weak=Descriptor(L"D:P(A;;FA;;;OW)(A;;FW;;;AU)");
        SECURITY_ATTRIBUTES fileSa{sizeof(fileSa),weak.get(),FALSE};
        Handle f(CreateFileW(mark.c_str(),GENERIC_WRITE|FILE_READ_ATTRIBUTES,0,&fileSa,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
        Win(static_cast<bool>(f),L"Cannot create test marker");
        DWORD n=0;
        Win(WriteFile(f.h,AsciiId(id).c_str(),64,&n,nullptr),L"Cannot write test marker");
        TEST(n==64);
        const auto fileId=MarkerFingerprint(f.h,mark);
        f.reset();
        Reject([&]{ReadIdentity(data);},ERROR_ACCESS_DENIED,{mark});
        Reject([&]{EnrollIdentity(data,id,&created);},ERROR_ACCESS_DENIED,{mark});
        TEST(created.empty());
        DeleteCreatedIdentity(data,created);
        TEST(Exists(mark));
        Reject([&]{DeleteCreatedIdentity(data,identity);},ERROR_FILE_INVALID,{mark});
        TEST(Exists(mark));
        Win(CreateHardLinkW(copy.c_str(),mark.c_str(),nullptr),L"Cannot create test hardlink");
        Reject([&]{DeleteCreatedIdentity(data,fileId);},ERROR_ACCESS_DENIED,{mark});
        TEST(Exists(mark)&&Exists(copy));
        Win(DeleteFileW(copy.c_str()),L"Cannot remove hardlink");
        DeleteCreatedIdentity(data,fileId);
        TEST(!Exists(mark));
        DeleteCreatedIdentity(data,fileId);
        TEST(!Exists(mark));
    }
    Win(RemoveDirectoryW(denied.c_str()),L"Cannot remove empty read-only fixture");
    Win(RemoveDirectoryW(data.c_str()),L"Cannot remove empty source fixture");
    Win(RemoveDirectoryW(root.c_str()),L"Cannot remove empty test directory");
}
}
int wmain(){
    try{PolicyChecks();FixtureChecks();}
    catch(const filesync_manager::Problem& p){fwprintf(stderr,L"FAIL %lu: %ls\n",p.code,p.message.c_str());return 1;}
    catch(const std::exception& e){fprintf(stderr,"FAIL: %s\n",e.what());return 1;}
    printf("DataPathTests PASS (%u checks, no SCM/registry writes)\n",checks);
    return 0;
}
