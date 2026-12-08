#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""The phone's laser dot and Center (luxremote: "laser X Y", "laser off", "pointer center" in the
control FIFO; here "ctl LINE" in the simulation script, which takes the same path): where the dot is
drawn, that it moves no focus, that it is gone 600 ms after the last line and 200 ms after "laser off",
over the photo viewer too, and where "pointer center" puts the pointer. Both compositor modes, with
the stale-pixel check.

    python3 sim/test_laser.py OUTDIR [--mips]      (after make luxmenu-sim; --mips: also the 74Kf build)
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from PIL import Image, ImageChops

MENU = Path(__file__).resolve().parents[1]
# (Home at rest: drift off, so that frames at different times are equal; all before the first pulse at 4 s)
ROUTE = """wait 1500
shot before
ctl laser 5000 5000
wait 100
shot centre
ctl laser 0 10000
wait 100
shot corner
ctl laser 6140 2170
wait 30
ctl laser 6140 4170
wait 30
ctl laser 6140 6170
wait 30
ctl laser 6140 7610
wait 30
shot sweep
wait 700
shot after
ctl laser 3000 3000
wait 150
ctl laser off
wait 250
shot off
"""
POINTER = """wait 1500
shot before
ctl pointer center
wait 200
shot pointer
"""
# Media > Photos > the first photo (a green one on the stick), then the dot over it
PHOTO = """wait 1500
key up
key ok
wait 500
key down
key down
key right
key ok
wait 400
shot photo
ctl laser 5000 5000
wait 100
shot photodot
ctl laser off
wait 250
shot photooff
"""


def run(output, runner, graphics, route=ROUTE):
    output.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp) / "root"
        subprocess.run(["sh", MENU / "sim/mkroot.sh", root], check=True, stdout=subprocess.DEVNULL)
        (root / "var/lib/luxmips/menu-options").write_text("300000 1 0 0\n")
        if route == PHOTO:
            (root / "mnt/stick/Laser photos").mkdir()
            Image.new("RGB", (160, 90), (14, 150, 61)).save(root / "mnt/stick/Laser photos/000-green.jpg")
        script = Path(tmp) / "keys"
        script.write_text(route)
        with (output / "run.log").open("w") as log:
            r = subprocess.run([*runner, *(["-g"] if graphics else []), "--root", root, "--script", script, "--out", output, "--verify"],
                               cwd=MENU, env=dict(os.environ, LUXMENU_TIME="2026-11-16 21:47"), stdout=log, stderr=log)
    text = (output / "run.log").read_text()
    return r.returncode, text, {f.stem: Image.open(f).convert("RGB") for f in output.iterdir() if f.suffix in (".png", ".ppm")}


def red(px):
    r, g, b = px
    return r > 200 and g < 110 and b < 100


def centroid(img, ref, box=None):
    """the dot's core: red pixels that differ from the frame without it"""
    x0, y0, x1, y1 = box or (0, 0, img.width, img.height)
    pts = [(x, y) for y in range(y0, y1) for x in range(x0, x1)
           if red(img.getpixel((x, y))) and img.getpixel((x, y)) != ref.getpixel((x, y))]
    if not pts:
        return None, 0
    return (sum(p[0] for p in pts) / len(pts), sum(p[1] for p in pts) / len(pts)), len(pts)


def check(f, log, rc, mode, p, ph):
    ok = []

    def need(cond, what):
        print(("ok   " if cond else "FAIL ") + mode + ": " + what)
        ok.append(bool(cond))
    need(rc == 0 and "VERIFY FAILED" not in log and "stale" not in log, "verify clean (no stale pixels after the dot)")
    c, n = centroid(f["centre"], f["before"], (600, 320, 680, 400))
    need(c and abs(c[0] - 639.5) <= 1 and abs(c[1] - 359.5) <= 1 and n > 50, "laser 5000 5000: the red core at %s (%d px)" % (c and (round(c[0], 1), round(c[1], 1)), n))
    c, n = centroid(f["corner"], f["before"], (0, 700, 20, 720))
    need(c and c[0] < 5 and c[1] > 714, "laser 0 10000: a quarter of it in the bottom-left corner, at %s" % (c and (round(c[0], 1), round(c[1], 1)),))
    need(ImageChops.difference(f["before"], f["after"]).getbbox() is None,
         "700 ms after the last line the frame equals the one before the dot (and the sweep over Home's list moved no focus)")
    need(ImageChops.difference(f["before"], f["off"]).getbbox() is None, "250 ms after laser off: gone")
    # the arrow's light rim (its tip is the pointer's spot; the fill inside is dark, the shadow
    # around it reaches a few px further)
    pts = [(x, y) for y in range(300, 460) for x in range(560, 760)
           if min(p["pointer"].getpixel((x, y))) > 190 and p["pointer"].getpixel((x, y)) != p["before"].getpixel((x, y))]
    box = pts and (min(x for x, y in pts), min(y for x, y in pts), max(x for x, y in pts), max(y for x, y in pts))
    need(box and abs(box[0] - 640) <= 2 and abs(box[1] - 360) <= 2 and 15 <= box[2] - box[0] <= 25 and 28 <= box[3] - box[1] <= 40,
         "pointer center: the arrow's tip at (640, 360) (its rim: %s)" % (box,))
    c, n = centroid(ph["photodot"], ph["photo"], (600, 320, 680, 400))
    need(ImageChops.difference(ph["photo"], f["before"]).getbbox() and c and abs(c[0] - 639.5) <= 1 and abs(c[1] - 359.5) <= 1,
         "over the menu's photo viewer: the red core at %s" % (c and (round(c[0], 1), round(c[1], 1)),))
    need(ImageChops.difference(ph["photo"], ph["photooff"]).getbbox() is None, "and after laser off the photo is as it was")
    return all(ok)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("output", type=Path)
    ap.add_argument("--mips", action="store_true", help="also the static MIPS simulator (qemu-mipsel-static, 74Kf)")
    a = ap.parse_args()
    good = True
    for graphics in (False, True):
        mode = "graphics" if graphics else "plane"
        rc, log, frames = run(a.output.resolve() / mode, [MENU / "luxmenu-sim"], graphics)
        rc2, log2, ptr = run(a.output.resolve() / (mode + "-pointer"), [MENU / "luxmenu-sim"], graphics, POINTER)
        rc3, log3, pho = run(a.output.resolve() / (mode + "-photo"), [MENU / "luxmenu-sim"], graphics, PHOTO)
        good &= check(frames, log + log2 + log3, rc | rc2 | rc3, mode, ptr, pho)
        if a.mips:
            rc2, log2, mips = run(a.output.resolve() / (mode + "-mips"), ["qemu-mipsel-static", "-cpu", "74Kf", MENU / "luxmenu-sim-mips"], graphics)
            same = rc2 == 0 and all(ImageChops.difference(frames[k], mips[k]).getbbox() is None for k in frames)
            print(("ok   " if same else "FAIL ") + mode + ": the 74Kf build draws the same frames")
            good &= same
    sys.exit(0 if good else 1)
