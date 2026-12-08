#!/bin/sh
# Reproduce an in-band size change with one receiver, three genuine Annex-B sequences.
set -eu
cd "$(dirname "$0")/.."
root=../../..
vfh="$root/clean_dev/linux_modern/vfh264"
tmp=$(mktemp -d)
trap 'rm -r -- "$tmp"' EXIT
for spec in portrait:720x1280 landscape:1280x720; do
    ffmpeg -v error -f lavfi -i "testsrc2=size=${spec#*:}:rate=20" -frames:v 10 -an \
        -c:v libx264 -threads 2 -preset ultrafast -tune zerolatency -bf 0 \
        -x264-params 'aud=1:repeat-headers=1:keyint=20:slices=2' -f h264 "$tmp/${spec%:*}.264"
done
cat "$tmp/portrait.264" "$tmp/landscape.264" "$tmp/portrait.264" > "$tmp/rotation.264"
ffprobe -v error -show_frames -show_entries frame=width,height,key_frame -of json "$tmp/rotation.264" |
    python3 -c 'import json,sys
frames=json.load(sys.stdin)["frames"]
assert [(f["width"],f["height"]) for f in frames] == [(720,1280)]*10+[(1280,720)]*10+[(720,1280)]*10
assert all(frames[i]["key_frame"] for i in (0,10,20))'
"${CC:-cc}" -O2 -pthread ${ROTATION_CFLAGS:-} -DLXRX_SIM -I. -I"$vfh" test/rotation.c -Wl,--wrap=vfh264_decode_au \
    lxscreen.c lxui.c ../luxterm/qrcodegen.c "$vfh/vfh264.c" -o "$tmp/probe"
# Hide input devices as the simulated display follows the normal open-screen path.
unshare -Urm sh -ec 'mount --make-rprivate /; mount -t tmpfs tmpfs /dev; exec "$@"' sh "$tmp/probe" "$tmp/rotation.264"
