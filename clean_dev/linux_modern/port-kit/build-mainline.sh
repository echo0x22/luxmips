#!/usr/bin/env bash
# Build an already-ported VF320 kernel without replacing sources or seeding a
# vendor config. The source tree's .config is authoritative. --check is read-only.
set -euo pipefail

KIT="$(cd "$(dirname "$0")" && pwd)"
LM="$(cd "$KIT/.." && pwd)"
PROJECT="$(cd "$LM/../.." && pwd)"
KSRC="${KSRC:-$LM/worktrees/linux-7.4-rc5}"
TC_BIN="${TC_BIN:-$LM/toolchain-7x/bin}"
DTS="${DTS:-$KIT/dts/hc16xx-d3100-staticfb-turbo1008-luxroot.dts}"
TEMPLATE="${TEMPLATE:-$LM/linux/vmlinux.uImage}"
JOBS="${JOBS:-$(nproc)}"
WIFI_SRC="${WIFI_SRC:-}"
INITRAMFS_SPEC="${INITRAMFS_SPEC:-$KIT/initramfs/initramfs.spec}"
export ARCH=mips
export CROSS_COMPILE="${CROSS_COMPILE:-mipsel-linux-}"
# Suppress setlocalversion's implicit '+' off-tag. Share the same suffix with
# in-tree and optional external modules; CONFIG_LOCALVERSION remains authoritative.
export LOCALVERSION="${LOCALVERSION:-}"
export PATH="$TC_BIN:$PATH"

usage() {
    cat <<'EOF'
Usage: build-mainline.sh [--check]

Build the existing port and .config, its modules, and the selected DTB. No git
checkout, source overlay or vendor-config reset is performed. Nothing is flashed.

Environment:
  KSRC       Prepared kernel tree (default: ../worktrees/linux-7.4-rc5)
  DTS        Board DTS (default: 1008 MHz / safe mem=71M / LuxMIPS)
  TEMPLATE   Known-good uImage whose boot-header fields must be retained
  OUT        Artifact directory (default: ../artifacts/mainline-<timestamp>)
  TC_BIN     Bootlin compiler directory; CROSS_COMPILE defaults to mipsel-linux-
  LOCALVERSION  Additional kernel/module release suffix (default: empty)
  JOBS       Build jobs (default: nproc)
  WIFI_SRC   Optional prepared RTL8733BU source tree; builds a matching module
  INITRAMFS_SPEC  gen_init_cpio list of the embedded initramfs (default: initramfs/initramfs.spec)
  --check    Validate source/config/inputs without writing or building
EOF
}
CHECK=0
case "${1:-}" in
    --check) CHECK=1 ;;
    -h|--help) usage; exit 0 ;;
    '') ;;
    *) usage >&2; exit 2 ;;
esac
[ "$#" -le 1 ] || { usage >&2; exit 2; }
die() { echo "build-mainline: $*" >&2; exit 1; }

[ -f "$KSRC/arch/mips/hc16xx/Makefile" ] || die "D3100 port missing in $KSRC"
[ -f "$KSRC/.config" ] || die "missing $KSRC/.config; supply a reviewed VF320 config"
KSRC="$(cd "$KSRC" && pwd)"
grep -qx 'CONFIG_HICHIP_HC16XX=y' "$KSRC/.config" || die "config does not select HICHIP_HC16XX"
if grep -q '^CONFIG_F2FS_FS=[ym]$' "$KSRC/.config"; then
    grep -qx 'CONFIG_PAGE_SIZE_4KB=y' "$KSRC/.config" ||
        die "the USB f2fs profile requires 4 KiB pages; rootfs migration is separate"
fi
grep -qx 'CONFIG_USB_MUSB_HC16XX=y' "$KSRC/.config" || die "USB-root profile requires built-in MUSB HC16XX"
[ -f "$DTS" ] || die "missing DTS: $DTS"
[ -f "$TEMPLATE" ] || die "missing known-good uImage template: $TEMPLATE"
command -v "${CROSS_COMPILE}gcc" >/dev/null || die "compiler not found: ${CROSS_COMPILE}gcc"
[ -f "$INITRAMFS_SPEC" ] || die "missing initramfs specification: $INITRAMFS_SPEC"
INITRAMFS_SPEC="$(cd "$(dirname "$INITRAMFS_SPEC")" && pwd)/$(basename "$INITRAMFS_SPEC")"
[ -x "$KIT/initramfs/busybox" ] || die "missing initramfs BusyBox"
if [ -n "$WIFI_SRC" ]; then
    [ -f "$WIFI_SRC/Makefile" ] && [ -f "$WIFI_SRC/include/rtw_compat.h" ] ||
        die "WIFI_SRC must contain the mainline RTL8733BU port"
    WIFI_SRC="$(cd "$WIFI_SRC" && pwd)"
    command -v modinfo >/dev/null || die "modinfo is required to verify the WiFi module"
    command -v depmod >/dev/null || die "depmod is required to index the WiFi module"
