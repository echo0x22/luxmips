#!/bin/bash
# Ad blocker tests on the laptop: the unit list (one feature per rule, uBO/ABP semantics) and the
# real pinned lists (known ad/tracker requests blocked, ordinary ones not), plus a speed number.
# Usage: tests/run-adb-tests.sh   (after ./build.sh adblock; uses build/adblock.idx)
set -euo pipefail
HERE=$(cd "$(dirname "$0")/.." && pwd)
B=$HERE/build
NS=$B/src/netsurf-all/libnspsl
mkdir -p "$B/tests"
gcc -O2 -Wall -Wextra -I"$HERE/adblock" -I"$NS/include" -I"$NS/src" -o "$B/tests/adb_test" \
	"$HERE/tests/adb_test.c" "$HERE/adblock/adb.c" "$NS/src/nspsl.c"
python3 -I "$HERE/adblock/compile.py" -o "$B/tests/unit.idx" --report "$B/tests/unit-report.json" \
	"$HERE/tests/unit.txt" >/dev/null
echo "== unit list"
"$B/tests/adb_test" "$B/tests/unit.idx" "$HERE/tests/unit.vectors"
echo "== real lists"
"$B/tests/adb_test" "$B/adblock.idx" "$HERE/tests/real.vectors"
echo "== speed (laptop, x86-64)"
grep -v '^#\|^css\|^nocss' "$HERE/tests/real.vectors" | awk '{print $2, $3, $4}' >"$B/tests/bench.txt"
"$B/tests/adb_test" "$B/adblock.idx" -bench "$B/tests/bench.txt" 2000
