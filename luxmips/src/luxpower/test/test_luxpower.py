#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""luxpower against register files (the host build): sleep, wake, off, the refusals and the panel keys.

The starting registers are the values read on the VF320 on 2026-11-28 (Linux rc1129, menu in
front): SYS gate 0x0e0c0f8e, GPIO L out 0x2 / dir 0x2, GPIO T out 0x20 / dir 0x30, T04/T05 mux
0xf0 (GPIO), T00 mux 4 (PWM0), PWM ctrl 0xc0010000, ch0 0x80, PWM0 0x05470000, ADC idle 0xea."""
import os
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
BIN = os.path.join(HERE, "..", "luxpower-host")
FAILS = []


def check(what, ok):
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        FAILS.append(what)


class Regs:
    def __init__(self, root):
        self.root = root
        self.files = {n: os.path.join(root, n + ".bin") for n in ("sys", "apb", "de")}
        for f in self.files.values():
            with open(f, "wb") as h:
                h.write(bytes(4096))

    def w32(self, blk, off, v):
        with open(self.files[blk], "r+b") as h:
            h.seek(off)
            h.write(struct.pack("<I", v))

    def r32(self, blk, off):
        with open(self.files[blk], "rb") as h:
            h.seek(off)
            return struct.unpack("<I", h.read(4))[0]

    def w8(self, blk, off, v):
        with open(self.files[blk], "r+b") as h:
            h.seek(off)
            h.write(bytes([v]))

    def device(self):
        self.w32("sys", 0x060, 0x0E0C0F8E)
        self.w32("sys", 0x054, 0x00000002)
        self.w32("sys", 0x058, 0x00000002)
        self.w8("sys", 0x4A1, 0x00)  # L01: GPIO
        self.w32("sys", 0x354, 0x00000020)
        self.w32("sys", 0x358, 0x00000030)
        self.w32("sys", 0x560, 0x00000004)  # T00 fn 4 (PWM0)
        self.w32("sys", 0x564, 0x0000F0F0)  # T04, T05: GPIO, strong drive
        self.w32("apb", 0x410, 0xC0010000)
        self.w32("apb", 0x414, 0x00000080)
        self.w32("apb", 0x41C, 0x05470000)
        self.w8("apb", 0x4D0, 0xEA)
        self.w32("de", 0x190, 0x20224002)  # plane on (bit 21)
        self.w32("de", 0x300, 0x00040001)  # graphics layer on
        self.w32("de", 0x350, 0x00000000)


def run(root, *args):
    env = dict(os.environ, LUXPOWER_ROOT=root, ASAN_OPTIONS="detect_leaks=0")
    p = subprocess.run([BIN, *args], env=env, capture_output=True, text=True, timeout=30)
    return p.returncode, p.stdout + p.stderr


def companion(root):
    try:
        with open(os.path.join(root, "companion.log")) as f:
            return f.read().split()
    except FileNotFoundError:
        return []


def fresh():
    root = tempfile.mkdtemp(prefix="luxpower-")
    os.makedirs(os.path.join(root, "run"))
    os.makedirs(os.path.join(root, "var/lib/luxmips"))
    r = Regs(root)
    r.device()
    return root, r


def test_sleep_wake():
    root, r = fresh()
    rc, out = run(root, "sleep")
    check("sleep: exit 0", rc == 0)
    check("sleep: PWM0 high counter 0, period kept", r.r32("apb", 0x41C) == 0x00000547)
    check("sleep: L01 = 0", r.r32("sys", 0x054) & 2 == 0)
    check("sleep: T04 untouched (panel stays powered)", r.r32("sys", 0x354) & 0x10 == 0)
    check("sleep: T05 = 0 (amplifier off)", r.r32("sys", 0x354) & 0x20 == 0)
    check("sleep: graphics layer off", r.r32("de", 0x300) & 1 == 0)
    check("sleep: plane off, other bits kept", r.r32("de", 0x190) == 0x20024002)
    check("sleep: hold bits released", r.r32("de", 0x350) & 1 == 0 and r.r32("de", 0x190) & 1 == 0)
    check("sleep: companion C6=0 then C7=1", companion(root) == ["C6=0", "C7=1"])
    check("sleep: state file", os.path.exists(os.path.join(root, "run/luxpower.state")))
    rc, out = run(root, "sleep")
    check("sleep again: nothing more sent", rc == 0 and companion(root) == ["C6=0", "C7=1"])
    rc, out = run(root, "wake")
    check("wake: exit 0", rc == 0)
    check("wake: PWM0 back", r.r32("apb", 0x41C) == 0x05470000)
    check("wake: L01, T04, T05 back", r.r32("sys", 0x054) == 2 and r.r32("sys", 0x354) == 0x20)
    check("wake: layers back", r.r32("de", 0x300) == 0x00040001 and r.r32("de", 0x190) == 0x20224002)
    check("wake: nothing playing -> stays muted, C6=1 last",
          companion(root) == ["C6=0", "C7=1", "C6=1"])
    check("wake: state file gone", not os.path.exists(os.path.join(root, "run/luxpower.state")))


def test_wake_playing_and_owner_changes():
    root, r = fresh()
    run(root, "sleep")
    open(os.path.join(root, "pcm-open"), "w").close()
    # meanwhile the menu reclaimed the screen (graphics on, plane off) and set the lamp itself
    r.w32("de", 0x300, 0x00040001)
    r.w32("apb", 0x41C, 0x036E01D9)
    run(root, "wake")
    check("wake while playing: C7=0 before C6=1", companion(root)[-2:] == ["C7=0", "C6=1"])
    check("wake: the new owner's layers stay (plane not forced on)",
          r.r32("de", 0x190) & (1 << 21) == 0 and r.r32("de", 0x300) & 1)
    check("wake: a lamp value set meanwhile stays", r.r32("apb", 0x41C) == 0x036E01D9)


def test_off():
    root, r = fresh()
    rc, out = run(root, "poweroff")
    check("poweroff: exit 0", rc == 0)
    check("poweroff: T04 = 1 (panel supply off)", r.r32("sys", 0x354) & 0x10)
    check("poweroff: light, amp off", r.r32("apb", 0x41C) == 0x547 and r.r32("sys", 0x354) & 0x20 == 0)
    check("poweroff: halts", "would run /sbin/poweroff" in out)
    # off after sleep: only the panel supply is added
    root, r = fresh()
    run(root, "sleep")
    run(root, "off")
    check("off after sleep: T04 = 1, no second C6/C7", r.r32("sys", 0x354) & 0x10 and companion(root) == ["C6=0", "C7=1"])
    run(root, "wake")
    check("wake after off: T04 = 0 again", r.r32("sys", 0x354) == 0x20)


def test_refusals():
    root, r = fresh()
    r.w8("sys", 0x565, 0x02)  # T05 given to another function
    r.w32("apb", 0x410, 0x80010000)  # PWM clock not as the loader leaves it
    r.w32("sys", 0x058, 0)  # L01 an input
    run(root, "sleep")
    check("refusal: PWM left alone", r.r32("apb", 0x41C) == 0x05470000)
    check("refusal: T05 left alone", r.r32("sys", 0x354) & 0x20)
    check("refusal: L01 left alone", r.r32("sys", 0x054) & 2)
    run(root, "wake")
    check("refusal: wake touches nothing it did not change", r.r32("apb", 0x41C) == 0x05470000)


def test_wake_without_record():
    root, r = fresh()
    r.w32("apb", 0x41C, 0x00000547)  # dark, no state file (a crash in between)
    r.w32("sys", 0x054, 0)
    r.w32("sys", 0x354, 0x10)
    with open(os.path.join(root, "var/lib/luxmips/lamp"), "w") as f:
        f.write("65\n")
    run(root, "wake")
    check("no record: lamp preference 65 %", r.r32("apb", 0x41C) == (878 << 16 | (1351 - 878)))
    check("no record: L01=1, T04=0, T05=1", r.r32("sys", 0x054) == 2 and r.r32("sys", 0x354) == 0x20)


def test_panel():
    root, r = fresh()
    idle = 0xEA
    seq = [idle] * 5
    seq += [5, 5, 5, 5]  # POWER (to ground), 4 samples
    seq += [idle] * 3
    seq += [idle - 10] * 3  # still idle (drift)
    seq += [40, 120] * 3  # bouncing between OK and RIGHT: no key
    seq += [idle] * 3
    seq += [150, 150, 150]  # MENU
    seq += [100]  # one sample of RIGHT on the way back
    seq += [idle] * 2
    seq += [13, 13]  # 105 mV: between the windows
    seq += [idle] * 2
    seq += [180, 180]  # LEFT (1453 mV)
    with open(os.path.join(root, "adc.txt"), "w") as f:
        f.write("\n".join(map(str, seq)) + "\n")
    rc, out = run(root, "panel")
    keys = [l for l in out.splitlines() if l.startswith("key ")]
    check("panel: POWER, MENU, LEFT with releases; no bounce, no gap key", keys == [
        "key 116 1", "key 116 0", "key 139 1", "key 139 0", "key 105 1", "key 105 0"])
    # a key held when it starts: nothing until the ladder is seen idle
    with open(os.path.join(root, "adc.txt"), "w") as f:
        f.write("\n".join(map(str, [40] * 5 + [idle] * 3 + [40] * 2)) + "\n")
    rc, out = run(root, "panel")
    keys = [l for l in out.splitlines() if l.startswith("key ")]
    check("panel: a key held at start counts only after idle", keys == ["key 352 1", "key 352 0"])


for t in (test_sleep_wake, test_wake_playing_and_owner_changes, test_off, test_refusals,
          test_wake_without_record, test_panel):
    t()
print("%d failed" % len(FAILS) if FAILS else "all passed")
sys.exit(1 if FAILS else 0)
