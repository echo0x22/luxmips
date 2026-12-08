#!/bin/sh
# Build private controls into the existing luxplay file loop in the output tree.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
top=$(CDPATH= cd -- "$here/../../../../.." && pwd)
out=$1
mkdir -p "$out"
out=$(CDPATH= cd -- "$out" && pwd)
play="$top/luxmips/src/luxplay"
cast="$top/luxmips/src/luxcast"
vfh="$top/clean_dev/linux_modern/vfh264"
cc=cc
set -- -I"$play" -I"$here" -I"${2:-$cast}" -I"$vfh" -I"$top/clean_dev/linux_modern/vfrt" -DHAVE_AAC -DLUXPLAY_LXRX -O2 \
 "$out/luxplay.c" "$cast/lxrx.c" "$cast/lxscreen.c" "$cast/lxui.c" "$play/../luxterm/qrcodegen.c" "$vfh/vfh264.c"
case "${AIRVIDEO_BUILD:-target}" in
 host) set -- "$@" -DLXRX_SIM -lfaad ;;
 target|mips-sim)
  tc=${CROSS_COMPILE:-"$top/clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-"}
  cc="${tc}gcc"
  faad=${FAAD_DIR:-"$top/scratchpad/third_party/dl-faad2"}
  if [ -n "${AIRPLAY_SOURCES:-}" ]; then FAAD_SOURCE_ARCHIVE="$AIRPLAY_SOURCES/upstream/faad2-673a22a3.tar.gz"; fi
  . "$play/faad-dependency.sh"
  set -- "$@" -I"$faad_source/include" "$faad_archive" -march=74kc -static -s
  if [ "${AIRVIDEO_BUILD:-target}" = mips-sim ]; then set -- "$@" -DLXRX_SIM; fi ;;
 *) exit 2 ;;
esac
if [ "${AIRVIDEO_BUILD:-target}" != target ]; then
	set -- "$@" "$here/../tests/capture.c" -Wl,--wrap=lxrx_video_frame
fi
cp "$play/luxplay.c" "$out/luxplay.c"
patch --batch --fuzz=0 -o "$out/player_rx.h" "$play/player_rx.h" "$here/airplay-controls.patch"
set -- "$cc" "$@" -lpthread -o "$out/luxairvideo-player"
if [ "${AIRVIDEO_BUILD:-target}" = target ] && [ -n "${LUX_RELINK_DIR:-}" ]; then
    set -- python3 "$here/../../relink/capture.py" luxairvideo-player -- "$@"
fi
"$@"
