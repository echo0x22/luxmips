#!/bin/sh
# Fixed-point fallback when the VFRT coprocessor is busy or absent.
set -eu
top=$(cd "$(dirname "$0")/../../.." && pwd)
out=${1:?build directory}
cross=${2:?cross compiler prefix}
faad="$top/scratchpad/third_party/dl-faad2/faad2"
opus="$top/scratchpad/third_party/dl-opus"
if [ ! -d "$faad/.git" ]; then
    mkdir -p "$(dirname "$faad")"
    git clone --depth 1 --branch 2.11.2 https://github.com/knik0/faad2.git "$faad"
fi
test "$(git -C "$faad" rev-parse HEAD)" = 673a22a3c7c33e96e2ff7aae7c4d2bc190dfbf92
cmake -S "$faad" -B "$out/faad" -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=mipsel \
    -DCMAKE_C_COMPILER="${cross}gcc" -DCMAKE_C_FLAGS=-march=74kc -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF
cmake --build "$out/faad" --target faad_fixed --parallel 3
mkdir -p "$opus" "$out/opus"
cd "$opus"
archive=opus-1.5.2.tar.gz
if [ ! -f "$archive" ]; then
    curl -fL --retry 2 "https://downloads.xiph.org/releases/opus/$archive" -o "$archive.part"
    mv "$archive.part" "$archive"
fi
echo "65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1  $archive" | sha256sum -c -
[ -x opus-1.5.2/configure ] || tar -xf "$archive"
cd "$out/opus"
"$opus/opus-1.5.2/configure" --host=mipsel-linux CC="${cross}gcc" AR="${cross}ar" RANLIB="${cross}ranlib" \
    CFLAGS="-O2 -march=74kc" --enable-fixed-point --disable-float-api --disable-shared --enable-static \
    --disable-extra-programs --disable-doc --disable-dred --disable-deep-plc
make -j3 libopus.la
