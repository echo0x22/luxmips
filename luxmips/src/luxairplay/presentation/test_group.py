#!/usr/bin/env python3
"""Exercise the actual group binary with deterministic private-pipe child fixtures."""
import fcntl
import os
import re
import select
import signal
import stat
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path.cwd()


def replace(path, data):
    path = Path(path)
    tmp = path.with_suffix(".new")
    tmp.write_text(data)
    tmp.chmod(0o600)
    tmp.replace(path)


def fake(name):
    if name in ("luxairplay", "luxairmirror"):
        assert os.environ["LUXAIR_PIN_FD"] == "3"
        assert fcntl.fcntl(3, fcntl.F_GETFL) & os.O_ACCMODE == os.O_RDONLY
        inode = os.fstat(3)
        assert stat.S_ISFIFO(inode.st_mode)
        with os.fdopen(3, "rb") as pipe:
            data = pipe.read()
        assert re.fullmatch(rb"[0-9]{4}\n", data)
        code = data[:4].decode()
        replace(name + ".code", f"{code} {inode.st_ino}\n")
    else:
        assert "LUXAIR_PIN_FD" not in os.environ
    replace(name + ".pid", str(os.getpid()))
    if name == "luxairplay":
        assert sys.argv[1:] == ["--headless"]
        replace("luxairplay.state", f"state=waiting\npin={code}\n")
    elif name == "luxairmirror":
        assert not sys.argv[1:]
        def ack(*_):
            Path("mirror_ack").write_text("yes")
            replace("luxairmirror.state", "state=playing\npin=\npeer=Phone\n")
        signal.signal(signal.SIGUSR1, ack)
        # Parent test drives the receiver's fresh state transition explicitly.
    elif name == "luxairvideo":
        line = sys.stdin.readline()
        assert re.fullmatch(r"PIN [0-9]{4}\n", line)
        replace("gotpin", line[4:8])
        while not Path("listen").exists():
            time.sleep(.01)
        print("READY", flush=True)
        while True:
            if Path("offer").exists():
                Path("offer").unlink()
                print("REQUEST abcdef123456 192.0.2.18", flush=True)
            readable, _, _ = select.select([sys.stdin], [], [], .02)
            if readable:
                cmd = sys.stdin.readline().strip()
                if not cmd:
                    return
                Path("decision").write_text(cmd)
                if cmd.startswith("DENY "):
                    print("IDLE", flush=True)
                elif cmd.startswith("ALLOW "):
                    lock = open("lxrx.lock", "w")
                    fcntl.flock(lock, fcntl.LOCK_EX)
                else:
                    raise AssertionError(cmd)
    elif name == "luxairannounce":
        assert sys.argv[1:] == ["127.0.0.1", "02:00:00:4D:50:34", "7000"]
        Path("advertised").touch()
    else:
        raise ValueError(name)
    while True:
        signal.pause()


def wait(fn, timeout=4):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if fn():
            return
        time.sleep(.01)
    raise AssertionError(f"timeout waiting at {fn.__code__.co_firstlineno}")


