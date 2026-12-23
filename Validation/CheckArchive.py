from pathlib import Path
import tempfile,subprocess,shutil,os,re
here=Path(__file__).resolve().parent
os.chdir(here)
data=Path('part1.txt').read_text()
n=int(re.search(r'total=(\d+)',data).group(1))
idx=re.findall(r'\[RUN \] (\S+)',data).index("loopback_staging_name_preserves_committed_data")*4+1
print("Selected archive case",idx,"of",n)
for i in range(10):
 with tempfile.TemporaryDirectory(prefix='fsarchive-') as name:
    folder=Path(name)
    exe=folder/'SuiteRunner.exe'
    shutil.copyfile('SuiteRunner.exe',exe)
    env=dict(os.environ,TEMP=str(folder),TMP=str(folder),LOCALAPPDATA=str(folder))
    r=subprocess.run([str(exe),str(idx),str(n)],cwd=folder,env=env,stdout=subprocess.PIPE,stderr=subprocess.PIPE,creationflags=subprocess.CREATE_NO_WINDOW,timeout=100)
    lines=r.stdout.decode('utf-8','replace')
    assert r.returncode==0 and '[ OK ] loopback_staging_name_preserves_committed_data' in lines and '1 test(s)' in lines, lines
    print('PASS original, archived bytes, new independent file',i+1)
