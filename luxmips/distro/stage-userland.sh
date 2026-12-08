#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# stage-userland.sh — install the built userland into one directory, for build-rootfs.sh's STAGE.
#
#   luxmips/distro/stage-userland.sh DESTDIR
#
# Run after building the programs (README "Building", steps 4-5, and each program's README; the
# list is in check() below). Programs with `make install` are installed with it, the others by
# the table in their README. A program that is not built is reported and left out; nothing is
# built here, apart from the generated splash, the boot chime and the two small tools without a
# Makefile (luxfb, the memory probes). Exit status 1 when anything was missing.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd -P)"
D="$(mkdir -p "${1:?usage: stage-userland.sh DESTDIR}" && cd "$1" && pwd)"
S="$REPO/luxmips/src"
L="$REPO/clean_dev/linux_modern"
TC="$L/toolchain-7x/bin/mipsel-linux-"
missing=0
MAKE=/usr/bin/make

have() { for f in "$@"; do [ -e "$f" ] || { echo "  not built: ${f#"$REPO"/}"; missing=1; return 1; }; done; }
inst() { install -D -m "$1" "$2" "$D$3"; }		# mode file /path
langs() { install -d "$D/usr/share/luxmips/lang/$2"; install -m644 "$1"/*.lang "$D/usr/share/luxmips/lang/$2/"; }

echo "== programs with make install"
for p in luxaud luxcopy luximg luxdlna luxarcade luxcast luxpad luxchess luxmiracast luxplay luxvol luxmdns luxanim; do
	if $MAKE -s -C "$S/$p" install DESTDIR="$D" >/dev/null; then
		echo "  $p"
	else
		echo "  failed: $p"; missing=1
	fi
done
$MAKE -s -C "$S/luxairplay" install DESTDIR="$D" >/dev/null && echo "  luxairplay" || { echo "  failed: luxairplay"; missing=1; }
$MAKE -s -C "$L/vfrt" install DESTDIR="$D" >/dev/null && echo "  vfrt" || { echo "  failed: vfrt"; missing=1; }
langs "$S/luxcdb/lang" luxcdb
langs "$S/luxremote/lang" luxremote

echo "== programs installed by their README's table"
M="$S/luxmenu"
if have "$M/luxmenud" "$M/luxmenu.dat"; then
	inst 755 "$M/luxmenud" /usr/local/bin/luxmenud
	inst 755 "$M/install/luxmenu" /usr/local/bin/luxmenu
	inst 644 "$M/luxmenu.dat" /usr/share/luxmips/luxmenu.dat
	inst 755 "$M/install/57-luxmenu.sh" /etc/lux.d/57-luxmenu.sh
	for a in "$M"/apps/*.app; do inst 644 "$a" "/usr/share/luxmips/apps/${a##*/}"; done
	install -m644 "$M"/lang/*.lang "$M"/lang/*.lxf "$D/usr/share/luxmips/lang/"
	for w in "$M"/sounds/*.wav; do inst 644 "$w" "/usr/share/luxmips/sounds/${w##*/}"; done
	[ ! -f "$M/egg.wav" ] || inst 644 "$M/egg.wav" /usr/share/luxmips/egg.wav
fi
T="$S/luxterm"
if have "$T/luxterm" "$T/luxtermd" "$T/luxterm-relay" "$T/luxterm.dat"; then
	for b in luxterm luxtermd luxterm-relay; do inst 755 "$T/$b" "/usr/local/bin/$b"; done
	inst 644 "$T/luxterm.dat" /usr/share/luxterm/luxterm.dat
	inst 644 "$T/install/login.sh" /usr/share/luxterm/login.sh
	inst 755 "$T/install/58-luxterm.sh" /etc/lux.d/58-luxterm.sh
	inst 644 "$T/install/terminal.app" /usr/share/luxmips/apps/terminal.app
	langs "$T/lang" luxterm
fi
R="$S/luxremote"
if have "$R/luxremote"; then
	inst 755 "$R/luxremote" /usr/local/bin/luxremote
	inst 755 "$R/install/59-luxremote.sh" /etc/lux.d/59-luxremote.sh
fi
H="$S/luxhdmi"
if have "$H/luxhdmi"; then
	inst 755 "$H/luxhdmi" /usr/local/bin/luxhdmi
	inst 755 "$HERE/profile/etc/lux.d/52-hdmi.sh" /etc/lux.d/52-hdmi.sh
fi
for b in luxmtp/luxmtp luxstick/luxstick luxpower/luxpower luxdoom/luxdoom luxretro/luxretro; do
	! have "$S/$b" || inst 755 "$S/$b" "/usr/local/bin/${b##*/}"
done
if have "$S/luxretro/build/cores/gpsp_libretro.so" "$S/luxretro/build/runtime/ld-musl-mipsel-sf.so.1"; then
	for c in "$S"/luxretro/build/cores/*.so; do inst 755 "$c" "/usr/lib/luxretro/cores/${c##*/}"; done
	for r in "$S"/luxretro/build/runtime/*; do inst 755 "$r" "/usr/lib/luxretro/${r##*/}"; done
fi
A="$L/audio-port/build/mips-release/vf-play"
! have "$A" || inst 755 "$A" /usr/local/bin/vf-play
for g in luxcube luxanti luxspd luxsurf; do
	if have "$S/$g/dist/usr"; then cp -a "$S/$g/dist/usr" "$D/"; echo "  $g (dist/)"; fi
done
rm -f "$D/usr/local/lib/luxsurf/SHA256SUMS" 2>/dev/null || true

echo "== small tools and generated files"
"${TC}gcc" -O2 -march=74kc -static -s -o "$D/usr/local/bin/luxfb" "$REPO/luxmips/tools/luxfb.c"
for t in membw memlat lux-memprobe; do
	"${TC}gcc" -O2 -march=74kc -static -s -o "$D/usr/local/bin/$t" "$S/$t.c"
done
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
python3 "$REPO/luxmips/tools/gen-splash.py" --raw "$W/splash.bgra" --preview "$W/splash.png" >/dev/null
gzip -9n < "$W/splash.bgra" > "$W/splash.bgra.gz"
inst 644 "$W/splash.bgra.gz" /usr/share/luxmips/splash.bgra.gz
(cd "$W" && python3 "$HERE/splash/make_intro.py" >/dev/null)
python3 - "$W/intro.wav" "$W/intro-boot.wav" <<'EOF'
import sys, wave, array
src = wave.open(sys.argv[1]); p = src.getparams(); a = array.array("h", src.readframes(p.nframes))
a = array.array("h", (int(v * 0.501187) for v in a))			# -6 dB
out = wave.open(sys.argv[2], "wb"); out.setparams(p); out.writeframes(a.tobytes()); out.close()
EOF
inst 644 "$W/intro-boot.wav" /usr/share/luxmips/intro-boot.wav

echo "== licences of the fonts drawn into the assets (FONTS.md)"
install -d "$D/usr/share/doc/luxmips/licenses"
cp -a "$REPO/licenses/." "$D/usr/share/doc/luxmips/licenses/" 2>/dev/null || true
[ "$missing" = 0 ] || { echo "stage-userland: some programs were not built (above)"; exit 1; }
echo "staged into $D"
