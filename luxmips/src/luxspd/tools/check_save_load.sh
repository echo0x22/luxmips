#!/bin/sh
# check_save_load.sh BINARY DIR: SPD's saves made by playing, closed the way LuxMenu closes an app
# (SIGTERM, SIGKILL 2 s later: luxmenu apps.c), then continued again through SPD's own loader.
#   round 1: new game, floor 1, stairs down, floor 2, close
#   round 2: load the game (bench `load 1`: SPD's restore of the game and its level), fight, stairs
#            down, fight, close
#   round 3: load again, fight, close
# After every close each data file must pass gzip -t and parse as JSON (Python, not SPD), the game
# must have left by itself inside the 2 s, and a load must reach the dungeon with no error logged.
# (fight, not walk: the bench heals the hero there; a hero who dies ends the game, and SPD then
# marks the slot empty by writing a 1-byte game.dat)
# DIR is wiped. Fails (exit 1) at the first problem; `make check-save-load` runs it. RUN= runs the
# binary through something, e.g. RUN="qemu-mipsel -cpu 24KEc" for the projector's build.
set -u
RUN=${RUN:-}
bin=$(realpath "$1") dir=$(realpath -m "$2")
here=$(cd "$(dirname "$0")/.." && pwd)
rm -rf "$dir" && mkdir -p "$dir" && cd "$dir" || exit 1
ln -s "$here/build/assets" assets
fail() { echo "check-save-load: FAILED: $*"; exit 1; }

cat > new.lsb <<'EOF'
wait 2s
newgame WARRIOR
continue
mark start
fight 6s
descend
continue
fight 6s
mark ready
wait 900s
EOF
cat > again.lsb <<'EOF'
wait 2s
load 1
continue
mark start
fight 6s
descend
continue
fight 6s
mark ready
wait 900s
EOF
cat > last.lsb <<'EOF'
wait 2s
load 1
continue
mark start
fight 4s
mark ready
wait 900s
EOF

# one round: play SCRIPT until "FRAMES ready", then SIGTERM, SIGKILL after 2 s
round() {
	name=$1 script=$2
	: > "$name.log"
	# LUXSPD_SHOTS: the stand-in display (the projector's build would take the laptop's framebuffer)
	LUXSPD_BENCH="$dir/$script" LUXSPD_DATA="$dir/data" LUXSPD_SHOTS="$dir" $RUN "$bin" > "$name.log" 2>&1 &
	pid=$!
	t=0
	until grep -q 'FRAMES ready' "$name.log"; do
		grep -q 'BENCH load .* FAILED' "$name.log" && { kill -KILL $pid 2>/dev/null; fail "$name: $(grep -m1 -E 'ERROR|BENCH load' "$name.log")"; }
		kill -0 $pid 2>/dev/null || fail "$name: the game ended early (see $dir/$name.log)"
		t=$((t + 1)); [ $t -gt 1800 ] && { kill -KILL $pid; fail "$name: not in the dungeon after 180 s (see $dir/$name.log)"; }
		sleep 0.1
	done
	kill -TERM $pid
	t=0
	while kill -0 $pid 2>/dev/null && [ $t -lt 20 ]; do sleep 0.1; t=$((t + 1)); done
	if kill -0 $pid 2>/dev/null; then
		kill -KILL $pid
		fail "$name: still saving 2 s after SIGTERM: LuxMenu would have killed it"
	fi
	wait $pid
	grep -q 'luxspd: leaving (saving)' "$name.log" || fail "$name: no exit save"
	if grep -E '\[GAME\] ERROR|Exception' "$name.log" > "$name.errors"; then
		fail "$name: $(head -1 "$name.errors")"
	fi
	python3 -I - "$dir/data" <<'EOF' || fail "$name: a save file is broken"
import gzip, json, os, sys
bad = 0
for root, _, files in os.walk(sys.argv[1]):
    for f in sorted(files):
        p = os.path.join(root, f)
        b = open(p, "rb").read()
        try:
            data = gzip.decompress(b) if b[:2] == b"\x1f\x8b" else b
            if f.endswith(".dat"):
                json.loads(data.decode("utf-8"))
        except Exception as e:
            print("  %s: %d bytes: %s" % (p, len(b), e))
            bad += 1
sys.exit(1 if bad else 0)
EOF
	[ -f data/game1/game.dat ] || fail "$name: no game.dat"
	echo "check-save-load: $name: closed in $((t * 100)) ms or less, $(ls data/game1 | tr '\n' ' ')- all files pass gzip -t and JSON"
}

round 1-new new.lsb
round 2-load again.lsb
grep -m1 'BENCH load' 2-load.log | sed 's/^luxspd: /check-save-load: 2-load: /'
grep -q 'BENCH descend from depth 2' 2-load.log || fail "2-load: did not continue on floor 2"
round 3-load last.lsb
grep -m1 'BENCH load' 3-load.log | sed 's/^luxspd: /check-save-load: 3-load: /'
grep -q 'BENCH load 1 ok: depth 3' 3-load.log || fail "3-load: not continued on floor 3"
echo "check-save-load: saved, closed like the menu and continued 3 times"
