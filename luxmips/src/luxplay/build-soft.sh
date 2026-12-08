#!/bin/sh
# Build the CPU / Linux framebuffer player. Run from any working directory.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
top=$(CDPATH= cd -- "$here/../../.." && pwd)
out=${1:-"$top/scratchpad/luxplay-soft-build"}
mkdir -p "$out"
out=$(CDPATH= cd -- "$out" && pwd)
tc=${CROSS_COMPILE:-"$top/clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-"}
faad=${FAAD_DIR:-"$top/scratchpad/third_party/dl-faad2"}
version=8.1.3
digest=7138d28c96d9d3e3af4ee3d8cad72741f8ffb40da90c1112235dea3ecd3178a3
cache="$top/scratchpad/third_party/dl-luxav"
tarball="$cache/ffmpeg-$version.tar.xz"
src="$cache/ffmpeg-$version"
av="$out/ffmpeg"
. "$here/faad-dependency.sh"
if [ ! -f "$tarball" ]; then
    mkdir -p "$cache"
    curl -fL --retry 2 "https://ffmpeg.org/releases/ffmpeg-$version.tar.xz" -o "$tarball.part"
    mv "$tarball.part" "$tarball"
fi
echo "$digest  $tarball" | sha256sum -c -
[ -x "$src/configure" ] || tar -xf "$tarball" -C "$cache"
mkdir -p "$av/obj"
cd "$av/obj"
"$src/configure" --prefix="$av" --cross-prefix="$tc" --arch=mipsel --cpu=74kc \
    --target-os=linux --enable-cross-compile --disable-everything --disable-autodetect \
    --disable-programs --disable-doc --disable-avdevice --disable-avfilter --disable-avformat \
    --disable-swresample --disable-debug --disable-mipsfpu --disable-mipsdsp --disable-mipsdspr2 \
    --disable-network --enable-small --enable-static --disable-shared --enable-decoder=h264 --enable-swscale
make -j"${JOBS:-4}" install-libs install-headers
build() {
    name=$1
    unit=$2
    shift 2
    "${tc}gcc" -O2 -march=74kc -static -I"$av/include" -I"$faad/faad2/include" \
        -I"$top/clean_dev/linux_modern/vfh264" -I"$top/clean_dev/linux_modern/vfrt" \
        "$@" -o "$out/$name" "$here/$unit" "$faad_archive" \
        "$av/lib/libswscale.a" "$av/lib/libavcodec.a" "$av/lib/libavutil.a" -lm -lpthread
    "${tc}strip" "$out/$name"
}
build luxplay-soft luxplay.c -DLUXPLAY_SOFTWARE
build test_soft test_soft.c
build test_player_main test_player_main.c -Wl,--wrap=open64 -Wl,--wrap=opendir
