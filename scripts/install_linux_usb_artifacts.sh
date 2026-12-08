#!/usr/bin/env bash
# Install a kernel/DTB/modules bundle onto the VF320 USB stick (the checks and copies are in
# install_linux_usb_bundle.py), or, with --legacy-raw-squashfs, write a raw squashfs root to
# partition 2 as the older stick layout did. See --help.
set -euo pipefail

ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
HELPER="$ROOT/scripts/install_linux_usb_bundle.py"

usage() {
	cat <<'EOF'
Usage (modern, safe existing three-partition USB layout):
  scripts/install_linux_usb_artifacts.sh \
    --bundle PATH --disk /dev/sdX --backup-dir HOST_DIR [options]

Modern options:
  --bundle PATH       Candidate directory containing manifest.json,
                      vmlinux.uImage, dtb.bin and rootfs/lib/modules/RELEASE
  --disk DEV          Whole USB disk, e.g. /dev/sda
  --backup-dir PATH   Host directory for dated current/previous boot-pair backups
  --root-subdir NAME  LuxMIPS root below partition 3 (default: luxmips)
  --dry-run           Full validation and current/planned hashes; no writes

Expected disk layout (all fields are checked):
  p1  vfat  VFBOOT          mounted
  p2  swap  LUXSWAP        left completely untouched
  p3  f2fs  vf320root       mounted; Debian at /, LuxMIPS at /luxmips

Modern non-dry-run installs require root. Example:
  SUDO_ASKPASS="$PWD/scratchpad/askpass.sh" sudo -A \
    scripts/install_linux_usb_artifacts.sh --bundle PATH --disk /dev/sda \
    --backup-dir "$PWD/scratchpad/usb-release-backups"

Legacy raw-squashfs mode (explicit opt-in only):
  scripts/install_linux_usb_artifacts.sh --legacy-raw-squashfs \
    --disk /dev/sdX [--dtb PATH] [--rootfs PATH] [--no-rootfs] [-y] [--dry-run]

The legacy mode refuses any swap partition 2. A partition 2 not already
identified as squashfs additionally requires --force-legacy-p2-overwrite.
EOF
}

for arg in "$@"; do
	case "$arg" in
		-h|--help) usage; exit 0 ;;
		--legacy-raw-squashfs) LEGACY=1 ;;
	esac
done

if [ "${LEGACY:-0}" -eq 0 ]; then
	exec python3 "$HELPER" "$@"
fi

die() {
	echo "error: $*" >&2
	exit 1
}

run() {
	printf '+'
	printf ' %q' "$@"
	printf '\n'
	if [ "$DRY_RUN" -eq 0 ]; then
		"$@"
	fi
}

part_name() {
	local disk="$1" idx="$2"
	case "$(basename "$disk")" in
		nvme*|mmcblk*|loop*) printf '%sp%s\n' "$disk" "$idx" ;;
		*) printf '%s%s\n' "$disk" "$idx" ;;
	esac
}

DISK=""
DTB="$ROOT/images/linux/dtb_linux_headless_safe.bin"
ROOTFS="$ROOT/images/linux/rootfs_wifi_rtl8733bu.squashfs"
WRITE_ROOTFS=1
YES=0
DRY_RUN=0
FORCE_P2=0

while [ "$#" -gt 0 ]; do
	case "$1" in
		--legacy-raw-squashfs) shift ;;
		--force-legacy-p2-overwrite) FORCE_P2=1; shift ;;
		--disk|--dtb|--rootfs)
			[ "$#" -ge 2 ] || die "$1 needs a value"
			case "$1" in
				--disk) DISK="$2" ;;
				--dtb) DTB="$2" ;;
				--rootfs) ROOTFS="$2"; WRITE_ROOTFS=1 ;;
			 esac
			shift 2
			;;
		--no-rootfs) WRITE_ROOTFS=0; shift ;;
		-y|--yes) YES=1; shift ;;
		--dry-run) DRY_RUN=1; shift ;;
		-h|--help) usage; exit 0 ;;
		*) die "unknown legacy argument: $1" ;;
	esac
