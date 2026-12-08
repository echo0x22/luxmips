#!/bin/bash
# tools/qemu-keys.sh URL OUTPREFIX CMD...  drive the MIPS browser under qemu through its control
# FIFO, as the remote would: CMD is "key down", "key ok", "wait 3", "shot NAME" (OUTPREFIX-NAME.png),
# "open URL", "text abc"... The browser starts, loads URL, then the commands run in order.
set -u
HERE=$(cd "$(dirname "$0")/.." && pwd)
LIB=$HERE/dist/usr/local/lib/luxsurf
url=$1 out=$2; shift 2
tmp=$(mktemp -d -p "$HERE/build")
mkfifo "$tmp/ctl"
LUXSURF_HOME=$LIB LUXSURF_FB=mem LUXSURF_NOINPUT=1 LUXSURF_CTL=$tmp/ctl LUXSURF_SITES=$tmp/sites \
	LUXSURF_ADB=$LIB/adblock.idx qemu-mipsel -cpu 74Kf -L "$HERE/dist" "$LIB/nsfb" -f vf320 -w 1280 -h 720 "$url" \
	>"$out.log" 2>&1 &
pid=$!
for i in $(seq 1 120); do grep -q "luxsurf: done" "$out.log" && break; sleep 0.5; done
exec 3>"$tmp/ctl"
for c in "$@"; do
	case $c in
	wait\ *) sleep "${c#wait }" ;;
	shot\ *) echo "shot $tmp/${c#shot }.ppm" >&3; sleep 1.5; magick "$tmp/${c#shot }.ppm" "$out-${c#shot }.png" ;;
	*) echo "$c" >&3; sleep 0.7 ;;
	esac
done
echo quit >&3
exec 3>&-
wait $pid
rm -rf "$tmp"
