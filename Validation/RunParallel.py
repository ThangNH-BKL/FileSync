from pathlib import Path
import tempfile,subprocess,shutil,os,re
here=Path(__file__).resolve().parent
os.chdir(here)
source=Path('../Common/ServerEngine.cpp').read_text(encoding='utf-8-sig')
bind='addr.sin_addr.s_addr = INADDR_ANY;'
assert source.count(bind)==1
Path('SuiteServer.cpp').write_text(source.replace(bind,'addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);'),encoding='utf-8')
objs=[str(x) for x in sorted(Path('../build/obj/Tests/x64/Release').glob('*.obj')) if x.name.lower()!='main.obj']
subprocess.run(['cl','/nologo','/std:c++17','/EHsc','/utf-8','/O2','/DNDEBUG','/DUNICODE','/D_UNICODE','/MD','/I../Common','/I../Tests','SuiteRunner.cpp','SuiteServer.cpp',*objs,'/Fe:SuiteRunner.exe','/link','/LTCG','../build/x64/Release/Common.lib','Advapi32.lib'],check=True)
jobs=[]
count=4
for i in range(count):
    folder=Path(tempfile.mkdtemp(prefix='flab'))
    exe=folder/'SuiteRunner.exe'
    shutil.copyfile('SuiteRunner.exe',exe)
    env=dict(os.environ,TEMP=str(folder),TMP=str(folder),LOCALAPPDATA=str(folder))
    output=open(f'part{i}.txt','wb')
    err=open(f'part{i}.err','wb')
    p=subprocess.Popen([str(exe),str(i),str(count)],cwd=folder,env=env,stdout=output,stderr=err,creationflags=subprocess.CREATE_NO_WINDOW)
    jobs.append((p,output,err))
status=[]
for p,o,e in jobs:
    status.append(p.wait());o.close();e.close()
report='';tests=checks=fails=0;names=set()
for i in range(count):
    text=Path(f'part{i}.txt').read_text(encoding='utf-8',errors='replace')
    print(i,text.splitlines()[-1])
    n,c,f=map(int,re.search(r'==== (\d+) test\(s\), (\d+) check\(s\), (\d+) failure\(s\)',text).groups())
    total=int(re.search(r'total=(\d+)',text).group(1))
    names.update(re.findall(r'\[RUN \] (\S+)',text))
    tests+=n;checks+=c;fails+=f
    report+=text+'\n'
assert len(names)==tests==total
result=f'==== {tests} test(s), {checks} check(s), {fails} failure(s) ===='
Path('suite-complete.txt').write_text(report+result+'\n',encoding='utf-8')
print(result)
assert not fails and not any(status)
