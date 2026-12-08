#!/usr/bin/env python3
"""Exercise the USB photo route and compare real scene pixels on host and MIPS."""
from pathlib import Path
import os
import argparse
import subprocess
import tempfile
from PIL import Image, ImageChops

src = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("directory", type=Path)
args = parser.parse_args()
work = args.directory.resolve()
work.mkdir(parents=True, exist_ok=True)

with tempfile.TemporaryDirectory(dir=work) as tmp:
    root = Path(tmp)
    subprocess.run(["sh", src / "sim/mkroot.sh", root], check=True, stdout=subprocess.DEVNULL)
    stick = root / "mnt/stick"
    photos = stick / ("Long folder name " * 8 + "с кириллицей")
    photos.mkdir()
    movie = photos / ("000 A title with ' quotes & " + "длинное название " * 5 + ".mp4")
    movie.touch()
    for name, colour in [("000-red.jpg", (225, 12, 18)), ("001-green.png", (14, 190, 61)),
                         ("002-blue.bmp", (10, 40, 210))]:
        image = Image.new("RGB", (96, 48), colour)
        image.putpixel((0, 0), (255, 255, 255))
        image.save(photos / name)
    (photos / "003-damaged.png").write_bytes(b"invalid photo payload")
    script = work / "remote.txt"
    script.write_text("""wait 1500
key up
key ok
wait 500
key down
key down
key right
key ok
wait 400
shot jpeg
key right
wait 400
shot png
key ok
wait 3400
shot bmp
key ok
wait 3500
shot paused
key right
wait 200
shot damaged
key up
key ok
wait 250
shot recovered
key back
wait 400
shot files
set playtest 0
wait 100
""")
    # The virtual clock makes both architectures' menu captures reproducible.
    env = dict(os.environ, LUXMENU_TIME="2026-11-17 15:00")
    for target, runner in [("host", [src / "luxmenu-sim"]), ("graphics", [src / "luxmenu-sim", "-g"]),
                           ("mips", ["qemu-mipsel-static", "-cpu", "74Kf", src / "luxmenu-sim-mips"])]:
        out = work / target
        out.mkdir(exist_ok=True)
        with (work / (target + ".log")).open("w") as log:
            subprocess.run([*runner, "--root", root, "--assets", src / "luxmenu.dat", "--script", script,
                            "--out", out, "--verify"], check=True, stdout=log, stderr=subprocess.STDOUT, env=env)
        assert "player argv[1]=" + str(movie) + "\n" in (work / (target + ".log")).read_text()
        for name, colour in [("jpeg", (225, 12, 18)), ("png", (14, 190, 61)), ("bmp", (10, 40, 210)),
                             ("paused", (10, 40, 210)), ("recovered", (10, 40, 210))]:
            img = Image.open(next(out.glob(name + ".*"))).convert("RGB")
            seen = img.getpixel((600, 330))
            assert max(abs(a-b) for a,b in zip(seen, colour)) <= 4, (target, name, seen, colour)
        for name in ["damaged", "files"]:
            img = Image.open(next(out.glob(name + ".*"))).convert("RGB")
            assert img.getpixel((600, 330)) != (10, 40, 210)
    for host in (work / "host").glob("*.png"):
        mips = work / "mips" / (host.stem + ".ppm")
        assert not ImageChops.difference(Image.open(host).convert("RGB"), Image.open(mips)).getbbox(), host.stem
    print("JPEG, PNG, BMP, slide advance and pause, damaged file, reopen and Back passed on host and MIPS.")
