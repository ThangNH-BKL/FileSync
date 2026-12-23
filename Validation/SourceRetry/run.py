"""Windows loopback integration test with independent client/server process lifetimes.
The local source, destination, WAL and diagnostics are all new fixture directories.
"""
from pathlib import Path
from threading import Thread
import os
import re
import secrets
import shutil
import socket
import subprocess
import sys
import time


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def until(test, label, timeout=95):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if test():
            return
        time.sleep(0.012)
    raise RuntimeError("timeout waiting for " + label)


class TestProcess:
    def __init__(self, fixture, role):
        self.fixture = fixture
        self.role = role
        self.child = None
        self.events = []
        self.run = 0

    def launch(self, mode):
        require(self.child is None, "still running: " + self.role)
        self.run += 1
        self.events = []
        self.end = self.fixture.root / (self.role + str(self.run) + ".end")
        env = {k: v for k, v in os.environ.items() if not k.upper().startswith("FILESYNC_")}
        self.child = subprocess.Popen(
            [str(self.fixture.exe), self.role, str(self.fixture.port),
             self.fixture.test_token, self.end.name, mode],
            cwd=self.fixture.root, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW,
            text=True, encoding="utf-8", errors="replace")
        self.reader = Thread(target=self.collect, daemon=True)
        self.reader.start()
        until(lambda: self.running() and "READY" in self.events, self.role+" start", 20)

    def collect(self):
        trace = self.fixture.root / (self.role + str(self.run) + ".trace")
        with trace.open('w', encoding='utf-8') as f:
            for line in self.child.stdout:
                f.write(line)
                f.flush()
                self.events.append(line.strip())

    def running(self):
        code = self.child.poll()
        require(code is None, f"{self.role} unexpected exit {code}: {self.events[-4:]}")
        return True

    def stop(self):
        if self.child is None:
            return
        self.end.touch()
        try:
            code = self.child.wait(timeout=45)
        except subprocess.TimeoutExpired:
            # Only the exact console test child owned by this Popen instance.
            self.child.terminate()
            self.child.wait(timeout=15)
            raise RuntimeError("test child stop timeout: " + self.role)
        self.reader.join(timeout=3)
        self.child.stdout.close()
        self.child = None
        require(code == 0, f"{self.role} stop exit {code}: {self.events[-4:]}")

    def status(self):
        self.running()
        for line in reversed(self.events):
            if line.startswith("STATE "):
                state, *numbers = line.split()[1:]
                require(state != "FAIL", "sync state FAIL")
                return (state, *map(int, numbers))
        return ("START", 0, 0, 0, 0, 0, 0)


