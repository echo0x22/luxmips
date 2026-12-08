#!/usr/bin/env python3
"""LuxTerm login tests: real interactive sessions driven through a pty.

  login_test.py host     the relay and luxtermd built for the laptop (make host-test), a fake
                         SSH_CONNECTION, a private socket: fallback, mirroring, sizes, nomirror,
                         a stopped and a killed daemon, nine sessions
  login_test.py device   `ssh -tt root@$VF320_HOST` sessions against the projector: notice, sizes,
                         nomirror, the kill switch, plain `ssh host cmd`, the daemon surviving
Device runs that take the screen or much CPU go under the shared lock:
  flock -w 1800 scratchpad/device/screen.lock python3 sim/measure.py   (scratchpad/device/README.md)
"""
import os, pty, select, signal, subprocess, sys, time, tempfile, re

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.dirname(HERE)
fails = 0

def check(ok, what):
    global fails
    print(("  ok    " if ok else "  FAIL  ") + what)
    if not ok:
        fails += 1

class Term:
    """A process on the slave side of a pty we hold the master of."""
    def __init__(self, argv, env=None, cols=120, rows=40):
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            import fcntl, termios, struct
            fcntl.ioctl(0, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
            os.execvpe(argv[0], argv, env or os.environ)
        self.buf = b""
        self.status = None
    def read(self, t=0.2):
        end = time.time() + t
        while True:
            left = end - time.time()
            if left <= 0:
                break
            r, _, _ = select.select([self.fd], [], [], left)
            if not r:
                break
            try:
                d = os.read(self.fd, 65536)
            except OSError:
                break
            if not d:
                break
            self.buf += d
        return self.buf
    def expect(self, pat, t=10.0):
        end = time.time() + t
        rx = re.compile(pat.encode() if isinstance(pat, str) else pat)
        while time.time() < end:
            m = rx.search(self.buf)
            if m:
                return m
            self.read(0.1)
        return None
    def send(self, s):
        os.write(self.fd, s.encode() if isinstance(s, str) else s)
    def wait(self, t=10.0):
        end = time.time() + t
        while time.time() < end:
            p, st = os.waitpid(self.pid, os.WNOHANG)
            if p:
                self.status = os.waitstatus_to_exitcode(st)
                return self.status
            self.read(0.05)
        return None
    def kill(self):
        try:
            os.kill(self.pid, signal.SIGKILL)
        except OSError:
            pass

# ---------------------------------------------------------------- host
def host():
    b = os.path.join(SRC, "build/host")
    tmp = tempfile.mkdtemp(prefix="luxterm-test-")
    sock = os.path.join(tmp, "sock")
    sh = os.path.join(tmp, "tsh")
    with open(sh, "w") as f:
        f.write("#!/bin/sh\nexec /bin/bash --noprofile --norc -i\n")
    os.chmod(sh, 0o755)
    env = dict(os.environ, SSH_CONNECTION="10.9.8.7 51234 10.9.8.1 22", LUXTERM_SOCK=sock, SHELL=sh, PS1="$ ",
               PATH=b + ":" + os.environ["PATH"], TERM="xterm-256color")
    env.pop("LUXTERM_RELAY", None)
    relay = [os.path.join(b, "luxterm-relay")]
    status = lambda: subprocess.run([os.path.join(b, "luxterm"), "--status"], env=env, capture_output=True, text=True).stdout

    print("no daemon")
    t = Term(relay, env)
    check(t.wait(5) == 222, "relay without a daemon falls back (222), status %r" % t.status)
    check(b"wall" not in t.buf, "and prints nothing")

    d = subprocess.Popen([os.path.join(b, "luxtermd"), "-d", os.path.join(SRC, "luxterm.dat"), "-s", sock], stderr=open(os.path.join(tmp, "d.log"), "w"))
    time.sleep(0.3)
    print("mirrored session")
    t = Term(relay, env)
    check(t.expect("shown on the wall of luxmips. Type nomirror", 5) is not None, "notice at login")
    t.send("echo hi-$((1+2)); stty size\r")
    check(t.expect(r"hi-3\r\n23 88", 5) is not None, "shell works, pty is 88x23 (one pane; laptop 120x40)")
    st = status()
    check("10.9.8.7" in st and "88x23" in st, "daemon has the session: " + st.strip().replace("\n", " | "))
    print("second session: layout 2, sizes follow after 1 s")
    t2 = Term(relay, env)
    check(t2.expect("shown on the wall", 5) is not None, "second login mirrored")
    t2.send("stty size\r")
    check(t2.expect(r"26 50", 5) is not None, "second pty 50x26")
    time.sleep(1.4)
    t.send("stty size\r")
    check(t.expect(r"[\r\n]26 50\r\n[^\n]*\$ $", 5) is not None, "first pty resized to 50x26 after the layout change")
    print("nomirror")
    t2.send("luxterm-relay --detach\r")
    check(t2.expect("no longer shown on the wall", 5) is not None, "nomirror message")
    t2.send("stty size\r")
    check(t2.expect(r"[\r\n]40 120\r\n", 5) is not None, "detached pty back to the laptop size 120x40")
    time.sleep(1.3)
    st = status()
    check(st.count("10.9.8.7") == 1, "daemon dropped the detached session")
    t2.send("exit 0\r")
    check(t2.wait(5) == 0, "detached session exits 0")
    print("daemon stopped: a flood must not stall the session")
    d.send_signal(signal.SIGSTOP)
    t0 = time.time()
    t.send("seq 1 120000 | tr '\\n' ' ' | fold -w 79; echo; echo flood-done\r")
    check(t.expect("flood-done\r\n", 30) is not None, "flood finished in %.1f s with the daemon stopped" % (time.time() - t0))
    t.send("echo still-here\r")
    check(t.expect("still-here\r\n", 5) is not None, "session alive after the wall was dropped")
    d.send_signal(signal.SIGCONT)
    t.send("exit 3\r")
    check(t.wait(5) == 3, "exit status of the shell comes through (3), got %r" % t.status)
    print("daemon killed mid-session")
    t = Term(relay, env)
    t.expect("shown on the wall", 5)
    d.kill(); d.wait()
    t.send("echo alive-after-kill\r")
    check(t.expect("alive-after-kill\r\n", 5) is not None, "session survives the daemon")
    t.send("exit\r")
    check(t.wait(5) == 0, "exit 0")
    print("nine sessions")
    d = subprocess.Popen([os.path.join(b, "luxtermd"), "-d", os.path.join(SRC, "luxterm.dat"), "-s", sock], stderr=open(os.path.join(tmp, "d2.log"), "w"))
    time.sleep(0.3)
    ts = []
    for i in range(8):
        x = Term(relay, env)
        x.expect("shown on the wall", 5)
        ts.append(x)
    x = Term(relay, env)
    check(x.wait(5) == 222 and b"The wall is full" in x.buf, "ninth: 'The wall is full', plain shell (222)")
    st = status()
    check(st.count("10.9.8.7") == 8, "eight on the wall")
    for x in ts:
        x.send("exit\r")
    for x in ts:
        x.wait(5)
    print("nested login shell inside a mirrored session is not mirrored again")
    t = Term(relay, env)
    t.expect("shown on the wall", 5)
    t.send("luxterm-relay; echo rc=$?\r")
    check(t.expect(r"rc=222", 5) is not None, "LUXTERM_RELAY set: second relay falls back")
    t.send("exit\r"); t.wait(5)
    d.terminate(); d.wait()
    print("log:", open(os.path.join(tmp, "d2.log")).read()[-300:].strip().replace("\n", " | "))

# ---------------------------------------------------------------- device
def device():
    h = os.environ.get("VF320_HOST", "luxmips.local")
    ssh = ["ssh", "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=accept-new", "-o", "LogLevel=ERROR"]
    run = lambda cmd, t=30: subprocess.run(ssh + ["root@" + h, cmd], capture_output=True, timeout=t)
    print("plain ssh host cmd")
    r = run("echo ok")
    check(r.stdout == b"ok\n" and r.returncode == 0, "ssh host 'echo ok' -> %r" % r.stdout)
    r = run("printf 'a\\0b\\n'; exit 7")
    check(r.stdout == b"a\0b\n" and r.returncode == 7, "binary output and exit status untouched (%r, %d)" % (r.stdout, r.returncode))
    r = subprocess.run(ssh + ["-T", "root@" + h], input=b"echo notty; exit 5\n", capture_output=True, timeout=30)
    check(b"notty" in r.stdout and b"wall" not in r.stdout and r.returncode == 5, "ssh -T: not mirrored (%r, %d)" % (r.stdout[-60:], r.returncode))
    print("interactive login")
    t = Term(ssh + ["-tt", "root@" + h], cols=132, rows=43)
    check(t.expect("This session is shown on the wall of luxmips. Type nomirror to stop.", 15) is not None, "notice at login")
    t.expect(r"root@luxmips[^\n]*# ", 15)
    t.send("stty size; echo x-$((6*7))\r")
    check(t.expect(r"23 88\r\nx-42", 10) is not None, "pty 88x23 on a 132x43 laptop window")
    st = run("/usr/local/bin/luxterm --status").stdout.decode()
    check("88x23" in st, "daemon shows it: " + st.strip().replace("\n", " | "))
    t.send("nomirror\r")
    check(t.expect("no longer shown on the wall", 10) is not None, "nomirror")
    t.send("stty size\r")
    check(t.expect(r"43 132", 10) is not None, "back to the laptop size")
    t.send("exit\r")
    check(t.wait(15) == 0, "logout")
    print("kill switch")
    run("touch /etc/luxterm.disable")
    t = Term(ssh + ["-tt", "root@" + h], cols=132, rows=43)
    t.expect(r"root@luxmips[^\n]*# ", 15)
    t.send("stty size\r")
    check(t.expect(r"43 132", 10) is not None and b"shown on the wall" not in t.buf, "disabled: plain login, laptop size")
    t.send("exit\r"); t.wait(15)
    run("rm -f /etc/luxterm.disable")
    print("daemon survives a session ending")
    pid1 = run("pidof luxtermd").stdout.strip()
    t = Term(ssh + ["-tt", "root@" + h], cols=100, rows=30)
    t.expect("shown on the wall", 15)
    t.expect(r"root@luxmips[^\n]*# ", 15)
    t.send("exit\r"); t.wait(15)
    time.sleep(1.5)
    pid2 = run("pidof luxtermd").stdout.strip()
    check(pid1 and pid1 == pid2, "luxtermd still running (%s -> %s)" % (pid1, pid2))

if __name__ == "__main__":
    {"host": host, "device": device}[sys.argv[1] if len(sys.argv) > 1 else "host"]()
    print("FAILED: %d" % fails if fails else "all passed")
    sys.exit(1 if fails else 0)
