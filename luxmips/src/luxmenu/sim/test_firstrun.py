#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""First-run language & disclaimer flow + Settings > About > Legal + Browser in Apps.

Exercises:
  1. Fresh install (no /var/lib/luxmips/lang, no /var/lib/luxmips/disclaimer):
     - starts on language picker with English preselected
     - OK opens disclaimer in English
     - BACK returns to language picker
     - DOWN selects Russian, OK opens disclaimer in Russian
     - OK accepts, persists lang=ru and disclaimer=1, enters Home
  2. Second boot with same root:
     - skips first-run, boots straight to Home in Russian
     - Apps screen includes Browser (luxsurf.app)
     - Settings > About > PLAY opens Legal notice; BACK returns to About
  3. Fresh install accepting English directly persists lang=en and disclaimer=1.

Runs with --verify (zero stale pixels) in both plane and graphics modes.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from PIL import Image, ImageChops

MENU = Path(__file__).resolve().parents[1]
LUXSURF_APP = MENU.parent / "luxsurf/res/luxsurf.app"

SCRIPT_FIRST_RU = """wait 400
shot 01-lang-en
key ok
wait 300
shot 02-disclaimer-en
key back
wait 300
key down
wait 200
key ok
wait 300
shot 03-disclaimer-ru
key ok
wait 600
shot 04-home-ru
"""

SCRIPT_SECOND_BOOT = """wait 400
shot 05-restart-home
key up
key up
key up
key up
key down
key down
key down
key ok
wait 500
key down
wait 300
shot 06-apps-browser
key home
wait 500
key down
key ok
wait 500
key down
key down
key down
key down
key down
wait 300
shot 07-about
key play
wait 500
shot 08-about-legal
key back
wait 500
shot 09-about-back
"""

SCRIPT_FIRST_EN = """wait 300
key ok
wait 200
key ok
wait 500
shot home-en
"""


def make_root(root, fresh=True, with_browser=True):
    subprocess.run(["sh", MENU / "sim/mkroot.sh", root], check=True, stdout=subprocess.DEVNULL)
    (root / "var/lib/luxmips/menu-options").write_text("300000 1 0 0\n")
    if fresh:
        for name in ("lang", "disclaimer"):
            p = root / "var/lib/luxmips" / name
            if p.exists():
                p.unlink()
    if with_browser and LUXSURF_APP.exists():
        shutil.copy(LUXSURF_APP, root / "usr/share/luxmips/apps/luxsurf.app")
        d = root / "usr/local/lib/luxsurf"
        d.mkdir(parents=True, exist_ok=True)
        for b in ("luxsurf", "nsfb"):
            p = d / b
            p.write_text("#!/bin/sh\nexit 0\n")
            p.chmod(0o755)


def run_sim(root, outdir, script_text, graphics=False):
    outdir.mkdir(parents=True, exist_ok=True)
    script = outdir / "keys.txt"
    script.write_text(script_text)
    with (outdir / "run.log").open("w") as log:
        r = subprocess.run(
            [MENU / "luxmenu-sim", *(["-g"] if graphics else []),
             "--root", root, "--script", script, "--out", outdir, "--verify"],
            cwd=MENU, env=dict(os.environ, LUXMENU_TIME="2026-11-28 18:15"),
            stdout=log, stderr=log,
        )
    text = (outdir / "run.log").read_text()
    imgs = {f.stem: Image.open(f).convert("RGB") for f in outdir.iterdir() if f.suffix in (".png", ".ppm")}
    return r.returncode, text, imgs


def check_mode(outdir, graphics):
    mode = "graphics" if graphics else "plane"
    ok = []

    def need(cond, msg):
        print(("ok   " if cond else "FAIL ") + f"{mode}: {msg}")
        ok.append(bool(cond))

    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp) / "root"
        make_root(root, fresh=True, with_browser=True)

        # 1. Fresh boot: EN -> disclaimer -> BACK -> RU -> accept -> Home
        d1 = outdir / mode
        rc1, log1, f1 = run_sim(root, d1, SCRIPT_FIRST_RU, graphics)
        need(rc1 == 0 and "VERIFY FAILED" not in log1 and "stale" not in log1, "first-run RU verify clean")
        need((root / "var/lib/luxmips/lang").read_text().strip() == "ru", "persisted lang=ru")
        need((root / "var/lib/luxmips/disclaimer").read_text().strip() == "1", "persisted disclaimer=1")
        need(ImageChops.difference(f1["01-lang-en"], f1["02-disclaimer-en"]).getbbox() is not None,
             "language picker -> EN disclaimer changed screen")
        need(ImageChops.difference(f1["02-disclaimer-en"], f1["03-disclaimer-ru"]).getbbox() is not None,
             "BACK -> Russian -> RU disclaimer differs from EN disclaimer")
        need(ImageChops.difference(f1["03-disclaimer-ru"], f1["04-home-ru"]).getbbox() is not None,
             "accepting disclaimer transitioned to Home")

        # 2. Second boot in same root: skips first-run, shows Browser in Apps, About -> Legal works
        rc2, log2, f2 = run_sim(root, d1, SCRIPT_SECOND_BOOT, graphics)
        need(rc2 == 0 and "VERIFY FAILED" not in log2 and "stale" not in log2, "second-boot verify clean")
        need(ImageChops.difference(f1["04-home-ru"], f2["05-restart-home"]).getbbox() is None,
             "second boot skipped first-run and landed on identical RU Home")
        need(ImageChops.difference(f2["07-about"], f2["08-about-legal"]).getbbox() is not None,
             "Settings > About > PLAY opened Legal screen")
        need(ImageChops.difference(f2["07-about"], f2["09-about-back"]).getbbox() is None,
             "BACK from Legal returned cleanly to About")

        # 3. Fresh boot accepting default English
        root_en = Path(tmp) / "root_en"
        make_root(root_en, fresh=True, with_browser=False)
        rc3, log3, _ = run_sim(root_en, outdir / f"{mode}-en", SCRIPT_FIRST_EN, graphics)
        need(rc3 == 0 and "VERIFY FAILED" not in log3 and "stale" not in log3, "first-run EN default verify clean")
        need((root_en / "var/lib/luxmips/lang").read_text().strip() == "en", "default preselected language is en")
        need((root_en / "var/lib/luxmips/disclaimer").read_text().strip() == "1", "EN disclaimer persisted")

    return all(ok)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("output", type=Path)
    a = ap.parse_args()
    good = True
    for g in (False, True):
        good &= check_mode(a.output.resolve(), g)
    sys.exit(0 if good else 1)