class Fixture:
    def __init__(self, exe, mode):
        self.mode = mode
        self.root = exe.parent / ("t" + secrets.token_hex(4))
        # Realistic long mirrored paths, with no need for system-wide long-path support.
        require(len(str(self.root))<=103, "Use --lab with a shorter existing NTFS directory")
        self.root = self.root.with_name(self.root.name + "x"*(103-len(str(self.root))))
        self.root.mkdir()
        print(mode, "fixtures", self.root.name)
        self.exe = self.root / "Engine.exe"
        shutil.copyfile(exe, self.exe)
        (self.root / "fixture-only").touch()
        for d in ("src", "dst", "wal", "diag"):
            (self.root / d).mkdir()
        self.src = self.root / 'src'
        self.dst = self.root / 'dst' / '127.0.0.1' / self.src.drive[0].upper()
        self.dst = self.dst.joinpath(*self.src.parts[1:])
        self.expected = {}
        self.test_token = secrets.token_hex(16)
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            self.port = sock.getsockname()[1]
        self.client = TestProcess(self, "client")
        self.server = TestProcess(self, "server")
        self.stamp = (time.time_ns() // 1_000_000_000 - 600) * 1_000_000_000

    def write(self, name, data):
        path = self.src / name
        path.parent.mkdir(exist_ok=True, parents=True)
        path.write_bytes(data)
        os.utime(path, ns=(self.stamp, self.stamp))
        self.expected[name] = data

    def audit(self, label):
        actual = {f.relative_to(self.dst).as_posix() for f in self.dst.rglob("*")
                  if f.is_file() and f.suffix.lower() in (".txt", ".csv")}
        missing, extra = set(self.expected)-actual, actual-set(self.expected)
        require(not missing and not extra, f"{label}: missing={list(missing)[:5]} extra={list(extra)[:5]}")
        for name, data in self.expected.items():
            require((self.dst/name).read_bytes()==data, label+": byte mismatch "+name)
        print("PASS", label, "matched", len(self.expected), "state", self.server.status())

    def finish(self, label, updated_min, *, live=False, fast_min=1):
        def ready():
            self.client.running()
            state, count, updated, pending, active, failed, skipped = self.server.status()
            require(not failed and not skipped, label+" skipped or failed")
            return state=="DONE" and count >= len(self.expected) and updated >= updated_min and not pending and not active
        until(ready, label)
        if not live:
            reports = [l for l in self.server.events if "PERF_COMPARE " in l and "result=DONE" in l]
            require(reports, label+": missing completion report")
            fields = dict(re.findall(r"(\w+)=([^\s]+)", reports[-1]))
            require(fields["inventory"]=="complete" and fields["cache"]=="OFF", label+": unsafe status")
            if self.mode=="baseline":
                require(fields["mode"]=="BASELINE" and fields["batches"]=="0", "baseline")
            else:
                require(fields["mode"]=="FAST" and int(fields["fast_unchanged"])>=fast_min, label+": fast path not exercised")
        self.audit(label)

    def disconnect(self):
        self.client.stop()
        until(lambda: self.server.status()[0]=="OFF", "session close", 20)


def build(lab):
    here = Path(__file__).resolve().parent
    project = here.parent.parent
    common = project / 'Common'
    local = lab / 'LocalServer.cpp'
    text = (common/'ServerEngine.cpp').read_text(encoding='utf-8-sig')
    binding = 'addr.sin_addr.s_addr = INADDR_ANY;'
    require(text.count(binding)==1, "Check loopback listener binding")
    local.write_text(text.replace(binding, 'addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);'),encoding='utf-8')
    exe=lab/'Fixture.exe'
    subprocess.run(['cl','/nologo','/std:c++17','/EHsc','/utf-8','/O2','/DNDEBUG',
        '/DUNICODE','/D_UNICODE','/MD','/I'+str(common),'/I'+str(project/'Tests'),
        str(here/'Engine.cpp'),str(local),'/Fe:'+str(exe),'/link','/LTCG',
        str(project/'build'/'x64'/'Release'/'Common.lib'),'Advapi32.lib'],cwd=lab,check=True)
    return exe

def run():
    import argparse
    import tempfile
    parser=argparse.ArgumentParser()
    parser.add_argument('--lab',type=Path,default=Path(tempfile.gettempdir()))
    parser.add_argument('--long-path-only',action='store_true')
    args=parser.parse_args()
    lab=Path(tempfile.mkdtemp(prefix="FS",dir=args.lab.resolve()))
    print('Local fixture',lab)
    f=Fixture(build(lab),'normal')
    m=f.root/'moved'
    def swap(suffix):
        f.src.rename(m)
        f.src.mkdir()
        (f.src/'wrong.txt').write_bytes(b'not from enrolled directory')
        (f.src/'first.txt').write_bytes(b'wrong payload')
        (m/suffix).write_bytes(b'changed while offline')
        f.expected[suffix]=b'changed while offline'
    def restore(suffix):
        f.src.rename(f.root/suffix)
        m.rename(f.src)
    def wait_count(n):
        until(lambda:any(s.startswith('ISSUE ROOT_REPLACED BLOCKED ') and s.endswith(' '+str(n)) for s in f.client.events),f'replacement {n}',45)
        print('confirmed',f.client.events[-1])
    try:
        f.write('first.txt',b'original')
        f.server.launch(f.mode)
        f.client.launch(f.mode)
        f.finish('enrolled initial',1,fast_min=0)
        state=f.root/'dst'/'.fsync_state'/'127.0.0.1'/f.src.drive[0].lower()/Path(*f.src.parts[1:])
        import glob
        shards=glob.glob('\\\\?\\'+str(state/'baseline_v7'/'shard_*.bin'))
        require(any(len(p)-4>=260 for p in shards),'long-path metadata was not created')
        print('PASS shard length',len(shards[0])-4)
        if args.long_path_only:
            f.disconnect()
            f.server.stop()
            f.server.launch(f.mode)
            f.client.launch(f.mode)
            f.finish('cold restart on long metadata path',0)
            require(f.server.status()[2]==0,'unexpected retransmission')
            return
        swap('during.txt')
        wait_count(5)
        time0=time.monotonic()
        require(f.server.status()[0]=='OFF','session not closed')
        require(not (f.dst/'wrong.txt').exists() and (f.dst/'first.txt').read_bytes()==b'original','wrong folder sent during block')
        restore('stranger')
        f.write('restored.csv',b'after restore')
        f.finish('auto pause and resume including offline edit',2)
        delay=time.monotonic()-time0
        require(58<=delay<=95,'invalid recheck delay '+str(delay))
        print('PASS 60s probe delay',round(delay,2))
        f.write('new.csv',b'after reconnect')
        f.finish('rearmed live event',3,live=True)
        f.disconnect()
        swap('cold.txt')
        f.client.launch(f.mode)
        wait_count(1)
        require(f.server.status()[0]=='OFF','attached to wrong root at startup')
        restore('stranger2')
        f.finish('wrong initial root restored without restart',1)
    finally:
        try: f.client.stop()
        finally: f.server.stop()

if __name__=="__main__":
    run()
