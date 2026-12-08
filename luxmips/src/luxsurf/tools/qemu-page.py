#!/usr/bin/env python3
"""Load one page in the MIPS browser under qemu-user on the laptop; screenshot, timings, memory.

    tools/qemu-page.py [--noblock] [--js] [--qcount] [--timeout S] URL OUT

Writes OUT.png (the 1280x720 picture after the page is done), OUT.log (browser stderr) and
OUT.json (first paint and done times as the emulated browser saw them, network fetches and
bytes, blocked requests, element-hiding selectors, peak guest memory). qemu-mipsel runs the guest
with guest_base 0, so in the emulator's /proc/PID/smaps every mapping below 4 GiB is guest memory
(anonymous = the browser's own heap and stacks; file = the binary, fonts, the filter index).
--qcount: guest instruction count (qcount.so plugin, tools/qcount.c) for the whole run.
Times under qemu are not device times; instruction counts are the better proxy."""
import argparse
import json
import os
import re
import subprocess
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIST = os.path.join(HERE, "dist")
LIB = os.path.join(DIST, "usr/local/lib/luxsurf")
GUEST_TOP = 1 << 32


def sample(pid, peak, stop):
    while not stop.is_set():
        anon = filep = adb = font = 0
        try:
            with open(f"/proc/{pid}/smaps") as f:
                inguest, kind, path = False, "anon", ""
                for line in f:
                    head = line.split(" ", 1)[0]
                    if "-" in head and ":" not in head:
                        parts = line.split()
                        inguest = int(head.split("-")[0], 16) < GUEST_TOP
                        path = parts[5] if len(parts) > 5 else ""
                        kind = "file" if path.startswith("/") else "anon"
                    elif inguest and line.startswith("Rss:"):
                        kb = int(line.split()[1])
                        if kind == "file":
                            filep += kb
                            if path.endswith("adblock.idx"):
                                adb += kb
                            elif path.endswith(".ttf"):
                                font += kb
                        else:
                            anon += kb
        except OSError:
            break
        peak["adblock_idx"] = max(peak.get("adblock_idx", 0), adb)
        peak["fonts"] = max(peak.get("fonts", 0), font)
        peak["anon"] = max(peak.get("anon", 0), anon)
        peak["file"] = max(peak.get("file", 0), filep)
        peak["total"] = max(peak.get("total", 0), anon + filep)
        time.sleep(0.2)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--noblock", action="store_true")
    ap.add_argument("--js", action="store_true")
    ap.add_argument("--qcount", action="store_true")
    ap.add_argument("--timeout", type=int, default=240)
    ap.add_argument("--delay", type=int, default=800, help="ms after done before the screenshot")
    ap.add_argument("--root", default=DIST, help="qemu -L prefix (tools/qemu-local.sh: one whose DNS fails at once)")
    ap.add_argument("url")
    ap.add_argument("out")
    a = ap.parse_args()
    tmp = tempfile.mkdtemp(prefix="luxsurf-q-")
    sites = os.path.join(tmp, "sites")
    if a.js:
        host = re.sub(r"^www\.", "", a.url.split("/")[2])
        with open(sites, "w") as f:
            f.write(f"{host} j\n")
    env = dict(os.environ, LUXSURF_FB="mem", LUXSURF_NOINPUT="1", LUXSURF_CTL="", LUXSURF_EXIT="1",
               LUXSURF_SHOT=a.out + ".ppm", LUXSURF_SHOT_DELAY=str(a.delay), LUXSURF_SITES=sites,
               LUXSURF_HOME=LIB, LUXSURF_ADB_LOG="1",
               LUXSURF_ADB=os.path.join(LIB, "adblock.idx") if not a.noblock else "/nonexistent")
    cmd = ["qemu-mipsel", "-cpu", "74Kf", "-L", a.root]
    if a.qcount:
        nm = subprocess.run([os.path.join(HERE, "../../../scratchpad/third_party/dl-toolchain-muslsf/"
                                          "mipsel-linux-muslsf-cross/bin/mipsel-linux-muslsf-nm"),
                             os.path.join(HERE, "build/nsfb.unstripped")], capture_output=True, text=True).stdout
        mark = next((ln.split()[0] for ln in nm.splitlines() if ln.endswith(" lux_mark")), None)
        cmd += ["-plugin", os.path.join(HERE, "build/qcount.so") + (f",m0={mark}" if mark else "")]
    cmd += [os.path.join(LIB, "nsfb"), "-v", "-f", "vf320", "-w", "1280", "-h", "720", a.url]
    t0 = time.monotonic()
    with open(a.out + ".log", "w") as log:
        p = subprocess.Popen(cmd, env=env, stdout=log, stderr=subprocess.STDOUT)
        peak, stop = {}, threading.Event()
        th = threading.Thread(target=sample, args=(p.pid, peak, stop))
        th.start()
        try:
            p.wait(timeout=a.timeout)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()
        stop.set()
        th.join()
    wall = time.monotonic() - t0
    text = open(a.out + ".log", errors="replace").read()
    res = dict(url=a.url, blocking=not a.noblock, js=a.js, wall_s=round(wall, 1), exit=p.returncode,
               peak_guest_kib=peak)
    m = re.search(r"luxsurf: first-paint \+(\d+) ms", text)
    res["first_paint_ms"] = int(m.group(1)) if m else None
    m = re.search(r"luxsurf: done \+(\d+) ms \S+ fetches=(\d+) bytes=(\d+) blocked=(\d+)", text)
    if m:
        res.update(done_ms=int(m.group(1)), fetches=int(m.group(2)), bytes=int(m.group(3)),
                   blocked=int(m.group(4)))
    m = re.search(r"element hiding: (\d+) class/id names, (\d+) selectors, (\d+) bytes", text)
    if m:
        res.update(hide_names=int(m.group(1)), hide_selectors=int(m.group(2)))
    res["blocked_log"] = len(re.findall(r"^adb: block", text, re.M))
    m = re.search(r"qcount: all total (\d+)", text)
    if m:
        res["guest_instructions"] = int(m.group(1))
    # lux_mark(): 0 navigation, 1 first paint, 2 done (the first navigation of the run)
    marks = [int(x) for x in re.findall(r"qcount: vcpu 0 mark 0 icount (\d+)", text)]
    if len(marks) >= 3:
        res["instr_to_paint"] = marks[1] - marks[0]
        res["instr_to_done"] = marks[2] - marks[0]
        res["instr_startup"] = marks[0]
        # 1.71 ns per instruction measured at 1008 MHz (luxcube), scaled to 1188 MHz
        res["est_device_paint_s"] = round(res["instr_to_paint"] * 1.45e-9, 2)
        res["est_device_done_s"] = round(res["instr_to_done"] * 1.45e-9, 2)
    if os.path.exists(a.out + ".ppm"):
        subprocess.run(["magick", a.out + ".ppm", a.out + ".png"], check=False)
        os.unlink(a.out + ".ppm")
    with open(a.out + ".json", "w") as f:
        json.dump(res, f, indent=1)
    print(json.dumps(res))


if __name__ == "__main__":
    main()
