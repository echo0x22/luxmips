#!/usr/bin/env bash
# Host-only build of the 7.4.0-rc2-vf320-drm1 candidate (kernel + DTB + modules
# + hc16xx-drmtest). No mount, deployment, UART or network operation. The
# frozen audio1-uart1 artifacts and the linux-audio-candidate tree are read only.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
PROJECT="${PROJECT:-$(cd "$HERE/../../../../.." && pwd)}"
LM="$PROJECT/clean_dev/linux_modern"
KSRC="$LM/worktrees/linux-drm"
BASE="$LM/artifacts/linux-mainline-audio1-uart1-r1"
STAGING="${STAGING:-$LM/artifacts/linux-mainline-drm1.incomplete}"
FINAL="${FINAL:-$LM/artifacts/linux-mainline-drm1}"
EXT="${EXT:-$PROJECT/scratchpad/drm-20261116/ext}"
WIFI_ORIG="$LM/audio-port/build/rtl8733bu-audio1"
JOBS="${JOBS:-3}"
[ "$JOBS" -le 3 ] || { echo "JOBS must be <= 3 on this host" >&2; exit 1; }
[ ! -e "$STAGING" ] && [ ! -e "$FINAL" ] || {
    echo "Choose new STAGING and FINAL; an existing build is never overwritten" >&2; exit 1; }
grep -qx 'CONFIG_LOCALVERSION="-vf320-drm1"' "$KSRC/.config"
grep -qx 'CONFIG_DRM_HC16XX=m' "$KSRC/.config"
grep -qx 'CONFIG_FB_HC16XX=m' "$KSRC/.config"

# Host gates: GMA programming identical to hcfb, and the flip blit.
T="$(mktemp -d "$PROJECT/scratchpad/drm-20261116/hostcheck.XXXXXX")"
python3 "$HERE/gen_hwcheck.py" "$KSRC" "$T/hwcheck.c"
gcc -O1 -g -fsanitize=address -Wno-pointer-to-int-cast \
    -I"$KSRC/drivers/video/fbdev/hc16xx-fb" -o "$T/hwcheck" "$T/hwcheck.c"
ASAN_OPTIONS=detect_leaks=0 "$T/hwcheck" | tee "$T/hwcheck.log"
python3 "$HERE/gen_blitcheck.py" "$KSRC" "$T/blitcheck.c"
gcc -O1 -g -fsanitize=address,undefined -Wall -o "$T/blitcheck" "$T/blitcheck.c"
"$T/blitcheck" | tee "$T/blitcheck.log"

# External module sources: private copies, so that the other trees stay untouched.
mkdir -p "$EXT"
if [ ! -d "$EXT/rtl8733bu" ]; then
    cp -a --reflink=auto "$WIFI_ORIG" "$EXT/rtl8733bu"
    find "$EXT/rtl8733bu" \( -name '*.o' -o -name '*.ko' -o -name '*.mod' -o -name '*.mod.c' \
        -o -name '.*.cmd' -o -name 'modules.order' -o -name 'Module.symvers' \) -delete
fi
rm -rf "$EXT/audio" "$EXT/ir"
cp -a "$BASE/repro/external-source/audio" "$EXT/audio"
cp -a "$BASE/repro/external-source/ir" "$EXT/ir"

export ARCH=mips CROSS_COMPILE=mipsel-linux- LOCALVERSION= JOBS
export KSRC TC_BIN="$LM/toolchain-7x/bin"
export DTS="$BASE/board.dts"
export WIFI_SRC="$EXT/rtl8733bu"
export TEMPLATE="$LM/artifacts/linux-mainline-audio1-r3/vmlinux.uImage" OUT="$STAGING"
nice -n 15 "$LM/port-kit/build-mainline.sh"

export PATH="$TC_BIN:$PATH"
nice -n 15 make -C "$KSRC" M="$EXT/audio/kernel" -j2 modules
nice -n 15 make -C "$KSRC" M="$EXT/ir" -j2 modules
mkdir -p "$STAGING/rootfs/usr/local/bin"
mipsel-linux-gcc -O2 -march=mips32r2 -static -D_FILE_OFFSET_BITS=64 -Wall -Wextra \
    -o "$STAGING/rootfs/usr/local/bin/hc16xx-drmtest" "$LM/port-kit/tools/hc16xx-drmtest.c"
mipsel-linux-strip "$STAGING/rootfs/usr/local/bin/hc16xx-drmtest"

python3 "$HERE/package_drm1.py" --staging "$STAGING" --out "$FINAL" --ext "$EXT" --hostcheck "$T"
