#!/usr/bin/env bash
# build-rootfs.sh — assemble the LuxMIPS 0.1 rootfs from:
#   * our busybox + dropbear builds (build/; built here from the pinned upstream tarballs and the
#     configurations in third-party/ when they are not there yet)
#   * our authored profile (profile/)
#   * the prism client (luxmips/prism/device)
#   * donor binaries from a Debian 11 (bullseye) mipsel root (bash, wpa_supplicant) —
#     to be replaced by prism-built packages later
#   * the kernel's modules from a ./build-kernel.sh bundle, plus the out-of-tree modules that are
#     built (README "Building", step 3)
#   * optionally, the userland: every directory in STAGE is copied over the image (the DESTDIR of
#     each program's `make install`)
#
#   KBUNDLE=out/kernel-<time> [DONOR=dir] [WIFI_KO=8733bu.ko] [STAGE="dir ..."] luxmips/distro/build-rootfs.sh
#
# DONOR defaults to scratchpad/debian-mipsel; make one with
#   sudo debootstrap --arch=mipsel --variant=minbase --include=bash,wpasupplicant bullseye DIR http://archive.debian.org/debian
# Output: public rootfs/ + tarball here. With VF320_PRIVATE_IMAGE=1, both go to the private VF320 config directory.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd -P)"
DONOR="${DONOR:-$REPO/scratchpad/debian-mipsel}"
TC="$REPO/clean_dev/linux_modern/toolchain-7x/bin"
KBUNDLE="${KBUNDLE:?set KBUNDLE to the output directory of ./build-kernel.sh (out/kernel-<time>)}"
KVER="$(ls "$KBUNDLE/rootfs/lib/modules")"
[ -n "$KVER" ] && [ -d "$KBUNDLE/rootfs/lib/modules/$KVER/kernel" ] || { echo "no modules in $KBUNDLE/rootfs/lib/modules" >&2; exit 1; }
[ -x "$DONOR/bin/bash" ] && [ -x "$DONOR/sbin/wpa_supplicant" ] || { echo "no Debian mipsel donor root at $DONOR (see the top of this script)" >&2; exit 1; }
BUSYBOX_SHA256=b8cc24c9574d809e7279c3be349795c5d5ceb6fdf19ca709f80cde50e47de314
DROPBEAR_SHA256=e78936dffc395f2e0db099321d6be659190966b99712b55c530dd0a1822e0a5e
NEOFETCH_COMMIT=ccd5d9f52609bbdcd5d8fa78c4fdb0f12954125f
NEOFETCH_SHA256=2a272bbaa1275f21835fd3258fb8032ccdc98348e6ccb9cf58acacd366340170
PRIVATE_DIR="${VF320_CONFIG_DIR:-${XDG_CONFIG_HOME:-$HOME/.config}/vf320}"
OUTPUT="$HERE"
if [[ ${VF320_PRIVATE_IMAGE:-0} == 1 ]]; then
    OUTPUT="$PRIVATE_DIR/images"
    mkdir -p -m 700 "$OUTPUT"
    OUTPUT="$(cd "$OUTPUT" && pwd -P)"
    case "$OUTPUT/" in "$REPO/"*) echo "Private image output must be outside the checkout" >&2; exit 1;; esac
    chmod 700 "$OUTPUT"
    for file in root.password identity.pub wifi.conf; do test -s "$PRIVATE_DIR/$file"; done
fi
RFS="$OUTPUT/rootfs"
export PATH="$TC:$PATH"
CWD="$HERE/tools/copy-with-deps.sh"
B="$HERE/build"
mkdir -p "$B"

fetch() {	# url file sha256
	if [ ! -f "$B/$2" ]; then
		curl -fL --retry 2 -o "$B/$2.part" "$1"
		mv "$B/$2.part" "$B/$2"
	fi
	echo "$3  $B/$2" | sha256sum -c --quiet -
}
if [ ! -x "$B/busybox-1.36.1/busybox" ]; then
	echo "== building busybox 1.36.1 (third-party/busybox-1.36.1.config) =="
	fetch https://busybox.net/downloads/busybox-1.36.1.tar.bz2 busybox-1.36.1.tar.bz2 "$BUSYBOX_SHA256"
	tar -C "$B" -xjf "$B/busybox-1.36.1.tar.bz2"
	cp "$HERE/third-party/busybox-1.36.1.config" "$B/busybox-1.36.1/.config"
	make -C "$B/busybox-1.36.1" CROSS_COMPILE=mipsel-linux- -j"$(nproc)" busybox
