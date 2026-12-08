#!/bin/sh
# The audio-only FFmpeg luxaud links statically: file protocol, the common music containers and
# decoders, swresample. Integer only (--disable-mipsfpu): the 74Kc has no FPU.
set -eu
top=$(cd "$(dirname "$0")/../../.." && pwd)
work="$top/scratchpad/third_party/dl-luxav"
prefix=${1:?usage: build-ffmpeg.sh INSTALL_PREFIX CROSS_PREFIX}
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
    --disable-avdevice --disable-avfilter --disable-swscale \
    --disable-debug --disable-mipsfpu --disable-network --enable-small --enable-static --disable-shared \
    --extra-cflags='-O2 -march=74kc -mdspr2 -fno-pie' \
    --enable-protocol=file \
    --enable-demuxer=mp3,flac,ogg,wav,mov,aac,matroska,aiff,asf,caf,ape,wv,amr,au \
    --enable-decoder=mp3,mp2,mp1,flac,vorbis,opus,aac_fixed,aac,alac,wmav1,wmav2,amrnb,amrwb,ape,wavpack,adpcm_ima_wav,adpcm_ms,pcm_s16le,pcm_s16be,pcm_s24le,pcm_s24be,pcm_s32le,pcm_s32be,pcm_u8,pcm_s8,pcm_f32le,pcm_f64le,pcm_alaw,pcm_mulaw \
    --enable-parser=mpegaudio,aac,flac,opus,vorbis \
    --enable-swresample
make -j2 install-libs install-headers
