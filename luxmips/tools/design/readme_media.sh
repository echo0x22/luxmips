#!/bin/sh
# The README's screenshots and its animation, made on the laptop from the same code that runs on the
# projector (no device, no personal data: the menu simulator's made-up root with "Example Wi-Fi").
#   luxmips/tools/design/readme_media.sh OUTDIR
# Needs: make, cc, zlib, python3 + Pillow, ImageMagick (magick), libwebp tools (cwebp, img2webp).
# Writes OUTDIR/*.webp (finished by readme_tiles.py); the SVG pictures come from readme_diagram.py.
# The phone remote picture (remote.webp) is cut from the remote's own screenshot sheet by hand.
set -eu
out=$(mkdir -p "$1" && cd "$1" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/../../src" && pwd)
work=$out/.work
rm -rf "$work"; mkdir -p "$work"

# ---- LuxMenu: a root with the real app entries, every program "installed" (empty stand-ins)
make -s -C "$src/luxmenu" luxmenu-sim
root=$work/root
sh "$src/luxmenu/sim/mkroot.sh" "$root" > /dev/null
rm -f "$root"/usr/share/luxmips/apps/console.app "$root"/usr/share/luxmips/apps/doom2.app
for a in luxanti/luanti.app luxspd/spd.app luxchess/chess.app luxarcade/blocks.app luxarcade/mines.app \
	luxarcade/snake.app luxsurf/res/luxsurf.app luxmenu/apps/sysmon.app luxmenu/apps/timer.app; do
	cp "$src/$a" "$root/usr/share/luxmips/apps/"
done
for p in /usr/local/bin/luxarcade /usr/local/bin/luxchess /usr/local/bin/luxanti /usr/local/bin/luxspd-bin \
	/usr/local/lib/luxsurf/nsfb; do
	mkdir -p "$root$(dirname "$p")"; : > "$root$p"; chmod +x "$root$p"
done
fresh() { rm -rf "$work/r"; cp -a "$root" "$work/r"; }

# stills: the simulator's own walk through every screen, then the ones the README shows
fresh
mkdir -p "$work/screens"
(cd "$src/luxmenu" && ./luxmenu-sim --root "$work/r" --script sim/screens.txt --out "$work/screens" > /dev/null)
for pair in 01-home:home 04-apps-games:apps 05-games-launcher:games 11-settings-sound-volume:sound \
	10-settings-picture-keystone:picture 19-cast:cast 22-media-files:files 30-ambient:ambient \
	17-settings-language-picker:languages; do
	mkdir -p "$work/stills"; cp "$work/screens/${pair%%:*}.png" "$work/stills/${pair#*:}.png"
done

# the animation: 25 frames a second through home, settings, sound, apps and games, to the clock
fresh
python3 - "$work/hero.txt" <<'PY'
import sys
keys = [["up",480],["up",480],["up",900],["down",260],["down",260],["down",700],["down",800],["ok",1000],["down",2400],["back",900],["up",700],["ok",1300],["ok",2200],["back",600],["back",900],["back",2600]]
n = 0
def hold(ms):
    global n
    s = ""
    for _ in range(0, ms, 40):
        s += f"wait 40\nshot h{n:04d}\n"
        n += 1
    return s
s = "wait 1500\n" + hold(1400)
for k, ms in keys:
    s += f"key {k}\n" + hold(ms)
open(sys.argv[1], "w").write(s)
PY
mkdir -p "$work/hero"
(cd "$src/luxmenu" && ./luxmenu-sim --root "$work/r" --script "$work/hero.txt" --out "$work/hero" > /dev/null)
python3 "$here/readme_tiles.py" frames "$work/hero" "$work/hero-card"
# a key frame every 2-4 frames: lossy frames blended onto the previous one drift into blocks and ghosts
img2webp -loop 0 -kmin 2 -kmax 4 -lossy -q 72 -m 6 -d 40 "$work"/hero-card/h*.png -o "$out/hero.webp" > /dev/null

# ---- chess and the three arcade games, from their laptop builds
make -s -C "$src/luxchess" luxchess-host
c=$work/chess; mkdir -p "$c/root/usr/share/luxmips/lang" "$c/d"
ln -s "$src/luxchess/lang" "$c/root/usr/share/luxmips/lang/luxchess"
printf 'luxchess 2\nopponent computer\nplayer w\nlevel 6\nflip 0\nrotate 0\ntheme 0\nnext-side 0\nmoves e2e4 e7e5 g1f3 b8c6 f1c4 g8f6 d2d3 f8c5 c2c3 d7d6 e1g1 e8g8\n' > "$c/d/state"
(cd "$src/luxchess" && LUXMIPS_ROOT="$c/root" LUXCHESS_STILL=1 LUXCHESS_DATA="$c/d" LUXCHESS_LANG=en \
	LUXCHESS_SF=/nonexistent LUXCHESS_KEYS="shot:$c/chess,quit" ./luxchess-host > /dev/null 2>&1)
make -s -C "$src/luxarcade" luxarcade-host
g=$work/arcade; mkdir -p "$g/data"
play() { (cd "$src/luxarcade" && LUXARCADE_DATA="$g/data" LUXARCADE_SEED=11 LUXARCADE_LANG=en LUXARCADE_KEYS="$2" \
	./luxarcade-host "$1" > /dev/null 2>&1); }
play blocks "sleep:600,left*4,up,sleep:250,left*2,up,sleep:250,up,sleep:250,right*2,up,sleep:250,right*4,up,sleep:250,ok,left*3,up,sleep:250,ok,right*3,up,sleep:250,left,up,sleep:250,right*2,ok,up,sleep:250,left*4,ok,up,sleep:900,shot:$g/blocks,quit"
play mines "sleep:300,ok,sleep:1500,left*2,shot:$g/mines,quit"
play snake "sleep:900,down,sleep:600,right,sleep:500,up,sleep:300,shot:$g/snake,quit"
for f in "$c/chess" "$g/blocks" "$g/mines" "$g/snake"; do
	magick "$f.ppm" "$work/stills/$(basename "$f").png"
done
python3 "$here/readme_tiles.py" tiles "$work/stills" "$out"
rm -rf "$work"
ls "$out"
