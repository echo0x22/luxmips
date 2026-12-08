#!/usr/bin/env python3
"""Check the actual Home/Ambient remote routes, reversal, and reduced-motion settings."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

from PIL import Image, ImageChops

MENU = Path(__file__).resolve().parents[1]
ROUTE = """wait 1500
shot home
key back
wait 340
shot mid
down home 1
wait 0
shot reverse
wait 750
shot awake
key back
wait 800
shot ambient
key ok
key settings
wait 1300
shot settings
wait 5000
shot later
key home
wait 800
set idle 1000
wait 2100
shot idle
"""


def run(output, runner, profile):
    output.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp) / "root"
        subprocess.run(["sh", MENU / "sim/mkroot.sh", root], check=True, stdout=subprocess.DEVNULL)
        (root / "var/lib/luxmips/menu-options").write_text(profile)
        script = Path(tmp) / "keys"
        script.write_text(ROUTE)
        with (output / "run.log").open("w") as log:
            subprocess.run([*runner, "--root", root, "--script", script, "--out", output, "--verify"],
                           cwd=MENU, env=dict(os.environ, LUXMENU_TIME="2026-11-16 21:47"),
                           check=True, stdout=log, stderr=log)
    return {f.stem: Image.open(f).convert("RGB") for f in output.iterdir() if f.suffix in (".png", ".ppm")}


def bright(image):
    return image.convert("L").point(lambda v: 255 if v > 120 else 0)


def check(frames, motion):
    f = frames
    # The moving soft light can move antialiased edges across the luminance threshold.
    # Check the clock silhouettes and allow that one-pixel coverage variation.
    for a, b, box in (("home", "awake", (55, 430, 345, 524)),
                      ("ambient", "idle", (650, 86, 1217, 251))):
        first = bright(f[a]).crop(box)
        second = bright(f[b]).crop(box)
        assert first.histogram()[255] > 1800
        assert ImageChops.difference(first, second).histogram()[255] < 200
    assert bright(f["settings"]).crop((104, 42, 400, 105)).getbbox()  # full Settings header
    assert bright(f["settings"]).crop((90, 200, 350, 620)).getbbox()  # its category labels
    background = (450, 586, 1140, 635)
    assert bool(ImageChops.difference(f["settings"], f["later"]).crop(background).getbbox()) == motion
    if motion:
        assert ImageChops.difference(f["mid"], f["reverse"]).getbbox() is None
        # The clock has left its small Home position and stays visible between endpoints.
        assert bright(f["mid"]).crop((416, 466, 810, 582)).histogram()[255] > 650
        assert bright(f["mid"]).crop((800, 95, 1216, 251)).histogram()[255] < 250
    else:
        assert ImageChops.difference(f["mid"], f["ambient"]).getbbox() is None


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--mips", action="store_true", help="also compare the static MIPS simulator")
    args = parser.parse_args()
    for label, on in (("motion", True), ("off", False)):
        pref = f"300000 {int(on)} {int(on)} 0\n"
        host = run(args.output.resolve() / label, [MENU / "luxmenu-sim"], pref)
        check(host, on)
        if args.mips:
            mips = run(args.output.resolve() / (label + "-mips"),
                       ["qemu-mipsel-static", "-cpu", "74Kf", MENU / "luxmenu-sim-mips"], pref)
            for name, frame in host.items():
                assert ImageChops.difference(frame, mips[name]).getbbox() is None, name
        print(f"{label}: {len(host)} frames passed")