fi
if [ "$CHECK" -eq 1 ]; then
    echo "preflight OK: $KSRC; config and sources unchanged"
    exit 0
fi

OUT="${OUT:-$LM/artifacts/mainline-$(date +%Y%m%d-%H%M%S)}"
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
[ ! -e "$OUT/manifest.json" ] || die "completed artifact directory exists: $OUT"
cp "$KSRC/.config" "$OUT/config.input"

# Refresh only Kconfig dependencies and the current initramfs location. The
# original config is retained beside the final one for review of any changes.
# Relative to the kernel tree (where kbuild runs gen_initramfs), so that the build machine's
# directories do not end up in the configuration the kernel carries (/proc/config.gz).
"$KSRC/scripts/config" --file "$KSRC/.config" --set-str INITRAMFS_SOURCE \
    "$(python3 -c 'import os, sys; print(os.path.relpath(sys.argv[1], sys.argv[2]))' "$INITRAMFS_SPEC" "$KSRC")"
make -C "$KSRC" olddefconfig
make -C "$KSRC" -j"$JOBS" vmlinux modules
"$KSRC/scripts/dtc/dtc" -q -I dts -O dtb -o "$OUT/dtb.bin" "$DTS"
"${CROSS_COMPILE}objcopy" -O binary -R .comment -R .note -R .reginfo -R .mdebug -S \
    "$KSRC/vmlinux" "$OUT/vmlinux.bin"
gzip -n -9 -c "$OUT/vmlinux.bin" > "$OUT/vmlinux.bin.gz"
ENTRY=$("${CROSS_COMPILE}readelf" -h "$KSRC/vmlinux" | awk '/Entry point/{print $NF}')
[ -n "$ENTRY" ] || die "ELF has no entry point"
python3 "$PROJECT/scripts/mk_linux_uimage.py" --template "$TEMPLATE" \
    --payload "$OUT/vmlinux.bin.gz" --entry "$ENTRY" --out "$OUT/vmlinux.uImage"
make -C "$KSRC" INSTALL_MOD_PATH="$OUT/rootfs" modules_install
if [ -n "$WIFI_SRC" ]; then
    make -C "$WIFI_SRC" ARCH=mips CROSS_COMPILE="$CROSS_COMPILE" KSRC="$KSRC" -j"$JOBS"
    KVER=$(cat "$KSRC/include/config/kernel.release")
    VMAGIC=$(modinfo -F vermagic "$WIFI_SRC/8733bu.ko")
    [ "${VMAGIC%% *}" = "$KVER" ] || die "WiFi module kernel release mismatch: $VMAGIC"
    mkdir -p "$OUT/rootfs/lib/modules/$KVER/extra"
    cp "$WIFI_SRC/8733bu.ko" "$OUT/rootfs/lib/modules/$KVER/extra/"
    depmod -b "$OUT/rootfs" "$KVER"
fi
cp "$KSRC/.config" "$OUT/config"
cp "$KSRC/Module.symvers" "$OUT/Module.symvers"
cp "$DTS" "$OUT/board.dts"

