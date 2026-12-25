from pathlib import Path
import os,sys,shutil,statistics,subprocess,tempfile,re
# Only use the previous loopback lab harness, never production FileServer.exe.
if len(sys.argv)!=2:raise SystemExit('Usage: python CompareDisk.py PATH_TO_DiskPrevious.exe')
prev=Path(sys.argv[1]).resolve()
if prev.name.lower()!='diskprevious.exe':raise SystemExit('Expected DiskPrevious.exe')
exe={'old':prev,'new':Path(__file__).resolve().parent/'DiskLab.exe'}
results={'old':[],'new':[]}
with tempfile.TemporaryDirectory(prefix='FDCompare') as d:
  folder=Path(d)
  for name in ('old','new','new','old','old','new','new','old','old','new'):
    x=folder/(name+'.exe')
    if not x.exists():shutil.copyfile(exe[name],x)
    log=folder/'server_conn.log'
    before=log.stat().st_size if log.exists() else 0
    env=dict(os.environ,FILESYNC_PERF_METRICS='1',TEMP=d,TMP=d,LOCALAPPDATA=d)
    for k in ['FILESYNC_EXPERIMENTAL_STAGE_BATCH_MIB','FILESYNC_GLOBAL_MIBPS','FILESYNC_ADAPTIVE_MAX_MIBPS']: env.pop(k,None)
    a=subprocess.run([str(x),'4'],cwd=folder,env=env,capture_output=True,timeout=90)
    if a.returncode:print(a.stdout[-400:],a.stderr[-300:]); sys.exit(1)
    out=a.stdout.decode()
    assert "PASS all 4 sources" in out
    txt=log.read_bytes()[before:].decode('utf-8-sig')
    assert txt.count('SHA256=PASS bytes_r=1 ')>=4 and txt.count('files_acked=2')==4
    t=[float(i) for i in re.findall(r'elapsed.*? ([0-9.]+) s',out)]
    assert len(t)==2,t
    m=[sum(int(i) for i in re.findall(field+r'=(\d+)',txt)) for field in ['stage_flush_count','stage_flush_us','signature_us']]
    results[name].append(t+m)
    print('PASS',name,t,m,flush=True)
  for key,r in results.items():
    print(key,'medians',list(map(statistics.median,zip(*r))))
