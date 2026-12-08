#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Build the VF320 kernel, its modules and the device tree from kernel/ with the shipped
# configuration. Nothing is installed or flashed; the result is a directory of artifacts.
#
#   ./build-kernel.sh --check    test the prerequisites, build nothing
#   ./build-kernel.sh            build into out/kernel-<time>/
#
# Environment: CONFIG (vf320_defconfig), DTS, OUT, JOBS, TC_BIN (the directory with
# mipsel-linux-gcc), WIFI_SRC (the RTL8733BU driver; default: a copy of ports/rtl8733bu/driver
# built under out/, WIFI=0 for none), STICKGUARD (1: the initramfs carries the stick guard,
# luxstick and the device-mapper modules; 0: plain partitions only), MUSL (the musl.cc
# mipsel-linux-muslsf-cross directory for luxstick; default: the one luxcube's make fetch
# downloads), BUSYBOX_TARBALL (busybox-1.36.1.tar.bz2 for the initramfs; downloaded when not
# given). The work is done by clean_dev/linux_modern/port-kit/build-mainline.sh.
set -eu
root=$(cd "$(dirname "$0")" && pwd)
kit=$root/clean_dev/linux_modern/port-kit
KSRC=${KSRC:-$root/kernel}
CONFIG=${CONFIG:-vf320_defconfig}
TC_BIN=${TC_BIN:-$root/clean_dev/linux_modern/toolchain-7x/bin}
DTS=${DTS:-$KSRC/arch/mips/boot/dts/hichip/vf320.dts}
OUT=${OUT:-$root/out/kernel-$(date +%Y%m%d-%H%M%S)}
WIFI=${WIFI:-1}
STICKGUARD=${STICKGUARD:-1}
MUSL=${MUSL:-$root/scratchpad/third_party/dl-toolchain-muslsf/mipsel-linux-muslsf-cross}
spec=$kit/initramfs/initramfs.spec
stick=$kit/initramfs/stick
die() { echo "build-kernel: $*" >&2; exit 1; }
relpath() { python3 -c 'import os, sys; print(os.path.relpath(sys.argv[1], sys.argv[2]))' "$1" "$2"; }

[ -x "$TC_BIN/mipsel-linux-gcc" ] || die "no cross compiler at $TC_BIN/mipsel-linux-gcc.
  Unpack the Bootlin toolchain mips32el--glibc--stable-2025.08-1 (https://toolchains.bootlin.com)
  and link it as clean_dev/linux_modern/toolchain-7x, or set TC_BIN."
if [ ! -x "$kit/initramfs/busybox" ]; then
    # The kernel embeds a small initramfs that mounts the USB stick. Its static BusyBox 1.36.1
    # is built from the upstream tarball and the committed configuration (build-busybox.sh).
    [ "${1:-}" != "--check" ] || die "no initramfs BusyBox at $kit/initramfs/busybox.
  ./build-kernel.sh builds it with $kit/initramfs/build-busybox.sh,
  which needs the tarball (downloaded unless BUSYBOX_TARBALL is set) and TC_BIN."
    TC_BIN="$TC_BIN" sh "$kit/initramfs/build-busybox.sh" || die "building the initramfs BusyBox failed"
fi
[ -f "$KSRC/arch/mips/configs/$CONFIG" ] || die "no such configuration: arch/mips/configs/$CONFIG"
if [ "$STICKGUARD" = 1 ] && [ ! -x "$MUSL/bin/mipsel-linux-muslsf-gcc" ]; then
    die "no musl compiler at $MUSL/bin for the stick guard (luxstick).
  Run make fetch in luxmips/src/luxcube or set MUSL; STICKGUARD=0 builds without the guard."
fi
[ "$WIFI" = 0 ] || [ -n "${WIFI_SRC:-}" ] || [ -f "$root/ports/rtl8733bu/driver/Makefile" ] ||
    die "no Wi-Fi driver at ports/rtl8733bu/driver (WIFI=0 builds without it)"

export PATH="$TC_BIN:$PATH" ARCH=mips CROSS_COMPILE="${CROSS_COMPILE:-mipsel-linux-}"
# the name in the kernel's version banner instead of this machine's user and host name
export KBUILD_BUILD_USER="${KBUILD_BUILD_USER:-luxmips}" KBUILD_BUILD_HOST="${KBUILD_BUILD_HOST:-build}"
if [ ! -f "$KSRC/.config" ]; then
    if [ "${1:-}" = "--check" ]; then
        echo "preflight OK: compiler and BusyBox found; $KSRC/.config will be made from $CONFIG"
        exit 0
    fi
    make -C "$KSRC" "$CONFIG"
fi

# build-mainline.sh copies the fixed fields of a uImage header from an existing image:
# Linux, MIPS, kernel, gzip, load address 0x80000000. Here is such a header and nothing else.
mkdir -p "$root/out"
TEMPLATE=${TEMPLATE:-$root/out/uimage-header.template}
[ -f "$TEMPLATE" ] || python3 -c "import struct, sys
sys.stdout.buffer.write(struct.pack('>7I4B32s', 0x27051956, 0, 0, 0, 0x80000000, 0x80000000, 0, 5, 5, 2, 1, b'Linux'))" > "$TEMPLATE"

# The initramfs without the stick guard: the list minus luxstick and the device-mapper modules.
noguard=$root/out/initramfs-noguard.spec
sed -e '/\/stick\//d' -e '/^dir *\/lib\/modules /d' "$spec" > "$noguard"
if [ "$STICKGUARD" = 1 ]; then
    INITRAMFS_SPEC=$spec
    if [ "${1:-}" != "--check" ]; then
        # luxstick (static, musl) and dm-mod, dm-multipath, dm-round-robin of this very kernel go
        # into initramfs/stick/. The modules exist only after a build, so the kernel is built once
        # with the list without them, then build-mainline.sh builds the initramfs again and links.
        mkdir -p "$stick"
        make -C "$root/luxmips/src/luxstick" MUSL="$MUSL" luxstick
        install -m755 "$root/luxmips/src/luxstick/luxstick" "$stick/luxstick"
        "$KSRC/scripts/config" --file "$KSRC/.config" --set-str INITRAMFS_SOURCE "$(relpath "$noguard" "$KSRC")"
        make -C "$KSRC" olddefconfig
        make -C "$KSRC" -j"${JOBS:-$(nproc)}" vmlinux modules
        for m in dm-mod dm-multipath dm-round-robin; do
            install -m644 "$KSRC/drivers/md/$m.ko" "$stick/$m.ko"
        done
        "$KSRC/scripts/config" --file "$KSRC/.config" --set-str INITRAMFS_SOURCE "$(relpath "$spec" "$KSRC")"
        make -C "$KSRC" olddefconfig
    fi
else
    INITRAMFS_SPEC=$noguard
fi
# The Wi-Fi driver builds in a copy, so that ports/rtl8733bu/driver stays a source tree.
if [ "$WIFI" != 0 ] && [ -z "${WIFI_SRC:-}" ]; then
    WIFI_SRC=$root/out/rtl8733bu-build
    if [ "${1:-}" != "--check" ]; then
        rm -rf "$WIFI_SRC"
        cp -R "$root/ports/rtl8733bu/driver" "$WIFI_SRC"
    else
        WIFI_SRC=$root/ports/rtl8733bu/driver
    fi
fi
[ "$WIFI" != 0 ] || WIFI_SRC=

export KSRC TC_BIN DTS OUT TEMPLATE INITRAMFS_SPEC WIFI_SRC
exec "$kit/build-mainline.sh" "$@"
