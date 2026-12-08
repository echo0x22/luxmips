#!/bin/sh
# Match the DSP R2 libjpeg-turbo configuration used by luxcast.
set -eu
top=$(cd "$(dirname "$0")/../../.." && pwd)
prefix=${1:?install prefix}
cross=${2:?cross compiler prefix}
work="$top/scratchpad/third_party/libjpeg-turbo-dl"
archive=libjpeg-turbo-3.0.4.tar.gz
mkdir -p "$work" "$prefix"
cd "$work"
if [ ! -f "$archive" ]; then
    curl -fL --retry 2 "https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/3.0.4/$archive" -o "$archive.part"
    mv "$archive.part" "$archive"
fi
echo "99130559e7d62e8d695f2c0eaeef912c5828d5b84a0537dcb24c9678c9d5b76b  $archive" | sha256sum -c -
[ -f libjpeg-turbo-3.0.4/CMakeLists.txt ] || tar -xf "$archive"
cmake -S libjpeg-turbo-3.0.4 -B "$prefix" -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=mipsel \
    -DCMAKE_C_COMPILER="${cross}gcc" -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_FLAGS="-O2 -march=74kc -mtune=74kc -mdspr2" \
    -DENABLE_SHARED=OFF -DENABLE_STATIC=ON -DWITH_SIMD=ON -DWITH_TURBOJPEG=OFF
cmake --build "$prefix" --target jpeg-static --parallel 3
