#!/bin/sh
# Local MP4 source for LuxCast's shared video and audio receiver.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
top=$(CDPATH= cd -- "$here/../../.." && pwd)
out=${1:-"$top/scratchpad/luxplay-rx-build"}
mkdir -p "$out"
out=$(CDPATH= cd -- "$out" && pwd)
tc=${CROSS_COMPILE:-"$top/clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-"}
faad=${FAAD_DIR:-"$top/scratchpad/third_party/dl-faad2"}
cast="$here/../luxcast"
vfh="$top/clean_dev/linux_modern/vfh264"
. "$here/faad-dependency.sh"
set -- -DHAVE_AAC -O2 -I"$vfh" -I"$top/clean_dev/linux_modern/vfrt" \
    -I"$faad/faad2/include" "$cast/lxrx.c" "$cast/lxscreen.c" "$cast/lxui.c" \
    "$here/../luxterm/qrcodegen.c" "$vfh/vfh264.c"
"${tc}gcc" -march=74kc -static -DLUXPLAY_LXRX "$here/luxplay.c" "$@" "$faad_archive" -lpthread -o "$out/luxplay-rx"
"${tc}strip" "$out/luxplay-rx"
if [ "${HOST_TEST:-0}" = 1 ]; then
    cc -DLXRX_SIM -DLUXPLAY_LXRX "$here/luxplay.c" "$@" -lfaad -lpthread -o "$out/luxplay-rx-sim"
    cc -DLXRX_SIM "$here/test_player_rx.c" "$@" -lfaad -lpthread -o "$out/test_player_rx"
fi
