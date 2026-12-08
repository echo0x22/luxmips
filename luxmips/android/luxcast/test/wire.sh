#!/bin/sh
# Desktop-only Java <-> existing C luxcastd. Isolated loopback, no Android capture or LAN traffic.
set -eu
here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
if test "${1:-}" != --loopback; then
    exec unshare -Urn "$0" --loopback
fi
ip link set lo up
sim=$here/../../../src/luxcast/build/host/luxcastd-sim
test -x "$sim" || { echo "Build luxmips/src/luxcast/build/host/luxcastd-sim first" >&2; exit 2; }
work=$(mktemp -d)
cleanup() {
    if test -n "${pid:-}"; then kill "$pid" 2>/dev/null || :; wait "$pid" 2>/dev/null || :; fi
    rm -rf "$work"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
mkdir -p "$work/run" "$work/var/lib/luxmips" "$work/classes"
printf 'name=Phone sender test\npairing=always\nlatency_ms=90\n' >"$work/luxcast.conf"
javac --release 11 -d "$work/classes" "$here/../src/org/luxmips/cast/Lxc2Client.java" "$here/../src/org/luxmips/cast/Lxc2Discovery.java" "$here/WireTest.java" "$here/DiscoveryTest.java"
java -cp "$work/classes" org.luxmips.cast.DiscoveryTest
ffmpeg -nostdin -v error -f lavfi -i 'color=navy:s=1280x720:r=30' -frames:v 1 -threads 1 \
    -c:v libx264 -tune zerolatency -pix_fmt yuv420p -f h264 "$work/frame.h264"
LUXCAST_ROOT=$work "$sim" -f -c "$work/luxcast.conf" > "$work/daemon.log" 2>&1 &
pid=$!
for _ in $(seq 1 40); do test ! -f "$work/run/luxcast.state" || break; sleep .05; done
timeout 35 java -cp "$work/classes" org.luxmips.cast.WireTest "$work/run/luxcast.state" "$work/frame.h264"
