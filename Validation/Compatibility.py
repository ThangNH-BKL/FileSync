"""Build old and current engines, restricting both servers to loopback.
Run from x64 Developer Command Prompt. First argument is previous Source-Tests.zip."""
from pathlib import Path
from zipfile import ZipFile
from tempfile import TemporaryDirectory
from subprocess import run
import sys, shutil, os

lab=Path(__file__).resolve().parents[2]/"RestartLab"
if not lab.exists():lab=Path(__file__).resolve().parents[2]/"fast-restart-lab2"
sys.path.insert(0,str(lab))
from restart import Fixture
src=Path(__file__).resolve().parents[1]
with TemporaryDirectory(prefix="fs-compat-") as d:
    d=Path(d)
    old=d/"old"
    with ZipFile(sys.argv[1]) as archive:
        for name in archive.namelist():
            if not name.startswith("Source/Common/") or name.endswith("/"): continue
            item=Path(name)
            if '..' in item.parts or item.is_absolute(): raise RuntimeError("path")
            out=old/item.relative_to("Source")
            out.parent.mkdir(parents=True,exist_ok=True)
            out.write_bytes(archive.read(name))
    # Use the current trusted compiler settings for the previous source list.
    project=(src/'Common'/'Common.vcxproj').read_text(encoding='utf-8-sig')
    project='\n'.join(l for l in project.splitlines() if "ReportTransport.cpp" not in l)
    (old/'Common'/'Common.vcxproj').write_text(project)
    run(['msbuild',str(old/'Common'/'Common.vcxproj'),'/p:SolutionDir='+old.as_posix()+'/', '/p:Configuration=Release','/p:Platform=x64','/verbosity:minimal','/nologo'],cwd=d,check=True)
    def build(root,key):
        addr='addr.sin_addr.s_addr = INADDR_ANY;'
        cpp=(root/'Common'/'ServerEngine.cpp').read_text(encoding='utf-8-sig')
        assert cpp.count(addr)==1
        (d/'Local.cpp').write_text(cpp.replace(addr,'addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);'),encoding='utf-8')
        run(['cl','/nologo','/std:c++17','/EHsc','/utf-8','/O2','/DNDEBUG','/DUNICODE','/D_UNICODE','/MD','/I'+str(root/'Common'),'/I'+str(src/'Tests'),str(lab/'Engine.cpp'),'Local.cpp','/Fe:'+key+'.exe','/link','/LTCG',str(root/'build/x64/Release/Common.lib'),'Advapi32.lib'],check=True,cwd=d)
        return d/(key+'.exe')
    before=build(old,'legacy')
    after=build(src,'current')
    f=Fixture(before,'normal')
    f.write('first.txt',b'initial')
    for n,(srv,client) in enumerate([(before,before),(after,before),(after,after),(before,after),(after,after)]):
        label=srv.stem+' server, '+client.stem+' client'
        if n>0 and n!=4:
            f.flip('first.txt')
            f.write('file'+str(n)+'.csv',bytes([n])*4096)
        try:
            for process,engine in [(f.server,srv),(f.client,client)]:
                f.exe=f.root/(process.role+'-lab.exe')
                shutil.copyfile(engine,f.exe)
                process.launch('normal')
            f.finish(label,1 if n<4 else 0,fast_min=0 if n<4 else 1)
            if n==4:assert f.server.status()[2]==0
        finally:
            f.client.stop()
            f.server.stop()
    print("PASS upgrade in place with old server storage and WAL")
