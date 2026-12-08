#!/usr/bin/env python3
"""Exercise the Home and Settings transition with real remote key events."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile
from PIL import Image, ImageChops, ImageStat

MENU = Path(__file__).resolve().parents[1]
ROUTE = """wait 1400
shot home
down settings 1
wait 80
shot outgoing
down home 1
wait 0
shot reverse
wait 40
shot returning
down settings 1
wait 0
shot reverse_again
wait 500
shot settings
down home 1
wait 235
shot incoming
down settings 1
wait 0
shot reverse_late
wait 500
shot settings_again
key back 1
wait 500
shot home_again
key down 1
wait 600
shot home_focus
key ok 1
wait 560
shot selected
key back 1
wait 530
shot focus_return
key up 1
down settings 1
wait 32
shot moving_focus
down home 1
wait 0
shot focus_reverse
wait 500
key settings 1
wait 500
key down 1
wait 350
shot sound
down home 1
wait 40
shot leaving_sound
down settings 1
wait 0
shot sound_reverse
wait 500
shot last_settings
"""


def diff(a, b, box=None):
    d = ImageChops.difference(a, b)
    if box:
        d = d.crop(box)
    return sum(ImageStat.Stat(d).mean) / 3


def run(runner, out, motion, drift):
    out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as name:
        base = Path(name)
        root = base / "root"
        subprocess.run(["sh", MENU / "sim/mkroot.sh", root], check=True, stdout=subprocess.DEVNULL)
        (root / "var/lib/luxmips/menu-options").write_text(f"300000 {int(motion)} {int(drift)} 0\n")
        script = base / "keys"
        script.write_text(ROUTE)
        with (out / "run.log").open("w") as log:
            subprocess.run([*runner, "--root", root, "--script", script, "--out", out, "--verify"],
                           check=True, cwd=MENU, stdout=log, stderr=log,
                           env=dict(os.environ, LUXMENU_TIME="2026-11-16 21:47"))
    return {p.stem: Image.open(p).convert("RGB") for p in out.iterdir() if p.suffix in (".png", ".ppm")}


def check(f, motion, drift):
    for early, late in (("settings", "settings_again"), ("settings", "selected"),
                        ("home", "home_again"), ("home_focus", "focus_return")):
        # The breathing lens is live at Home. Compare the clock, category names and header.
        a, b = f[early], f[late]
        if drift:
            a, b = (i.convert("L").point(lambda v: 255 if v > 120 else 0).convert("RGB") for i in (a, b))
        for area in ((940, 110, 1250, 624), (50, 426, 300, 567)):
            assert diff(a, b, area) <= (0.65 if drift else 0), (early, late)
    assert diff(f["settings"], f["home"], (50, 426, 300, 567)) > 3
    for before, after in (("outgoing", "reverse"), ("returning", "reverse_again"),
                          ("incoming", "reverse_late"), ("moving_focus", "focus_reverse"),
                          ("leaving_sound", "sound_reverse")):
        if motion:
            assert diff(f[before], f[after]) < 0.005, (before, after, diff(f[before], f[after]))
        else:
            assert diff(f[before], f[after]) > 1, (before, after)
    if motion:
        # Empty area around the Home lens and its ray. The soft picture must already
        # leave Home before the outgoing items finish, then return with the key.
        area = (409, 384, 715, 418)
        distance = [diff(f["home"], f[tag], area) for tag in ("outgoing", "returning", "settings")]
        assert 0 < distance[1] < distance[0] < distance[2], distance
        # Return to the selected Sound category when reversing a departure from Settings.
        box = (540, 150, 1140, 596)
        assert diff(f["sound"], f["last_settings"], box) < (3 if drift else 0.01)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("out", type=Path)
    p.add_argument("--sim", type=Path, default=MENU / "luxmenu-sim")
    p.add_argument("--mips", action="store_true")
    args = p.parse_args()
    runner = (["qemu-mipsel-static", "-cpu", "74Kf"] if args.mips else []) + [args.sim.resolve()]
    for label, motion, drift in (("on", True, False), ("off", False, False), ("lit", True, True)):
        frames = run(runner, args.out.resolve() / label, motion, drift)
        check(frames, motion, drift)
        print(f"Home / Settings, motion {label}: {len(frames)} frames passed")
