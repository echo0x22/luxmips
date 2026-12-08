#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Build the BusyBox of the kernel's initramfs from the upstream release, unpatched:
# busybox-1.36.1.tar.bz2 (SHA-256 in busybox-1.36.1.sha256), the configuration
# busybox-1.36.1.config next to this script and the Bootlin mips32el--glibc--stable-2025.08-1
# compiler, linked statically against its glibc. The result is installed as ./busybox, which
# initramfs.spec packs into the kernel image.
#
#   ./build-busybox.sh            build, then install ./busybox
#   ./build-busybox.sh --check    build in a temporary directory and compare with ./busybox
#
# Environment:
#   TC_BIN           directory with mipsel-linux-gcc (default: clean_dev/linux_modern/toolchain-7x/bin)
#   BUSYBOX_TARBALL  the upstream tarball. Without it the script takes ./busybox-1.36.1.tar.bz2,
#                    then the copy of the root filesystem recipe (luxmips/distro/build/), and
#                    otherwise downloads it from busybox.net. The checksum is always verified.
#   BUSYBOX_OUT      where to install (default: ./busybox)
#   JOBS             parallel jobs (default: nproc)
#
# The build is reproducible: the same tarball, configuration and compiler give the same bytes in
# any build directory, time zone or locale. BUSYBOX_EPOCH fixes the date in the version banner
# ("BusyBox v1.36.1 (2026-11-28 00:00:00 UTC)") and is part of the recipe, not of the host.
set -eu
VERSION=1.36.1
BUSYBOX_EPOCH=1795824000
URL=https://busybox.net/downloads/busybox-$VERSION.tar.bz2

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
top=$(CDPATH= cd -- "$here/../../../.." && pwd)
config=$here/busybox-$VERSION.config
sums=$here/busybox-$VERSION.sha256
out=${BUSYBOX_OUT:-$here/busybox}
TC_BIN=${TC_BIN:-$top/clean_dev/linux_modern/toolchain-7x/bin}
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 2)}
die() { echo "build-busybox: $*" >&2; exit 1; }

check=0
case "${1:-}" in
    --check) check=1 ;;
    '') ;;
    *) die "usage: $0 [--check]" ;;
esac
[ -x "$TC_BIN/mipsel-linux-gcc" ] || die "no cross compiler at $TC_BIN/mipsel-linux-gcc (set TC_BIN)"
[ -f "$config" ] && [ -f "$sums" ] || die "missing $config or $sums"

tmp=$(mktemp -d "${TMPDIR:-/tmp}/busybox-build.XXXXXX")
trap 'rm -rf "$tmp"' EXIT INT TERM
case $tmp in *[[:space:]]*) die "BusyBox cannot be built below a path with spaces ($tmp); set TMPDIR" ;; esac

tarball=${BUSYBOX_TARBALL:-}
if [ -z "$tarball" ]; then
    for candidate in "$here/busybox-$VERSION.tar.bz2" "$top/luxmips/distro/build/busybox-$VERSION.tar.bz2"; do
        [ -f "$candidate" ] && { tarball=$candidate; break; }
    done
fi
if [ -z "$tarball" ]; then
    tarball=$tmp/busybox-$VERSION.tar.bz2
    echo "build-busybox: downloading $URL"
    if command -v curl >/dev/null; then curl -fLsS --retry 2 -o "$tarball" "$URL"
    else wget -q -O "$tarball" "$URL"; fi
fi
want=$(awk -v f="busybox-$VERSION.tar.bz2" '$2 == f { print $1 }' "$sums")
got=$(sha256sum "$tarball" | awk '{ print $1 }')
[ -n "$want" ] && [ "$want" = "$got" ] || die "checksum mismatch for $tarball: $got, expected $want"

tar -xjf "$tarball" -C "$tmp" --no-same-owner
src=$tmp/busybox-$VERSION
[ -f "$src/Makefile" ] || die "unexpected tarball layout"
cp "$config" "$src/.config"

# Nothing from the caller's kernel build may leak in (rebuild.sh exports ARCH, CROSS_COMPILE,
# SOURCE_DATE_EPOCH and KBUILD_* for the kernel). The compiler prefix is in the configuration.
bbmake() {
    env -u ARCH -u CROSS_COMPILE -u CFLAGS -u CPPFLAGS -u LDFLAGS -u LDLIBS -u EXTRA_CFLAGS \
        -u MAKEFLAGS -u MFLAGS -u MAKELEVEL -u KCONFIG_NOTIMESTAMP -u KBUILD_OUTPUT -u O \
        PATH="$TC_BIN:$PATH" LC_ALL=C TZ=UTC SOURCE_DATE_EPOCH=$BUSYBOX_EPOCH \
        make -C "$src" "$@"
}
yes '' | bbmake oldconfig >"$tmp/config.log" 2>&1 || { cat "$tmp/config.log" >&2; die "oldconfig failed"; }
# The committed file must be complete: oldconfig may not add or change a single option.
settings() { grep -E '^(CONFIG_|# CONFIG_.* is not set)' "$1"; }
settings "$config" > "$tmp/want.cfg"
settings "$src/.config" > "$tmp/got.cfg"
cmp -s "$tmp/want.cfg" "$tmp/got.cfg" || {
    diff "$tmp/want.cfg" "$tmp/got.cfg" >&2 || :
    die "busybox-$VERSION.config is not a complete $VERSION configuration"
}
bbmake -j"$JOBS" busybox >"$tmp/build.log" 2>&1 || { tail -40 "$tmp/build.log" >&2; die "build failed"; }

bin=$src/busybox
head -c 20 "$bin" | od -An -tx1 | tr -d ' \n' | grep -q '^7f454c46010101' || die "not an ELF32 LSB file"
"$TC_BIN/mipsel-linux-readelf" -h "$bin" | grep -q 'Machine:.*MIPS' || die "not a MIPS executable"
! "$TC_BIN/mipsel-linux-readelf" -l "$bin" | grep -q INTERP || die "not statically linked"
sha=$(sha256sum "$bin" | awk '{ print $1 }')
size=$(wc -c < "$bin")

if [ "$check" = 1 ]; then
    [ -f "$out" ] || die "nothing to compare: $out"
    if cmp -s "$bin" "$out"; then
        echo "build-busybox: $out is reproducible ($size bytes, sha256 $sha)"
        exit 0
    fi
    die "$out differs from the rebuild ($sha)"
fi
install -m 0755 "$bin" "$out.new"
touch -d "@$BUSYBOX_EPOCH" "$out.new"
mv -f "$out.new" "$out"
echo "build-busybox: installed $out ($size bytes, sha256 $sha)"
