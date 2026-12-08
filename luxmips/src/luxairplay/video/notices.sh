#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Print VIDEO-NOTICES: the licence texts of everything linked into luxairvideo and its player.
# Optional argument: the Inter OFL file. AIRPLAY_SOURCES selects the release's source archive.
set -eu
faad=${FAAD_DIR:-../../../../scratchpad/third_party/dl-faad2}/faad2
cat <<'NOTICE'
LuxMIPS Classic AirPlay Video
Receiver and vf320 player adapter: GPL-2.0-only.
The player links the LuxMIPS luxplay MP4 reader, LuxCast lxrx and vfh264.
Code from FAAD2 is copyright (c) Nero AG, www.nero.com
FAAD2 2.11.2, commit 673a22a3c7c33e96e2ff7aae7c4d2bc190dfbf92
Sources and rebuild recipe: luxmips/src/luxairplay/video/Makefile and player/build.sh.

NOTICE
if [ -n "${AIRPLAY_SOURCES:-}" ]; then
    tar -xOzf "$AIRPLAY_SOURCES/upstream/faad2-673a22a3.tar.gz" faad2/COPYING
else
    cat "$faad/COPYING"
fi
sed -n '1,/^ \*\//p' ../../luxterm/qrcodegen.c
printf '\nInter font used by the player UI\n'
inter_ofl=${1:-../../../../licenses/OFL-1.1-Inter.txt}
if [ "$#" -eq 0 ] && [ ! -f "$inter_ofl" ]; then
    inter_ofl=../../../../oss/linux/licenses/OFL-1.1-Inter.txt
fi
cat "$inter_ofl"
printf '\n'
goroot=$(go env GOROOT)
for f in "$goroot/LICENSE" /usr/share/licenses/go/LICENSE; do
    if [ -r "$f" ]; then cat "$f"; exit 0; fi
done
echo "missing Go distribution license" >&2
exit 1
