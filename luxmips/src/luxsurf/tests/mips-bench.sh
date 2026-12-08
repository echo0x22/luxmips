#!/bin/bash
# instructions per request of the matcher on MIPS (qemu-mipsel + qcount): build/tests/adb_test.mips,
# runs of 1 and 101 passes over tests/real.vectors' requests, the difference / (100 x requests).
# BENCH names the request list in build/tests (default bench.txt, written by run-adb-tests.sh).
set -eu
BENCH=${BENCH:-bench.txt}
HERE=$(cd "$(dirname "$0")/.." && pwd)
B=$HERE/build NS=$HERE/build/src/netsurf-all/libnspsl
C=$HERE/../../../scratchpad/third_party/dl-toolchain-muslsf/mipsel-linux-muslsf-cross/bin/mipsel-linux-muslsf-gcc
$C -O2 -march=74kc -mtune=74kc -msoft-float -static -I"$HERE/adblock" -I"$NS/include" -I"$NS/src" \
	-o "$B/tests/adb_test.mips" "$HERE/tests/adb_test.c" "$HERE/adblock/adb.c" "$NS/src/nspsl.c"
n=$(wc -l <"$B/tests/$BENCH")
for mode in full match; do
	env=(ADB_NOVERIFY=1); [ $mode = match ] && env+=(ADB_BENCH_MATCH_ONLY=1)
	a=$(env "${env[@]}" qemu-mipsel -cpu 74Kf -plugin "$B/qcount.so" "$B/tests/adb_test.mips" "$B/adblock.idx" -bench "$B/tests/$BENCH" 1 2>&1 | sed -n 's/qcount: all total //p')
	b=$(env "${env[@]}" qemu-mipsel -cpu 74Kf -plugin "$B/qcount.so" "$B/tests/adb_test.mips" "$B/adblock.idx" -bench "$B/tests/$BENCH" 101 2>&1 | sed -n 's/qcount: all total //p')
	echo "$mode: $(( (b - a) / (100 * n) )) MIPS instructions per request ($n requests)"
done
