#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""POWER key timing (power.c) in luxmenu-sim:
  - single short press -> Settings > System (after the 500 ms double-press gap)
  - double press within 500 ms -> Sleep card -> luxpower sleep -> keys swallowed -> POWER wakes
  - hold 1000 ms then release -> countdown card shown, then cancelled (no poweroff)
  - hold 2600 ms -> Off card -> luxpower poweroff

Both compositor modes (plane and graphics) with --verify (zero stale pixels).
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from PIL import Image, ImageChops

MENU = Path(__file__).resolve().parents[1]

SCENARIO_SLEEP = """wait 300
shot home
key power 80
wait 150
key power 80
wait 200
shot sleep_card
wait 1200
key down
wait 150
key power 80
wait 250
shot woke
"""

SCENARIO_HOLD_CANCEL = """wait 1200
shot home
key power 1100
wait 300
shot after_cancel
"""

SCENARIO_HOLD_OFF = """wait 1200
key power 2700
wait 500
shot off_card
wait 3200
"""

SCENARIO_SINGLE = """wait 1200
shot home
key power 80
wait 900
shot settings_power
"""


def run(output, graphics, script_text):
    output.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp) / "root"
        subprocess.run(["sh", MENU / "sim/mkroot.sh", root], check=True, stdout=subprocess.DEVNULL)
        (root / "var/lib/luxmips/menu-options").write_text("300000 1 0 0\n")
        script = Path(tmp) / "keys"
        script.write_text(script_text)
        with (output / "run.log").open("w") as log:
            r = subprocess.run(
                [MENU / "luxmenu-sim", *(["-g"] if graphics else []),
                 "--root", root, "--script", script, "--out", output, "--verify"],
                cwd=MENU, env=dict(os.environ, LUXMENU_TIME="2026-11-28 18:00"),
                stdout=log, stderr=log,
            )
    text = (output / "run.log").read_text()
    imgs = {f.stem: Image.open(f).convert("RGB") for f in output.iterdir() if f.suffix in (".png", ".ppm")}
    return r.returncode, text, imgs


def check_mode(outdir, graphics):
    mode = "graphics" if graphics else "plane"
    ok = []

    def need(cond, msg):
        print(("ok   " if cond else "FAIL ") + f"{mode}: {msg}")
        ok.append(bool(cond))

    rc, log, f = run(outdir / f"{mode}-sleep", graphics, SCENARIO_SLEEP)
    need(rc == 0 and "VERIFY FAILED" not in log and "stale" not in log, "sleep/wake verify clean")
    need("would run luxpower sleep" in log, "double press triggered luxpower sleep")
    need("would run luxpower wake" in log, "single press while asleep triggered luxpower wake")
    need("would run luxpower poweroff" not in log, "sleep/wake did not trigger poweroff")
    need(ImageChops.difference(f["home"], f["sleep_card"]).getbbox() is not None, "sleep card drawn")
    need(ImageChops.difference(f["home"], f["woke"]).getbbox() is None,
         "woke back to identical Home (key down while asleep was swallowed)")

    rc, log, f = run(outdir / f"{mode}-cancel", graphics, SCENARIO_HOLD_CANCEL)
    need(rc == 0 and "VERIFY FAILED" not in log and "stale" not in log, "hold-cancel verify clean")
    need("would run luxpower poweroff" not in log and "would run luxpower sleep" not in log,
         "1.1 s hold cancelled without sleep or poweroff")
    need(ImageChops.difference(f["home"], f["after_cancel"]).getbbox() is None,
         "Home restored cleanly after cancelled hold")

    rc, log, f = run(outdir / f"{mode}-off", graphics, SCENARIO_HOLD_OFF)
    need(rc == 0 and "VERIFY FAILED" not in log and "stale" not in log, "hold-off verify clean")
    need("would run luxpower poweroff" in log, "2.7 s hold triggered luxpower poweroff")

    rc, log, f = run(outdir / f"{mode}-single", graphics, SCENARIO_SINGLE)
    need(rc == 0 and "VERIFY FAILED" not in log and "stale" not in log, "single-press verify clean")
    need("would run luxpower" not in log, "single press did not sleep or poweroff")
    need(ImageChops.difference(f["home"], f["settings_power"]).getbbox() is not None,
         "single press opened Settings > System > Power")

    return all(ok)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("output", type=Path)
    a = ap.parse_args()
    good = True
    for g in (False, True):
        good &= check_mode(a.output.resolve(), g)
    sys.exit(0 if good else 1)
