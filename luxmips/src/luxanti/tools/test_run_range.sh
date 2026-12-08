#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# luxanti-run and the catalogue's rangeNN word: the launcher must hand LUXANTI_RANGE to the engine
# for a world whose game has the word, and nothing otherwise. Runs a copy of luxanti-run with its
# two fixed paths pointed into a temporary tree and a stand-in engine that prints the variable.
# usage: tools/test_run_range.sh   (from luxmips/src/luxanti)
set -eu
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
mkdir -p "$T/data/worlds/far" "$T/data/worlds/near" "$T/data/worlds/plain" "$T/bin"
printf '#!/bin/sh\necho "range=${LUXANTI_RANGE:-none}"\n' > "$T/bin/luxanti"
chmod +x "$T/bin/luxanti"
sed -e "s|^data=.*|data=$T/data|" -e "s|/usr/local/bin/luxanti|$T/bin/luxanti|" luxanti-run > "$T/run"
printf '#key\ttype\tclass\trelease\tdelta_mb\tzip_mb\tunpacked_mb\tmapgen\tfixes\tflags\tnote\n' > "$T/catalog.tsv"
printf 'A/far\tgame\tB\t1\t-\t-\t-\t-\tcap256,range64\t-\t-\n' >> "$T/catalog.tsv"
printf 'A/near\tgame\tA\t1\t-\t-\t-\t-\tcap256\t-\t-\n' >> "$T/catalog.tsv"
printf 'A/farther\tgame\tA\t1\t-\t-\t-\t-\tnocap=x_range99.png range80\t-\t-\n' >> "$T/catalog.tsv"
printf 'gameid = far\nluxcdb_game_key = A/far\n' > "$T/data/worlds/far/world.mt"
printf 'gameid = near\nluxcdb_game_key = A/near\n' > "$T/data/worlds/near/world.mt"
printf 'gameid = minetest_lite\n' > "$T/data/worlds/plain/world.mt"
fail=0
expect() {	# name, expected, command output
	if [ "$2" = "$3" ]; then echo "PASS $1"; else echo "FAIL $1: expected '$2', got '$3'"; fail=1; fi
}
run() { env -u LUXANTI_RANGE LUXANTI_CATALOG="$T/catalog.tsv" "$@" sh "$T/run" 2>&1 | tail -n 1; }
expect "a game with range64 gets 64" "range=64" "$(run LUXANTI_WORLD=far)"
expect "a game without the word gets nothing" "range=none" "$(run LUXANTI_WORLD=near)"
expect "a world without a catalogue key gets nothing" "range=none" "$(run LUXANTI_WORLD=plain)"
expect "the caller's value wins" "range=40" "$(run LUXANTI_WORLD=far LUXANTI_RANGE=40)"
expect "no catalogue file: nothing" "range=none" "$(run LUXANTI_WORLD=far LUXANTI_CATALOG=$T/none.tsv)"
printf 'gameid = farther\nluxcdb_game_key = A/farther\n' > "$T/data/worlds/near/world.mt"
expect "space-separated words, a pattern that only contains 'range'" "range=80" "$(run LUXANTI_WORLD=near)"
exit $fail
