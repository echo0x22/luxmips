#!/bin/sh
# luxchess: a fixed set of scripted sessions on the laptop, one screenshot (PPM) per step, so two
# builds can be compared pixel for pixel (a refactor must not change a single pixel).
#   tools/ui_shots.sh OUTDIR [./luxchess-host]      then: cmp each file against another OUTDIR
# Only situations that do not depend on time are shot: no computer replies, no animation midway
# (LUXCHESS_STILL fixes the breathing cursor).
# Then 4 screens in each language of UI_SHOTS_LANGS (default: 8 besides English and Russian):
# the new-game card for two players with its note, a game in check, the game menu, a result card.
# UI_SHOTS_ONLY_LANGS=1 skips the fixed sessions (tools/lang_shots.sh).
set -eu
out=$1
bin=${2:-./luxchess-host}
here=$(cd "$(dirname "$0")/.." && pwd)
rm -rf "$out"
mkdir -p "$out/root/usr/share/luxmips/lang"
ln -s "$here/lang" "$out/root/usr/share/luxmips/lang/luxchess" # the catalogs and glyph packs
run() { # name lang state-or-empty keys
	d="$out/$1.data"
	mkdir -p "$d"
	[ -n "$3" ] && printf '%b' "$3" > "$d/state"
	keys=$(printf '%s' "$4" | sed "s|shot:|shot:$out/$1-|g")
	LUXMIPS_ROOT="$out/root" LUXCHESS_STILL=1 LUXCHESS_DATA="$d" LUXCHESS_LANG=$2 LUXCHESS_KEYS="$keys" \
		LUXCHESS_SF=/nonexistent "$bin" >/dev/null 2>&1
}
hdr='luxchess 2\nopponent human\nplayer w\nlevel 4\nflip 0\nrotate 0\ntheme 0\nnext-side 0\n'
ai=$(printf '%s' "$hdr" | sed 's/opponent human/opponent computer/; s/level 4/level 6/')
for l in ${UI_SHOTS_LANGS:-de ja zh-CN ar th el ko vi}; do
	# the new-game card: level row (bars), then two players with "turn the board" and its note
	run "lang-$l-card" "$l" "" 'up,up,up,right,down,right,shot:0,quit'
	# against the computer, your move in check, a pawn up; the menu on the difficulty row
	run "lang-$l-game" "$l" "${ai}moves e2e4 d7d5 e4d5 c7c6 d5c6 b8c6 d2d4 d8a5\n" 'shot:0,menu,down,down,down,down,shot:1,quit'
	# lost to the computer: the result card
	run "lang-$l-over" "$l" "${ai}moves f2f3 e7e5 g2g4 d8h4\n" 'shot:0,quit'
done
[ -n "${UI_SHOTS_ONLY_LANGS:-}" ] && { ls "$out"/*.ppm | wc -l; exit 0; }
# first start: the new-game card, its rows, two players, the board turning, menu, themes
run first ru "" 'shot:0,up,shot:1,up,right,shot:2,up,right,shot:3,down,shot:4,right,shot:5,left,down,ok,shot:6,ok,up,up,ok,sleep:900,shot:7,menu,shot:8,down,down,down,down,down,down,right,shot:9,right,shot:10,back,shot:11,quit'
run first-en en "" 'shot:0,up,up,up,right,down,down,ok,ok,up,up,ok,sleep:900,shot:1,menu,shot:2,quit'
# picking, the preview on a target, a capture target, cancelling, a hint card state
run pick ru "${hdr}moves e2e4 d7d5 g1f3 b8c6\n" 'shot:0,up,right,shot:1,ok,shot:2,up,up,left,shot:3,back,down,ok,up,left,shot:4,back,back,shot:5,quit'
run pick-themes ru "$(printf '%s' "$hdr" | sed 's/theme 0/theme 2/')moves e2e4 d7d5 g1f3 b8c6\n" 'up,right,ok,up,up,left,shot:0,quit'
# promotion on the board turned for Black, then choosing a knight
run promo ru "$(printf '%s' "$hdr" | sed 's/rotate 0/rotate 1/')moves h2h4 g7g5 h4g5 h7h6 g5h6 f8g7 h6g7 g8f6 a2a3 e7e6\n" 'shot:0,up,up,up,up,up,right,right,ok,up,right,ok,shot:1,down,shot:2,ok,sleep:900,shot:3,quit'
# a finished game: the result card, back to the board, the new-game card from it
run over en "$(printf '%s' "$hdr" | sed 's/opponent human/opponent computer/')moves f2f3 e7e5 g2g4 d8h4\n" 'shot:0,back,shot:1,ok,shot:2,ok,shot:3,quit'
# against the computer, your move: cards, level line, menu with difficulty, take back
run vsai ru "$(printf '%s' "$hdr" | sed 's/opponent human/opponent computer/; s/level 4/level 7/')moves e2e4 c7c5 g1f3 d7d6 d2d4 c5d4 f3d4 g8f6 b1c3 a7a6\n" 'shot:0,menu,shot:1,down,down,down,down,right,shot:2,left,back,shot:3,quit'
ls "$out"/*.ppm | wc -l
