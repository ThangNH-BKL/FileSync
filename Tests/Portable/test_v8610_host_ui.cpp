#include "../../Common/HostKeyPolicy.h"
#include "../../Common/UiClientTree.h"
#include "../../Common/ClientPresence.h"
#include "../../Common/UiServerTreePath.h"
#include <cassert>
#include <iostream>
#include <thread>
#include <vector>

using namespace fsyn;
int main() {
    HostKeyPolicy p;
    const std::string a="192.168.1.9\\Project_Codex";
    const std::string b="192.168.1.9\\Line_B";
    const std::string c="192.168.1.10\\Project_Codex";
    assert(HostKeyPolicy::Valid(a));
    assert(HostKeyPolicy::Valid(b));
    assert(HostKeyPolicy::Valid(c));
    for(const auto& k:{std::string(""),std::string("..")} ) assert(!HostKeyPolicy::Valid(k));
    for(const auto& k:{"1.2.3.4", "1.2.3.4\\", "\\App", "1.2.3.4\\..",
            "1.2.3.4\\Project\\Other", "1.2.3.4\\foo/abc", "1.2.3.4\\foo.",
            "1.2.3.4\\a:b", "1.2.3.4\\foo*"}) assert(!HostKeyPolicy::Valid(k));
    assert(p.SetPaused(a,true));
    assert(p.IsPaused(a) && !p.IsPaused(b));
    assert(p.SetPaused(b,true));
    assert(!p.SetPaused("invalid",true));
    auto serialized=p.Serialize();
    HostKeyPolicy recovered;
    recovered.Deserialize(serialized);
    assert(recovered.Serialize()==serialized);
    assert(recovered.IsPaused(a) && recovered.IsPaused(b) && !recovered.IsPaused(c));
    assert(recovered.SetPaused(a,false));
    assert(!recovered.IsPaused(a) && recovered.IsPaused(b));
    recovered.Deserialize("GG;3132;00;"+serialized+"00;");
    assert(recovered.IsPaused(a) && recovered.IsPaused(b));
    assert(!recovered.IsPaused("1.2.3.4\\Other"));

    // Under concurrent UI writes and session reads, avoid data races.
    std::thread writer([&]() {for(int i=0;i<10000;i++)p.SetPaused(a, i%2==0);});
    std::thread reader([&]() {for(int i=0;i<10000;i++)(void)p.IsPaused(a);});
    writer.join();reader.join();
    assert(p.IsPaused(a)==false);

    ClientPresence presence;
    presence.RememberOffline(a,"192.168.1.9","D:\\Project_Codex");
    presence.RememberOffline(a,"192.168.1.9","ignored");
    assert(presence.Entries().size()==1 && !presence.Entries()[0].online);
    presence.ReconcileDetailed({{a,"192.168.1.9","D:\\Project_Codex"},
                                {b,"192.168.1.9","E:\\Line_B"}});
    auto counts=presence.Count();
    assert(counts.online==2 && counts.offline==0);
    presence.ReconcileDetailed({{b,"192.168.1.9","E:\\Line_B"}});
    counts=presence.Count();
    assert(counts.online==1 && counts.offline==1);
    assert(presence.Forget(a,"192.168.1.9"));
    assert(presence.Entries().size()==1 && presence.Entries()[0].hostKey==b);
    assert(!presence.Forget(a,"192.168.1.9"));
    presence.ReconcileDetailed({{c,"192.168.1.10","D:\\Project_Codex"}});
    assert(presence.Entries().size()==2);
    assert(presence.Forget(b,"192.168.1.9"));
    assert(presence.Entries()[0].hostKey==c);

    using namespace ui_client_tree;
    auto path=RootSegments("192.168.1.9",L"d:\\Project_Codex\\Camera 1\\Log");
    assert((path==std::vector<std::wstring>{L"192.168.1.9",L"D:",L"Project_Codex",L"Camera 1",L"Log"}));
    assert((RootSegments("192.168.1.9",L"D:\\") ==
           std::vector<std::wstring>{L"192.168.1.9",L"D:"}));
    assert((RootSegments("192.168.1.9",L"D:\\A\\..\\B") ==
           std::vector<std::wstring>{L"192.168.1.9"}));
    assert((RootSegments("192.168.1.9",L"\\\\remote\\share") ==
           std::vector<std::wstring>{L"192.168.1.9"}));
    assert(RootSegments("999.0.0.1",L"D:\\Test").empty());
    // Regression: screenshot showed duplicate IP\\ExeFolder branches beside D:.
    const auto original=RootSegments("192.168.0.97",
        L"D:\\.5.MCN5_T_OIS_EVT1.1_Main_261109\\.5.MCN5_T_OIS_EVT1.1_Main_261109");
    assert(HasClientDrivePath(original) && original.size()==4);
    assert(original[1]==L"D:");
    assert(original[2]==L".5.MCN5_T_OIS_EVT1.1_Main_261109");
    assert(original[3]==L".5.MCN5_T_OIS_EVT1.1_Main_261109");
    // Keep real duplicate components when they are present in the true path.
    for(const auto& missing:{std::wstring(),std::wstring(L"garbage"),
            std::wstring(L"\\\\server\\share"),std::wstring(L"D:\\A\\..\\B")}) {
        const auto unknown=RootSegments("192.168.0.97",missing);
        assert((unknown==std::vector<std::wstring>{L"192.168.0.97"}));
        assert(!HasClientDrivePath(unknown));
    }
    assert(HasClientDrivePath(RootSegments("192.168.0.97",L"D:\\")));
    assert((RootSegments("192.168.0.97",L"") ==
           std::vector<std::wstring>{L"192.168.0.97"}));
    std::wstring host;
    std::vector<std::wstring> tail;
    assert(SplitStoragePath(L"192.168.1.9\\Project_Codex\\Camera\\Log\\good.rtf",host,tail));
    assert(host==L"192.168.1.9\\Project_Codex");
    assert((tail==std::vector<std::wstring>{L"Camera",L"Log",L"good.rtf"}));
    assert(!SplitStoragePath(L"192.168.1.9\\Project_Codex\\..\\secret",host,tail));
    assert(!SplitStoragePath(L"192.168.1.9\\Project_Codex\\C:\\secret",host,tail));
    assert(!SplitStoragePath(L"192.168.1.9\\\\bad",host,tail));
    assert(!SplitStoragePath(L"192.168.1.9\\Project_Codex\\bad\\",host,tail));
    std::wstring safe;
    assert(ui_tree::BuildServerRelativePath({L"192.168.1.9",L"Project_Codex",L"Camera",L"Log"},safe));
    assert(safe==L"192.168.1.9\\Project_Codex\\Camera\\Log");
    assert(!ui_tree::BuildServerRelativePath({L"192.168.1.9",L"D:",L"Camera"},safe));

    std::cout << "PASS V8.6.11: unique drive-root view, legacy HostKey fallback suppressed, pause policies\n";
}
