#!/bin/sh
# Rebuild the renderer SDK libc.a and compare the complete archive.
set -eu
if [ "$#" -ne 1 ]; then echo "usage: SOFT_TC=/path/to/mipsel-linux-muslsf- $0 SOURCE-DIRECTORY" >&2; exit 2; fi
: "${SOFT_TC:?set the absolute installed musl.cc MIPS soft-float compiler prefix}"
sources=$(cd "$1" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
tar xf "$sources/upstream/musl-b76f37fd.tar.gz" -C "$work"
# A Git checkout would supply the full tag distance. The tarball uses VERSION.
printf '%s\n' 1.2.2-git-50-gb76f37fd > "$work/musl-b76f37fd/VERSION"
mkdir "$work/obj"
cd "$work/obj"
../musl-b76f37fd/configure --prefix= --host=mipsel-linux-muslsf CC="${SOFT_TC}gcc"
make -j"${JOBS:-4}" AR="${SOFT_TC}ar" RANLIB="${SOFT_TC}ranlib" lib/libc.a
printf '%s  %s\n' 1dd0f27ba993d86ca97da6cfc0d1e3109c82341a4c7480f3b525659eaad32417 lib/libc.a | sha256sum -c -
cmp lib/libc.a "$("${SOFT_TC}gcc" -print-file-name=libc.a)"