done

[ -n "$DISK" ] || die "legacy mode requires --disk"
[ -b "$DISK" ] || die "$DISK is not a block device"
[ -f "$DTB" ] || die "missing DTB: $DTB"
[ "$WRITE_ROOTFS" -eq 0 ] || [ -f "$ROOTFS" ] || die "missing rootfs: $ROOTFS"
TYPE="$(lsblk -dn -o TYPE "$DISK" | tr -d '[:space:]')"
[ "$TYPE" = disk ] || [ "$TYPE" = loop ] || die "$DISK type is '$TYPE', expected whole disk"
TRAN="$(lsblk -dn -o TRAN "$DISK" | tr -d '[:space:]')"
[ "$TRAN" = usb ] || die "$DISK transport is '$TRAN', expected usb"

P1="$(part_name "$DISK" 1)"
P2="$(part_name "$DISK" 2)"
[ -b "$P1" ] || die "partition 1 not found: $P1"
[ -b "$P2" ] || die "partition 2 not found: $P2"
ROOT_SRC="$(findmnt -nr -o SOURCE / || true)"
case "$ROOT_SRC" in "$DISK"|"$P1"|"$P2") die "$DISK contains the current root filesystem" ;; esac

P2_TYPE="$(lsblk -dn -o FSTYPE "$P2" | tr -d '[:space:]')"
P2_LABEL="$(lsblk -dn -o LABEL "$P2" | tr -d '[:space:]')"
if [ "$WRITE_ROOTFS" -eq 1 ]; then
	[ "$P2_TYPE" != swap ] && [ "$P2_LABEL" != LUXSWAP ] || \
		die "refusing raw overwrite of swap partition $P2 ($P2_LABEL)"
	if [ "$P2_TYPE" != squashfs ] && [ "$FORCE_P2" -ne 1 ]; then
		die "$P2 is '$P2_TYPE', not known squashfs; add --force-legacy-p2-overwrite only for an intentionally disposable legacy p2"
	fi
	findmnt -nr --source "$P2" >/dev/null && die "$P2 is mounted; unmount before raw squashfs write"
fi

echo "LEGACY raw-squashfs deployment requested"
lsblk -o NAME,SIZE,MODEL,TRAN,FSTYPE,LABEL,MOUNTPOINTS "$DISK"
echo "DTB: $DTB"
[ "$WRITE_ROOTFS" -eq 0 ] || echo "raw p2 rootfs: $ROOTFS"
if [ "$YES" -eq 0 ]; then
	printf 'Type LEGACY-OVERWRITE to continue: '
	read -r answer
	[ "$answer" = LEGACY-OVERWRITE ] || die "aborted"
fi

MNT="$(findmnt -nr --source "$P1" -o TARGET | head -n1 || true)"
MOUNTED_BY_US=0
if [ -z "$MNT" ]; then
	MNT="$(mktemp -d)"
	MOUNTED_BY_US=1
	run sudo mount "$P1" "$MNT"
fi
cleanup() {
	if [ "$MOUNTED_BY_US" -eq 1 ]; then
		sudo umount "$MNT" 2>/dev/null || true
		rmdir "$MNT" 2>/dev/null || true
	fi
}
trap cleanup EXIT

STAMP="$(date -u +%Y%m%dT%H%M%SZ)"
if [ -f "$MNT/dtb.bin" ]; then
	run sudo cp -a "$MNT/dtb.bin" "$MNT/dtb.bin.bak.$STAMP"
fi
run sudo install -m 0644 "$DTB" "$MNT/dtb.bin"
run sync
if [ "$WRITE_ROOTFS" -eq 1 ]; then
	run sudo dd "if=$ROOTFS" "of=$P2" bs=1M conv=fsync status=progress
	run sync
fi
echo "legacy deployment complete"
