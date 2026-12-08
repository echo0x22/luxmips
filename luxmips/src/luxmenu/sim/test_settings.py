#!/usr/bin/env python3
"""Exercise the Settings remote routes on x86 and MIPS and compare their rendered output."""
import argparse
import os
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile

from PIL import Image, ImageChops

src = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("directory", type=Path)
work = parser.parse_args().directory.resolve()
work.mkdir(exist_ok=True, parents=True)
env = dict(os.environ, LUXMENU_TIME="2026-11-16 21:47")
# Reaching the persisted buffer after returning from HDMI and Cast also tests BACK focus.
# Routes follow the current layout: Settings opens on Display; Sound, Inputs and Interface
# are the next categories down; Inputs lists HDMI, sharpness, direct output, Cast, buffer and the
# receivers; Interface starts with Language; Sound ends with the menu clicks.
routes = {
    "full": "menu",
    "saturation": "ok down down right",
    "clicks": "back down ok down down down down down right",
    "inputs": "back down ok",
    "hdmi": "ok",
    "hdmi-direct": "back down down right",
    "hdmi-sharpness": "up right",
    "cast": "down down ok",
    "buffer": "back down right",
    "menu": "back down ok down right down left down left",
    "home": "home",
    "apps": "ok",
    "quick-lamp": "menu left",
    "sources": "source",
    "source-hdmi-focus": "down",
    "source-cancel": "back",
    "wireless-source": "source down down ok",
    "wireless-current": "source",
    "wireless-quick": "settings",
    "quick-contrast": "down down right",
    "quick-saturation": "down right",
    "quick-sharpness": "down right",
    "settings-key": "down down down down down ok",
    # (sharpness left the Display page: in the full Settings it is the second row of Inputs)
    "settings-sharpness": "down down ok down right",
}
script = work / "remote.txt"
script.write_text("".join("".join(f"key {key}\n" for key in keys.split()) + f"wait 700\nshot {name}\n"
                          for name, keys in routes.items()))
# Both launch routes must show the same native waiting view, including after an idle timeout.
with script.open("a") as out:
    out.write("key home\nctl launch airplay\nwait 700\nshot app-airplay\n")
    out.write("set idle 800\nwait 1050\nshot idle-airplay\nset idle 600000\n")
    out.write("key back\nwait 700\nshot back-airplay\nkey ok\nwait 700\nshot cast-airplay\n")
    for digits in ("8888", "888888"):
        out.write(f"set castpin {digits}\nwait 200\nshot pin-{digits}\n")
prefs = {"menu-options": "600000 0 0 1", "cast-latency": "Auto", "saturation": "60", "lamp": "95", "hdmi-direct": "1", "hdmi-sharpness": "8", "contrast": "55"}
targets = {"host": [src / "luxmenu-sim"], "mips": ["qemu-mipsel-static", "-cpu", "74Kf", src / "luxmenu-sim-mips"]}
for name, runner in targets.items():
    dest = work / name
    dest.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="luxmenu-settings-") as tmp:
        root = Path(tmp)
        subprocess.run(["sh", src / "sim/mkroot.sh", root], check=True, stdout=subprocess.DEVNULL)
        for app in ("miracast", "dlna", "airplay"):
            shutil.copy(src.parent / ("lux" + app) / (app + ".app"), root / "usr/share/luxmips/apps")
            exe = root / "usr/local/bin" / ("luxairgroup" if app == "airplay" else "lux" + app)
            exe.write_text("#!/bin/sh\nexit 0\n")
            exe.chmod(0o755)
        with (dest / "sim.log").open("w") as log, socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as hdmi:
            hdmi.bind(str(root / "run/luxhdmi.sock"))
            hdmi.settimeout(1)
            subprocess.run(runner + ["--root", root, "--script", script, "--out", dest, "--verify"],
                           check=True, stdout=log, stderr=log, cwd=src, env=env)
            assert [hdmi.recv(8) for _ in range(3)] == [b"p"] * 3, name
        for file, expected in prefs.items():
            actual = (root / "var/lib/luxmips" / file).read_text().strip()
            assert actual == expected, (name, file, actual, expected)
    ext = ".png" if name == "host" else ".ppm"
    def title_region(shot):
        return Image.open(dest / (shot + ext)).convert("RGB").crop((500, 140, 1190, 280))
    waiting = title_region("app-airplay")
    for shot in ("idle-airplay", "cast-airplay"):
        assert ImageChops.difference(waiting, title_region(shot)).getbbox() is None, (name, shot)
    assert ImageChops.difference(waiting, title_region("back-airplay")).getbbox(), name
    assert ImageChops.difference(waiting, title_region("home")).getbbox(), name
    # Measure painted glyphs against the actual card outline in the rendered output.
    for digits in ("8888", "888888"):
        frame = Image.open(dest / ("pin-" + digits + ext)).convert("RGB")
        plain = Image.open(dest / ("cast-airplay" + ext)).convert("RGB")
        delta = ImageChops.difference(frame, plain).convert("L")
        card = delta.crop((480, 343, 1220, 348)).point(lambda p: 255 if p > 12 else 0).getbbox()
        roi = frame.crop((480, 360, 1220, 430))
        red, green, blue = roi.split()
        ink = ImageChops.multiply(red.point(lambda p: 255 if p > 220 else 0),
                                  ImageChops.subtract(red, blue).point(lambda p: 255 if p > 65 else 0)).getbbox()
        assert card and ink and card[0] + 10 < ink[0] < ink[2] < card[2] - 10, (name, digits, card, ink)
    print(f"{name} verified {len(prefs)} persisted preferences", flush=True)
for name in routes:
    host = Image.open(work / "host" / (name + ".png")).convert("RGB")
    mips = Image.open(work / "mips" / (name + ".ppm")).convert("RGB")
    assert ImageChops.difference(host, mips).getbbox() is None, name
print(f"{len(routes)} menu screens match across x86 and MIPS")
