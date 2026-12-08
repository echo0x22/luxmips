#!/bin/sh
# From the unpacked release, build a user-patched FFmpeg and exercise both ELFs.
set -eu
if test "$#" != 4; then
    echo "usage: $0 ffmpeg-8.1.3.tar.xz mipsel-linux-muslsf- relink/luxairmirror-render/replay.py output-directory" >&2
    exit 2
fi
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
archive=$(realpath "$1")
gcc=$(command -v "${2}gcc")
cross=$(dirname "$(realpath -s "$gcc")")/$(basename "${2}gcc" gcc)
replay=$(realpath "$3")
mkdir -p "$4"
out=$(mktemp -d "$(realpath "$4")/ffmpeg-user.XXXXXX")
printf 'Example outputs: %s\n' "$out"
mkdir -p "$out/src" "$out/obj" "$out/state"
# Relative filenames keep sha256sum input independent of the caller's path.
actual=$(sha256sum < "$archive")
test "${actual%% *}" = 7138d28c96d9d3e3af4ee3d8cad72741f8ffb40da90c1112235dea3ecd3178a3
tar -xf "$archive" --strip-components=1 -C "$out/src"
patch -d "$out/src" -p1 < "$here/ffmpeg-user.patch"
cd "$out/obj"
PATH="$(dirname "$cross"):$PATH"
export PATH
../src/configure --prefix=/usr/local --cross-prefix="$(basename "$cross")" --arch=mipsel --cpu=74kc \
    --target-os=linux --enable-cross-compile --disable-everything --disable-autodetect --disable-programs \
    --disable-doc --disable-avdevice --disable-avfilter --disable-avformat --disable-swscale --disable-swresample \
    --disable-debug --disable-mipsfpu --disable-mipsdsp --disable-mipsdspr2 --disable-network \
    --enable-small --enable-static --disable-shared --enable-decoder=aac --extra-cflags=-msoft-float
make -j2 libavcodec/libavcodec.a libavutil/libavutil.a
python3 "$replay" --ld "${cross}ld" --strip "${cross}strip" --output "$out/renderer-original"
python3 "$replay" --ld "${cross}ld" --strip "${cross}strip" --output "$out/renderer-user" \
    --replace "libavcodec.a=$PWD/libavcodec/libavcodec.a" --replace "libavutil.a=$PWD/libavutil/libavutil.a"
python3 - "$out" <<'PY'
import os
from pathlib import Path
import struct
import subprocess
import sys

out = Path(sys.argv[1])
stream = struct.pack("!IQIQ", 0x80000000, 0, 0, 0)
for name, banner in [("renderer-original", b""), ("renderer-user", b"FFmpeg 8.1.3+user-relink.1 log level -8\n")]:
    for report in ("0", "1"):
        p = subprocess.run(["qemu-mipsel", "-cpu", "24KEc", out/name],
                           input=stream, capture_output=True, timeout=10, check=True,
                           env=dict(os.environ, LUXMIRROR_RUN=str(out/"state"), FFMPEG_REPORT_BUILD=report))
        expected = banner if report == "1" else b""
        if p.stdout != b"I" or p.stderr != expected:
            raise SystemExit(f"{name}: unexpected renderer response {p.stdout!r} {p.stderr!r}")
        print(f"{name}: report={report} idle={p.stdout.decode()} build={p.stderr.decode().strip()!r}")
PY
sha256sum "$out"/renderer-* libavcodec/libavcodec.a libavutil/libavutil.a
