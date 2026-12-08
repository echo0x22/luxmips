#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""YouTube TV receiver screen (S_YOUTUBE) in LuxMenu:
  - appears on the Apps rail when /usr/local/bin/luxyoutube is installed
  - opening YouTube (via Apps or `ctl launch youtube`) touches /run/luxyoutube.ui
  - displays the 12-digit TV code and status from /run/luxyoutube.state
  - leaving with BACK unlinks /run/luxyoutube.ui

Tests English & Russian, both plane and graphics modes, with --verify (zero stale pixels).
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from PIL import Image, ImageChops

MENU = Path(__file__).resolve().parents[1]

SCRIPT_OPEN = """wait 400
ctl launch youtube
wait 500
shot yt-code
key back
wait 500
shot yt-back
"""

SCRIPT_STAY = """wait 400
ctl launch youtube
wait 500
shot yt-open
"""


def make_root(root, lang="en"):
    subprocess.run(["sh", MENU / "sim/mkroot.sh", root], check=True, stdout=subprocess.DEVNULL)
    (root / "var/lib/luxmips/menu-options").write_text("300000 1 0 0\n")
    (root / "var/lib/luxmips/lang").write_text(lang + "\n")
    yt = root / "usr/local/bin/luxyoutube"
    yt.write_text("#!/bin/sh\nexit 0\n")
    yt.chmod(0o755)
    (root / "run/luxyoutube.state").write_text(
        "state=ready\nname=LuxMIPS\ncode=123 456 789 012\npeer=\nport=8321\n"
    )


def run_sim(root, outdir, script_text, graphics=False):
    outdir.mkdir(parents=True, exist_ok=True)
    script = outdir / "keys.txt"
    script.write_text(script_text)
    with (outdir / "run.log").open("w") as log:
        r = subprocess.run(
            [MENU / "luxmenu-sim", *(["-g"] if graphics else []),
             "--root", root, "--script", script, "--out", outdir, "--verify"],
            cwd=MENU, env=dict(os.environ, LUXMENU_TIME="2026-11-28 18:22"),
            stdout=log, stderr=log,
        )
    text = (outdir / "run.log").read_text()
    imgs = {f.stem: Image.open(f).convert("RGB") for f in outdir.iterdir() if f.suffix in (".png", ".ppm")}
    return r.returncode, text, imgs


def check_mode(outdir, graphics, lang):
    tag = f"{'graphics' if graphics else 'plane'}-{lang}"
    ok = []

    def need(cond, msg):
        print(("ok   " if cond else "FAIL ") + f"{tag}: {msg}")
        ok.append(bool(cond))

    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp) / "root"
        make_root(root, lang=lang)
        d = outdir / tag
        rc, log, _ = run_sim(root, d / "stay", SCRIPT_STAY, graphics)
        need(rc == 0 and "VERIFY FAILED" not in log and "stale" not in log, "open verify clean")
        need((root / "run/luxyoutube.ui").exists(), "opening S_YOUTUBE touched /run/luxyoutube.ui")

        rc2, log2, f = run_sim(root, d / "back", SCRIPT_OPEN, graphics)
        need(rc2 == 0 and "VERIFY FAILED" not in log2 and "stale" not in log2, "open+back verify clean")
        need(not (root / "run/luxyoutube.ui").exists(), "leaving S_YOUTUBE unlinked /run/luxyoutube.ui")
        need(ImageChops.difference(f["yt-code"], f["yt-back"]).getbbox() is not None,
             "BACK transitioned away from YouTube screen")
    return all(ok)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("output", type=Path)
    a = ap.parse_args()
    good = True
    for g in (False, True):
        for lang in ("en", "ru"):
            good &= check_mode(a.output.resolve(), g, lang)
    sys.exit(0 if good else 1)