python3 - "$KSRC" "$OUT" "$TEMPLATE" "$WIFI_SRC" "$INITRAMFS_SPEC" "${CROSS_COMPILE}gcc" <<'PY'
import hashlib, json, os, pathlib, shlex, struct, subprocess, sys, zlib
src, out, template = map(pathlib.Path, sys.argv[1:4])
wifi = pathlib.Path(sys.argv[4]) if sys.argv[4] else None
spec_path = pathlib.Path(sys.argv[5])
compiler = subprocess.check_output([sys.argv[6], '--version'], text=True).splitlines()[0]
image = (out / 'vmlinux.uImage').read_bytes()
header = bytearray(image[:64])
fields = struct.unpack('>7I4B32s', header)
header[4:8] = bytes(4)
assert fields[0] == 0x27051956 and zlib.crc32(header) == fields[1], 'uImage header CRC'
assert len(image) == fields[3] + 64 and zlib.crc32(image[64:]) == fields[6], 'uImage data CRC'
assert fields[4] == 0x80000000 and fields[8] == 5 and fields[10] == 1, 'MIPS gzip/load header'
release = (src / 'include/config/kernel.release').read_text().strip()
for name in ('build', 'source'):
    link = out / 'rootfs/lib/modules' / release / name
    if link.is_symlink():
        link.unlink()
def git(*args):
    # a source tree that was downloaded as an archive is not a checkout: say so, do not fail
    try:
        return subprocess.check_output(['git', '-C', str(src), *args], text=True,
                                       stderr=subprocess.DEVNULL).strip()
    except (OSError, subprocess.CalledProcessError):
        return 'not a git checkout'

# The external initramfs is not covered by the kernel commit. Archive the exact
# CPIO used by this build and verify each spec input against its embedded bytes.
cpio = (src / 'usr/initramfs_data.cpio').read_bytes()
members, pos = {}, 0
while pos + 110 <= len(cpio):
    assert cpio[pos:pos + 6] == b'070701', 'expected newc initramfs archive'
    fields_cpio = [int(cpio[pos + 6 + 8*i:pos + 14 + 8*i], 16) for i in range(13)]
    size, namesize = fields_cpio[6], fields_cpio[11]
    name = cpio[pos + 110:pos + 110 + namesize - 1].decode()
    start = (pos + 110 + namesize + 3) & ~3
    assert start + size <= len(cpio), 'truncated embedded initramfs'
    if name == 'TRAILER!!!':
        break
    members[name.lstrip('/')] = cpio[start:start + size]
    pos = (start + size + 3) & ~3
snapshot = out / 'initramfs-inputs'
snapshot.mkdir(exist_ok=True)
spec = spec_path.read_bytes()
(snapshot / 'initramfs.spec.original').write_bytes(spec)
(snapshot / 'embedded.cpio').write_bytes(cpio)
initramfs_inputs = {}
for line in spec.decode().splitlines():
    parts = shlex.split(line, comments=True)
    if not parts or parts[0] != 'file':
        continue
    target = pathlib.PurePosixPath(parts[1].lstrip('/'))
    assert '..' not in target.parts, 'invalid initramfs destination'
    source = pathlib.Path(parts[2])
    if not source.is_absolute():
        source = src / source
    data = source.read_bytes()
    assert data == members[str(target)], f'initramfs source changed after build: {source}'
    dest = snapshot / 'files' / target
    dest.parent.mkdir(parents=True, exist_ok=True)
    dest.write_bytes(data)
    initramfs_inputs[str(target)] = {'source': os.path.relpath(source, src),
                                    'sha256': hashlib.sha256(data).hexdigest()}
hashes = {str(p.relative_to(out)): hashlib.sha256(p.read_bytes()).hexdigest()
          for p in out.rglob('*') if p.is_file() and not p.is_symlink()
          and p != out / 'manifest.json'}
manifest = {'kernel_release': release, 'source_head': git('rev-parse', 'HEAD'),
            'source_status': git('status', '--porcelain', '--untracked-files=no'),
            'template_sha256': hashlib.sha256(template.read_bytes()).hexdigest(),
            'uimage_load': hex(fields[4]), 'uimage_entry': hex(fields[5]),
            'uimage_crcs_valid': True, 'live_validated': False, 'sha256': hashes}
manifest['compiler_version'] = compiler
manifest['initramfs_inputs'] = initramfs_inputs
if wifi:
    manifest['wifi_source_sha256'] = {
        str(p.relative_to(wifi)): hashlib.sha256(p.read_bytes()).hexdigest()
        for p in sorted(wifi.rglob('*')) if p.is_file()
        and (p.suffix in ('.c', '.h') or p.name in ('Makefile', 'Kconfig'))
        and not p.name.endswith('.mod.c')}
manifest['wifi_module_included'] = bool(wifi)
(out / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
print(f'Built {release}: {out} (host verified; live validation pending)')
PY
