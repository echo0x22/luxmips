#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Run from the extracted corresponding-source package with both cross compilers installed.
set -eu
[ "$#" = 1 ] || { echo "usage: $0 NEW-OUTPUT-DIRECTORY" >&2; exit 2; }
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
project=$(CDPATH= cd -- "$here/../../.." && pwd)
AIRPLAY_SOURCES=$(CDPATH= cd -- "$project/../upstream" && pwd)
: "${TC:?set TC to the absolute Bootlin mipsel GCC prefix}"
: "${SOFT_TC:?set SOFT_TC to the absolute soft-float musl GCC prefix}"
python3 "$here/release-sources/prepare.py" verify "$AIRPLAY_SOURCES"
out=$(realpath -m -- "$1")
case "$out/" in "$project/"*) echo "Choose a build directory outside the delivered project" >&2; exit 2;; esac
mkdir "$out"
# Use a fresh project copy. Keep the delivered sources available for subsequent builds.
cp -R "$project" "$out/project"
app="$out/project/luxmips/src/luxairplay"
mkdir -p "$app/build/deb" "$app/mirroring/build/download" "$out/project/scratchpad/third_party/dl-luxav"
cp "$AIRPLAY_SOURCES"/inputs/deb/*.deb "$app/build/deb/"
cp "$AIRPLAY_SOURCES"/inputs/deb/libssl-dev_*.deb "$app/mirroring/build/download/"
cp "$AIRPLAY_SOURCES/upstream/ffmpeg-8.1.3.tar.xz" "$out/project/scratchpad/third_party/dl-luxav/"
GOTOOLCHAIN=local
MIRROR_CACHE="$AIRPLAY_SOURCES/upstream"
export AIRPLAY_SOURCES GOTOOLCHAIN MIRROR_CACHE
make -C "$app" install DESTDIR="$out/rootfs"
