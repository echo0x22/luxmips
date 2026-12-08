#!/bin/sh
# Minimal libavformat for the Linux receiver. Decode and display stay in lxrx.
set -eu
top=$(cd "$(dirname "$0")/../../.." && pwd)
work="$top/scratchpad/third_party/dl-luxav"
prefix=${1:?usage: build-avformat.sh INSTALL_PREFIX CROSS_PREFIX}
cross=${2:?missing cross compiler prefix}
version=8.1.3
archive="ffmpeg-$version.tar.xz"
digest=7138d28c96d9d3e3af4ee3d8cad72741f8ffb40da90c1112235dea3ecd3178a3
mkdir -p "$work" "$prefix"
cd "$work"
if [ ! -f "$archive" ]; then
    curl -fL --retry 2 "https://ffmpeg.org/releases/$archive" -o "$archive.part"
    mv "$archive.part" "$archive"
fi
echo "$digest  $archive" | sha256sum -c -
[ -x "ffmpeg-$version/configure" ] || tar -xf "$archive"
mkdir -p "$prefix/obj"
cd "$prefix/obj"
"$work/ffmpeg-$version/configure" --prefix="$prefix" --cross-prefix="$cross" \
    --arch=mipsel --cpu=74kc --target-os=linux --enable-cross-compile \
    --disable-everything --disable-autodetect --disable-programs --disable-doc \
    --disable-avdevice --disable-avfilter --disable-swscale --disable-swresample \
    --disable-debug --disable-mipsfpu --disable-mipsdsp --disable-mipsdspr2 \
    --enable-network --enable-small --enable-static --disable-shared \
    --enable-demuxer=rtsp,mov,mpegts,hls,mpjpeg --enable-parser=h264 \
    --enable-bsf=h264_mp4toannexb --enable-protocol=tcp,udp,rtp,http
make -j2 install-libs install-headers
