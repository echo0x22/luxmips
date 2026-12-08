#!/usr/bin/env python3
"""CPU and memory of LuxTerm on the projector, with the wall shown (luxterm --for), measured
from /proc over SSH: idle, typing, and a dmesg flood with 1 and 4 mirrored sessions.
Usage: VF320_HOST=... measure.py"""
import os, subprocess, sys, time, re
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from login_test import Term

H = os.environ.get("VF320_HOST", "luxmips.local")
SSH = ["ssh", "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=accept-new", "-o", "LogLevel=ERROR"]

def run(cmd, t=60):
    return subprocess.run(SSH + ["root@" + H, cmd], capture_output=True, timeout=t).stdout.decode()

SNAP = r"""head -1 /proc/stat; for p in $(pidof luxtermd luxterm-relay dropbear); do printf '%s %s ' $p "$(cat /proc/$p/comm)"; cut -d' ' -f14,15 /proc/$p/stat; done"""

def snap():
    ps = paint_stats()
    out = run(SNAP)
    lines = out.strip().split("\n")
    cpu = [int(x) for x in lines[0].split()[1:]]
    procs = {}
    for l in lines[1:]:
        f = l.split()
        if len(f) == 4:
            procs[int(f[0])] = (f[1], int(f[2]) + int(f[3]))
    return time.time(), cpu, procs, ps

def paint_stats():
    st = run("/usr/local/bin/luxterm --status")
    m = re.search(r"paints=(\d+) paint_us=(\d+) .*max_paint_us=(\d+)", st)
    c = re.search(r"paint_cpu_us=(\d+)", st)
    return (tuple(int(x) for x in m.groups()) if m else (0, 0, 0)) + (int(c.group(1)) if c else 0,)

def report(name, a, b):
    t = b[0] - a[0]
    tot = sum(b[1]) - sum(a[1]); idle = (b[1][3] + b[1][4]) - (a[1][3] + a[1][4])
    by = {}
    for p, (c, v) in b[2].items():
        if p in a[2]:
            by[c] = by.get(c, 0) + v - a[2][p][1]
    hz = 100.0
    pct = lambda ticks: 100.0 * ticks / hz / t
    np_ = b[3][0] - a[3][0]; us = b[3][1] - a[3][1]
    cpu = b[3][3] - a[3][3]
    line = "%-36s %5.1f s  busy %5.1f %%  luxtermd %5.1f %%  relays %5.1f %%  dropbear %5.1f %%  paints %4.1f/s, each %5.2f ms CPU (%5.2f ms wall)" % (
        name, t, 100.0 * (tot - idle) / max(1, tot), pct(by.get("luxtermd", 0)), pct(by.get("luxterm-relay", 0)), pct(by.get("dropbear", 0)),
        np_ / t, cpu / 1000.0 / max(1, np_), us / 1000.0 / max(1, np_))
    print(line)
    return line

def mem():
    return run("for p in $(pidof luxtermd) $(pidof luxterm-relay | cut -d' ' -f1); do echo $(cat /proc/$p/comm): $(grep -E 'VmRSS|RssAnon|RssFile' /proc/$p/status | tr -s ' \\t' ' ' | tr '\\n' ' '); done")

def login(cols=132, rows=43):
    t = Term(SSH + ["-tt", "root@" + H], cols=cols, rows=rows)
    assert t.expect("shown on the wall", 20), t.buf[-300:]
    t.expect(r"root@luxmips[^\n]*# ", 20)
    return t

def until_prompt(t, mark, limit=120):
    t0 = time.time()
    t.buf = b""
    t.send("%s; echo DONE-$((40+2))%s\r" % (mark[0], mark[1]))
    t.expect(r"DONE-42%s\r\n" % mark[1], limit)
    return time.time() - t0

print("oops before:", run("dmesg | grep -c '\\[#' || true").strip())
assert not run("pidof luxcube luxdoom luxplay luxpad luxterm luxanti luxspd luxcube-test || true").strip(), "a game is running"
results = []
print("dmesg size:", run("dmesg | wc -c").strip(), "bytes")
shower = subprocess.Popen(SSH + ["root@" + H, "/usr/local/bin/luxterm --for 400"], stdin=subprocess.PIPE)  # closing it leaves
time.sleep(4)
a = snap(); time.sleep(10); b = snap(); results.append(report("waiting screen (60 Hz light)", a, b))
print([l for l in run("/usr/local/bin/luxterm --status").splitlines() if "anim" in l])
st0 = paint_stats()
s1 = login()
time.sleep(3)
st1 = paint_stats()
print("first session joins (morph out of the card + full paint): %d paints, %.1f ms CPU, max wall %.1f ms" % (st1[0] - st0[0], (st1[3] - st0[3]) / 1000.0, st1[2] / 1000.0))
print(mem())
a = snap(); time.sleep(10); b = snap(); results.append(report("1 session, idle", a, b))
a = snap()
t0 = time.time()
while time.time() - t0 < 10:
    s1.send("x"); time.sleep(0.1)
s1.send("\x15")
b = snap(); results.append(report("1 session, typing 10 keys/s", a, b))
a = snap()
dt = until_prompt(s1, ("for i in $(seq 30); do dmesg; done", "A"))
b = snap(); results.append(report("1 session, dmesg x30 (%.1f s)" % dt, a, b))
print(run("/usr/local/bin/luxterm --status").strip())
others = [login() for _ in range(3)]
time.sleep(3)
a = snap(); time.sleep(10); b = snap(); results.append(report("4 sessions, idle", a, b))
a = snap()
for i, s in enumerate([s1] + others):
    s.buf = b""
    s.send("for i in $(seq 30); do dmesg; done; echo DONE-$((40+2))B%d\r" % i)
t0 = time.time()
for i, s in enumerate([s1] + others):
    s.expect(r"DONE-42B%d\r\n" % i, 180)
dt = time.time() - t0
b = snap(); results.append(report("4 sessions, dmesg x30 each (%.1f s)" % dt, a, b))
print(run("/usr/local/bin/luxterm --status").strip())
print(mem())
for s in [s1] + others:
    s.send("exit\r")
for s in [s1] + others:
    s.wait(15)
run("kill $(pidof luxterm) 2>/dev/null")		# closing the app gives the screen back
shower.stdin.close()
try:
    shower.wait(10)
except subprocess.TimeoutExpired:
    shower.kill()
time.sleep(2)
print(run("/usr/local/bin/luxterm --status").strip())
print("fg=" + run("fgconsole").strip(), "oops after:", run("dmesg | grep -c '\\[#' || true").strip())