fi
if [ ! -x "$B/dropbear-2024.86/dropbearmulti" ]; then
	echo "== building dropbear 2024.86 (third-party/dropbear-2024.86-localoptions.h) =="
	fetch https://matt.ucc.asn.au/dropbear/releases/dropbear-2024.86.tar.bz2 dropbear-2024.86.tar.bz2 "$DROPBEAR_SHA256"
	tar -C "$B" -xjf "$B/dropbear-2024.86.tar.bz2"
	cp "$HERE/third-party/dropbear-2024.86-localoptions.h" "$B/dropbear-2024.86/localoptions.h"
	(cd "$B/dropbear-2024.86" && ./configure --host=mipsel-buildroot-linux-gnu --disable-zlib --enable-static CFLAGS='-Os -mips32r2' >/dev/null &&
		make -j"$(nproc)" PROGRAMS="dropbear dbclient dropbearkey scp" MULTI=1 SCPPROGRESS=1 &&
		mipsel-linux-strip dropbearmulti)
fi

echo "== skeleton =="
# never rm -rf through a stale mount (e.g. a smoke-test /proc bind)
while read -r _ mp _; do
	case "$mp" in "$RFS"/*)
		echo "  umounting stale $mp"
		SUDO_ASKPASS="$REPO/scratchpad/askpass.sh" sudo -A umount -l "$mp"
	;; esac
done < /proc/mounts
rm -rf "$RFS"
mkdir -p "$RFS"/{bin,sbin,etc,lib,dev,proc,sys,tmp,run,var/log,var/lib,mnt/stick,root/.ssh,usr/bin,usr/sbin,usr/local/bin,usr/local/sbin,usr/local/lib,usr/share/udhcpc,home}
chmod 1777 "$RFS/tmp"; chmod 700 "$RFS/root"

echo "== busybox (ours) =="
install -m755 "$HERE/build/busybox-1.36.1/busybox" "$RFS/bin/busybox"
ln -sf /bin/busybox "$RFS/bin/sh"
ln -sf /bin/busybox "$RFS/bin/login"
ln -sf /bin/busybox "$RFS/sbin/init"
ln -sf /bin/busybox "$RFS/sbin/getty"
ln -sf /bin/busybox "$RFS/sbin/mdev"
ln -sf /bin/busybox "$RFS/sbin/reboot"
ln -sf /bin/busybox "$RFS/sbin/poweroff"
ln -sf /bin/busybox "$RFS/sbin/halt"
# pre-create ALL applet symlinks at build time (rcS re-runs --install at boot,
# but the tree should be usable even before that — e.g. in a chroot)
if command -v qemu-mipsel-static >/dev/null; then
	for a in $(qemu-mipsel-static "$RFS/bin/busybox" --list); do
		[ -e "$RFS/bin/$a" ] || ln -sf busybox "$RFS/bin/$a"
	done
fi

echo "== dropbear (ours) =="
install -m755 "$HERE/build/dropbear-2024.86/dropbearmulti" "$RFS/usr/sbin/dropbearmulti"
for n in dropbear dropbearkey; do ln -sf dropbearmulti "$RFS/usr/sbin/$n"; done
for n in dbclient scp; do ln -sf ../sbin/dropbearmulti "$RFS/usr/bin/$n"; done

echo "== profile (ours) =="
cp -a "$HERE/profile/." "$RFS/"
chmod 755 "$RFS/etc/init.d/rcS" "$RFS/etc/init.d/rcK" "$RFS"/etc/lux.d/*.sh \
	"$RFS/etc/lux.d/udhcpc.script" "$RFS/usr/local/bin/luxfetch" \
	"$RFS/usr/local/bin/neofetch"

echo "== accounts =="
HASH='!'
if [[ ${VF320_PRIVATE_IMAGE:-0} == 1 ]]; then
    HASH="$(openssl passwd -6 -stdin < "$PRIVATE_DIR/root.password")"
fi
cat > "$RFS/etc/passwd" <<EOF
root:x:0:0:root:/root:/bin/sh
nobody:x:65534:65534:nobody:/:/bin/false
EOF
cat > "$RFS/etc/group" <<EOF
root:x:0:
nogroup:x:65534:
EOF
cat > "$RFS/etc/shadow" <<EOF
root:$HASH:19000:0:99999:7:::
nobody:*:19000:0:99999:7:::
EOF
chmod 640 "$RFS/etc/shadow"
echo /bin/sh > "$RFS/etc/shells"; echo /bin/bash >> "$RFS/etc/shells"
cat > "$RFS/etc/hosts" <<EOF
127.0.0.1 localhost luxmips
EOF
: > "$RFS/etc/resolv.conf"
if [[ ${VF320_PRIVATE_IMAGE:-0} == 1 ]]; then
    install -m600 "$PRIVATE_DIR/identity.pub" "$RFS/root/.ssh/authorized_keys"
    install -m600 "$PRIVATE_DIR/wifi.conf" "$RFS/etc/wpa_supplicant.conf"
else
    printf 'ctrl_interface=/run/wpa_supplicant\nupdate_config=1\n' > "$RFS/etc/wpa_supplicant.conf"
    chmod 600 "$RFS/etc/wpa_supplicant.conf"
fi

echo "== donor: bash + wpa_supplicant (temporary, until prism-built) =="
(cd "$RFS" && find . ! -type d | sort) > "$B/files-before-donor"
bash "$CWD" "$DONOR" bin/bash "$RFS"
bash "$CWD" "$DONOR" sbin/wpa_supplicant "$RFS"
[ -e "$DONOR/sbin/wpa_cli" ] && bash "$CWD" "$DONOR" sbin/wpa_cli "$RFS" || true
# tzdata for /etc/lux.d/41-timezone.sh, unless the profile brings its own
if [ ! -e "$RFS/usr/share/zoneinfo/UTC" ]; then
	mkdir -p "$RFS/usr/share/zoneinfo"
	tar -C "$DONOR/usr/share/zoneinfo" --exclude=./right --exclude=./posix --exclude=./localtime -cf - . |
		tar -C "$RFS/usr/share/zoneinfo" -xf -
fi
# where the sources of what came from Debian are: package, version, source package (THIRD_PARTY.md)
(cd "$RFS" && find . ! -type d | sort) | comm -13 "$B/files-before-donor" - | sed 's,^\./,,' |
	python3 "$HERE/tools/debian-sources.py" "$DONOR" > "$B/debian-packages.txt"
install -D -m644 "$B/debian-packages.txt" "$RFS/usr/share/doc/luxmips/debian-packages.txt"

echo "== neofetch script =="
fetch "https://raw.githubusercontent.com/dylanaraps/neofetch/$NEOFETCH_COMMIT/neofetch" neofetch.bash "$NEOFETCH_SHA256"
install -m755 "$HERE/build/neofetch.bash" "$RFS/usr/local/lib/neofetch.bash"

echo "== prism =="
install -m755 "$REPO/luxmips/prism/device/usr/local/bin/prism" "$RFS/usr/local/bin/prism"
mkdir -p "$RFS/var/lib/prism/installed"
# register the base system so `prism`/luxfetch report honestly
for p in base-luxmips:0.1 busybox:1.36.1 dropbear:2024.86; do
	n="${p%%:*}"; v="${p##*:}"
	mkdir -p "$RFS/var/lib/prism/installed/$n"
	printf 'Name: %s\nVersion: %s\nBuilt: host-bootstrap\n' "$n" "$v" \
		> "$RFS/var/lib/prism/installed/$n/manifest"
	echo "$v" > "$RFS/var/lib/prism/installed/$n/version"
done

echo "== translations: every program's lang/*.lang =="
# luxmips/src/<program>/lang/<code>.lang -> /usr/share/luxmips/lang/<program>/ (luxi18n.h reads them
# there); LuxMenu's own catalog is the domain "" and goes to /usr/share/luxmips/lang/ itself.
for d in "$REPO"/luxmips/src/*/lang; do
	[ -d "$d" ] || continue
	langs=("$d"/*.lang)
	[ -e "${langs[0]}" ] || continue
	prog="$(basename "$(dirname "$d")")"
	if [ "$prog" = luxmenu ]; then dest="$RFS/usr/share/luxmips/lang"; else dest="$RFS/usr/share/luxmips/lang/$prog"; fi
	mkdir -p "$dest"
	install -m644 "${langs[@]}" "$dest/"
done

echo "== luxmips device tools (membw/memlat/luxbench/vf-mode/lux-*) =="
cp -a "$REPO/luxmips/device/usr/local/bin/." "$RFS/usr/local/bin/"
cp -a "$REPO/luxmips/device/usr/local/sbin/." "$RFS/usr/local/sbin/"	# lux-usb-mount (mdev.conf, 51-usb-mount.sh)

echo "== kernel modules ($KVER) =="
MODD="$RFS/lib/modules/$KVER"
mkdir -p "$MODD/extra"
cp -a "$KBUNDLE/rootfs/lib/modules/$KVER/." "$MODD/"
rm -f "$MODD/build" "$MODD/source"
# out-of-tree modules (README "Building", step 3); the ones not built are left out with a note
L=$REPO/clean_dev/linux_modern
for ko in "$L/hdmi-rx/hc16xx-hdmirx.ko" "$L/audio-port/kernel/snd-vf320.ko" \
	"$L/golden-port/kernel/hc16xx-ir.ko" "$L/golden-port/kernel/hc16xx-ddc.ko" "$L/golden-port/kernel/rc-vf320.ko" \
	"$REPO/luxmips/src/luxremote/kmod/uinput.ko" "${WIFI_KO:-$REPO/ports/rtl8733bu/8733bu.ko}"; do
	if [ -f "$ko" ]; then install -m644 "$ko" "$MODD/extra/"; else echo "  not built, left out: $ko"; fi
done
depmod -b "$RFS" "$KVER"

if [ -n "${STAGE:-}" ]; then
	echo "== userland (STAGE) =="
	for d in $STAGE; do cp -a "$d/." "$RFS/"; done
fi

echo "== verify: every ELF is MIPS, every DT_NEEDED resolves in-tree =="
bad=0
while IFS= read -r f; do
	case "$(file -b "$f")" in
	*MIPS*) : ;;
	*ELF*) echo "  NOT MIPS: $f"; bad=1 ;;
	esac
done < <(find "$RFS" -type f -exec sh -c 'file -b "$1" | grep -q ELF && echo "$1"' _ {} \;)
while IFS= read -r f; do
	dyn=$(mipsel-buildroot-linux-gnu-readelf -d "$f" 2>/dev/null)
	# its own RPATH/RUNPATH; the libretro cores are dlopen()ed by luxretro and resolve through its
	# path (musl walks up to the loading program)
	dirs="lib/mipsel-linux-gnu usr/lib/mipsel-linux-gnu lib usr/lib $(echo "$dyn" | sed -n 's/.*(R\(UN\)\{0,1\}PATH).*\[\/\(.*\)\]/\2/p' | tr ':' ' ')"
	case "$f" in "$RFS"/usr/lib/luxretro/*) dirs="$dirs usr/lib/luxretro" ;; esac
	for so in $(echo "$dyn" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'); do
		found=0
		for d in $dirs; do
			[ -e "$RFS/$d/$so" ] && { found=1; break; }
			# musl: libc.so is the dynamic loader itself
			[ "$so" = libc.so ] && compgen -G "$RFS/$d/ld-musl-*.so.1" >/dev/null && { found=1; break; }
		done
		[ "$found" = 1 ] || { echo "  DANGLING: $f needs $so"; bad=1; }
	done
done < <(find "$RFS" -type f -exec sh -c 'file -b "$1" | grep -q "ELF.*dynamically" && echo "$1"' _ {} \;)
[ "$bad" = 0 ] || { echo "VERIFY FAILED"; exit 1; }

echo "== package =="
if [[ ${VF320_PRIVATE_IMAGE:-0} == 1 ]]; then umask 077; fi
tar czf "$OUTPUT/luxmips-rootfs-0.1.tar.gz" --numeric-owner --owner=0 --group=0 -C "$RFS" .
du -sh "$RFS"; find "$RFS" -type f | wc -l
ls -la "$OUTPUT/luxmips-rootfs-0.1.tar.gz"
echo "OK: LuxMIPS 0.1 rootfs assembled + verified"