def check(binary, d):
    os.chdir(d)
    lib = Path(d) / "lib"
    lib.mkdir()
    for exe in ["luxairplay", "luxairmirror", "luxairvideo", "luxairannounce"]:
        (lib / exe).symlink_to(Path(__file__).resolve())
    group = Path("luxairgroup.state")
    front = Path("luxmenu.front")
    mirror = Path("luxairmirror.state")
    replace(mirror, "state=asking\npin=8888\npeer=Stale\n")
    replace("luxairplay.state","state=waiting\npin=999999\n")
    replace(front, "state=menu\n")
    env = dict(os.environ, LUXAIRGROUP_RUN=d, LUXAIRGROUP_LIB=str(lib),
               LUXAIRGROUP_IFACE="lo", LUXAIRGROUP_SPOOL=str(Path(d) / "spool"))
    proc = subprocess.Popen([binary, "--headless"], env=env)
    code = None
    def state(**attrs):
        if not group.exists():
            return False
        text = dict(line.split("=", 1) for line in group.read_text().splitlines())
        assert re.fullmatch(r"[0-9]{4}", text["pin"])
        if code is not None:
            assert text["pin"] == code, "displayed PIN changed during group lifetime"
        assert stat.S_IMODE(group.stat().st_mode) == 0o600
        return all(text.get(k) == v for k, v in attrs.items())

    def pid(service):
        return int(Path(service + ".pid").read_text())

    try:
        wait(lambda: all(Path(f).exists() for f in ("gotpin", "luxairmirror.pid", "luxairplay.code")))
        code = Path("gotpin").read_text()
        audio_pin, audio_pipe = Path("luxairplay.code").read_text().split()
        mirror_pin, mirror_pipe = Path("luxairmirror.code").read_text().split()
        assert audio_pin == mirror_pin == code and audio_pipe != mirror_pipe
        assert state(state="waiting", mirror=None)
        assert not Path("advertised").exists()
        assert subprocess.run([binary, "--headless"], env=env).returncode != 0
        Path("listen").touch()
        wait(lambda: Path("advertised").exists())
        replace(mirror, f"state=waiting\npin={code}\npeer=\n")
        wait(lambda: state(mirror="ready"))
        Path("offer").touch()
        wait(lambda: state(state="ask", peer="192.0.2.18"))
        proc.send_signal(signal.SIGUSR2)
        wait(lambda: state(state="waiting"))
        assert Path("decision").read_text() == "DENY abcdef123456"
        Path("offer").touch()
        wait(lambda: state(state="ask"))
        proc.send_signal(signal.SIGUSR1)
        wait(lambda: state(state="starting"))
        replace(front, "state=app\npid=1\n")
        time.sleep(.12)
        assert Path("decision").read_text().startswith("DENY")
        replace(front, f"state=app\npid={proc.pid}\n")
        wait(lambda: state(state="playing"))
        proc.send_signal(signal.SIGUSR2)
        wait(lambda: state(state="waiting"))
        replace(front, "state=menu\n")
        for name in ("Phone A", "Phone B", "Phone"):
            replace(mirror, f"state=asking\npin={code}\npeer={name}\n")
            wait(lambda: state(peer=name, mirror="ready"))
            replace(mirror, f"state=waiting\npin={code}\npeer=\n")
            wait(lambda: state(state="waiting", peer=""))
        replace(mirror, "state=starting\npin=\npeer=Phone\n")
        wait(lambda: state(state="starting"))
        assert not Path("mirror_ack").exists()
        replace(front, f"state=app\npid={proc.pid}\n")
        wait(lambda: state(state="playing", peer="Phone"))
        old = pid("luxairmirror")
        proc.send_signal(signal.SIGUSR2)
        wait(lambda: state(state="waiting", mirror=None))
        wait(lambda: pid("luxairmirror") != old)
        restarted_pin, next_pipe = Path("luxairmirror.code").read_text().split()
        assert restarted_pin == code and next_pipe != mirror_pipe
        old = pid("luxairplay")
        os.kill(old, signal.SIGTERM)
        wait(lambda: pid("luxairplay") != old)
        restarted_pin, next_pipe = Path("luxairplay.code").read_text().split()
        assert restarted_pin == code and next_pipe != audio_pipe
        wait(lambda: Path("luxairannounce.pid").exists() and Path("/proc/%d" % pid("luxairannounce")).exists())
        children = [pid(name) for name in ("luxairplay","luxairvideo","luxairannounce","luxairmirror")]
        for child in children:
            os.kill(child, signal.SIGSTOP)
        t = time.monotonic()
        proc.terminate()
        assert proc.wait(timeout=1.2) == 0
        elapsed = time.monotonic()-t
        assert elapsed < 1.0, elapsed
        assert not group.exists()
        assert not any(Path("/proc/%d" % c).exists() for c in children)
        previous_pin = code
        code = None
        proc = subprocess.Popen([binary, "--headless"], env=env)
        wait(lambda: state(state="waiting") and Path("gotpin").read_text() != previous_pin)
        code = Path("gotpin").read_text()
        assert code != previous_pin
        wait(lambda: all(Path(n+".code").read_text().split()[0] == code
                         for n in ("luxairplay", "luxairmirror")))
        replace(mirror, f"state=waiting\npin={previous_pin}\npeer=\n")
        old = pid("luxairmirror")
        wait(lambda: not Path(f"/proc/{old}").exists())
        replace("luxairplay.state", "state=waiting\npin=123456\n")
        old = pid("luxairplay")
        wait(lambda: not Path(f"/proc/{old}").exists())
        assert state(mirror=None)
        print(f"PASS {binary.name}: shared PIN over private pipes, restarts and rotation, mismatched binaries stopped, local consent and handoff, four SIGSTOP children reaped in {elapsed:.3f} s")
    finally:
        if proc.poll() is None:
            proc.terminate()
            proc.wait(timeout=2)
        os.chdir(ROOT)


if __name__ == "__main__":
    if Path(sys.argv[0]).name.startswith("luxair"):
        fake(Path(sys.argv[0]).name)
    else:
        with tempfile.TemporaryDirectory() as tmp:
            check(Path(sys.argv[1]).resolve(), tmp)
