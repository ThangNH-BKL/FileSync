"""Pass the Manager8 RestartLab Engine.exe then the current RestartLab Engine.exe.
Both must be loopback-only test binaries built from Engine.cpp and LocalServer.cpp."""
from pathlib import Path
import os, secrets, shutil, socket, subprocess, sys, tempfile, time

def sync(d,server,client):
    with socket.socket() as s:
        s.bind(("127.0.0.1",0))
        port=str(s.getsockname()[1])
    token=secrets.token_hex(12)
    jobs=[]
    try:
        for task,exe in (("server",server),("client",client)):
            stop=task+secrets.token_hex(2)+".end"
            out=d/(stop+".txt")
            with out.open("wb") as f:
                p=subprocess.Popen([str(exe),task,port,token,stop,"normal"],cwd=d,
                    stdin=subprocess.DEVNULL,stdout=f,stderr=subprocess.STDOUT,creationflags=subprocess.CREATE_NO_WINDOW)
            jobs.append((p,d/stop,out))
            start=time.monotonic()
            while b"READY" not in out.read_bytes():
                assert p.poll() is None and time.monotonic()-start<20,out.read_text(errors="replace")[-500:]
                time.sleep(.05)
        start=time.monotonic()
        while b"DONE" not in jobs[0][2].read_bytes():
            assert time.monotonic()-start<30,jobs[0][2].read_text(errors="replace")[-500:]
            time.sleep(.1)
    finally:
        for p,stop,out in reversed(jobs):
            stop.touch()
            assert p.wait(35)==0,out.read_text(errors="replace")[-500:]
    dest=list((d/"dst").rglob("report.txt"))
    assert len(dest)==1 and dest[0].read_bytes()==(d/"src"/"report.txt").read_bytes()
    return dest[0]

def main():
    for idx in (0,1):
        with tempfile.TemporaryDirectory(prefix="ft-") as work:
            d=Path(work)
            (d/"fixture-only").touch()
            for sub in ["src","dst","wal","diag"]:(d/sub).mkdir()
            old,new=d/"old.exe",d/"new.exe"
            shutil.copyfile(sys.argv[1],old)
            shutil.copyfile(sys.argv[2],new)
            source=d/"src"/"report.txt"
            source.write_bytes(b"mixed version pilot")
            os.utime(source,(1500000000,1500000000))
            endpoint=(new,old) if idx==0 else (old,new)
            sync(d,*endpoint)
            sync(d,*endpoint)
            result=sync(d,new,new)
            assert source.stat().st_mtime_ns==result.stat().st_mtime_ns
            assert source.stat().st_ctime_ns==result.stat().st_ctime_ns
            print("PASS",("old client + new server","new client + old server")[idx],
                "data and reconnect, then metadata repair on both upgraded")
if __name__=="__main__":main()
