#!/bin/sh
# Run the LuxMenu host simulation: both compositor modes, English and Russian, with the
# stale-pixel check. Output (PNGs, stats) in scratchpad/luxmenu-sim/.
set -eu
HERE=$(cd "$(dirname "$0")/.." && pwd)
OUT=${1:-$(cd "$HERE/../../.." && pwd)/scratchpad/luxmenu-sim}
cd "$HERE"
/usr/bin/make -s luxmenu-sim
if command -v qemu-mipsel-static >/dev/null; then /usr/bin/make -s luxmenu-sim-mips; fi
sh sim/mkroot.sh "$OUT/root" >/dev/null
mkdir -p "$OUT/plane" "$OUT/graphics" "$OUT/ru"
export LUXMENU_TIME="2026-11-16 21:47"
./luxmenu-sim --root "$OUT/root" --script sim/screens.txt --out "$OUT/plane" --verify
sh sim/mkroot.sh "$OUT/root" >/dev/null
./luxmenu-sim -g --root "$OUT/root" --script sim/screens.txt --out "$OUT/graphics" --verify
sh sim/mkroot.sh "$OUT/root" >/dev/null
rm "$OUT/root/usr/share/games/doom/DOOM2.WAD"		# the "Needs" state of an app entry
printf 'wait 1500\nshot 01-home\nkey ok\nwait 300\nkey ok\nwait 300\nshot 02-apps-needs\nkey back\nwait 200\nkey down\nwait 200\nshot 03-apps-system\nkey back\nwait 200\nkey down\nkey ok\nwait 300\nkey down\nkey down\nkey down\nkey down\nkey down\nwait 100\nshot 04-settings-about\n' > "$OUT/ru/script.txt"
./luxmenu-sim --lang ru --root "$OUT/root" --script "$OUT/ru/script.txt" --out "$OUT/ru" --verify
# the same simulation built for MIPS and run as a 74Kf: its screens must be bit-identical
if command -v qemu-mipsel-static >/dev/null; then
	sh sim/mkroot.sh "$OUT/root" >/dev/null
	rm -rf "$OUT/mips"; mkdir -p "$OUT/mips"
	# (with --verify like the host run: its check frames advance a dissolve that a shot may catch)
	qemu-mipsel-static -cpu 74Kf ./luxmenu-sim-mips --root "$OUT/root" --script sim/screens.txt --out "$OUT/mips" --verify >/dev/null 2>&1
	python3 - "$OUT" <<'PY'
import sys
from pathlib import Path
from PIL import Image, ImageChops
out = Path(sys.argv[1])
names = [line.split()[1] for line in Path("sim/screens.txt").read_text().splitlines() if line.startswith("shot ")]
errors = []
for name in names:
    host, mips = out / "plane" / (name + ".png"), out / "mips" / (name + ".ppm")
    if not host.is_file() or not mips.is_file():
        errors.append(name + " missing")
        continue
    with Image.open(host) as x, Image.open(mips) as y:
        if x.size != y.size or ImageChops.difference(x.convert("RGB"), y.convert("RGB")).getbbox():
            errors.append(name)
msg = "MIPS build under qemu (74Kf) vs host build: %d screens compared, %d differ" % (len(names), len(errors))
report = "\n".join([msg, *errors])
(out / "mips-check.txt").write_text(report + "\n"); print(report)
if errors or not names: sys.exit(1)
PY
	rm -rf "$OUT/mips"
fi
python3 sim/compare.py "$OUT" "$(cd "$HERE/../../.." && pwd)/scratchpad/luxmenu-mockups"
