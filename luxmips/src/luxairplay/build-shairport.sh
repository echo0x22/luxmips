#!/bin/sh
# Cross-build published Shairport Sync without systemd, ALSA plugins or D-Bus.
set -eu
cd "$(dirname "$0")"
top=$(cd ../../.. && pwd)
tc=${TC:-$top/clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-}
source=$top/scratchpad/third_party/airplay/shairport-sync
revision=8870d790b63892dbdb58a5f75f335b0a691d4408
here=$PWD
mkdir -p build/shairport-src
if [ -n "${AIRPLAY_SOURCES:-}" ]; then
  archive=$AIRPLAY_SOURCES/upstream/shairport-sync-8870d790.tar.gz
  echo "afb97831b12a6999d6c27e94273626312a1ec7a68b5ad60eb0600886b921fe1e  $archive" | sha256sum -c -
  tar -xzf "$archive" --strip-components=1 -C build/shairport-src
else
  mkdir -p "$(dirname "$source")"
  test -d "$source/.git" || git clone --depth 1 --branch 5.6.1 https://github.com/mikebrady/shairport-sync.git "$source"
  test "$(git -C "$source" rev-parse HEAD)" = "$revision"
  git -C "$source" archive "$revision" -o "$here/build/shairport-src.tar"
  tar xf build/shairport-src.tar -C build/shairport-src
fi
source=$here/build/shairport-src
(cd "$source" && patch -p1 < "$here/shairport-avahi-core.patch")
cp announcement.[ch] mdns_avahi_core.c "$source/"
(cd "$source" && autoreconf -fi)
make build/deps/.audio
mkdir -p build/shairport-core
cd build
deps=$PWD/deps
av=$PWD/ffmpeg
if ! test -f "$av/lib/pkgconfig/libswresample.pc"; then
  af=$top/scratchpad/third_party/dl-luxav
  mkdir -p "$af" "$av/obj"
  arc=ffmpeg-8.1.3.tar.xz
  sha=7138d28c96d9d3e3af4ee3d8cad72741f8ffb40da90c1112235dea3ecd3178a3
  test -f "$af/$arc" || (curl -fsSL --retry 2 "https://ffmpeg.org/releases/$arc" -o "$af/$arc.part" && mv "$af/$arc.part" "$af/$arc")
  echo "$sha  $af/$arc" | sha256sum -c -
  test -x "$af/ffmpeg-8.1.3/configure" || tar xf "$af/$arc" -C "$af"
  (cd "$av/obj"
   "$af/ffmpeg-8.1.3/configure" --prefix="$av" --cross-prefix="$tc" --arch=mipsel --cpu=74kc --target-os=linux \
    --enable-cross-compile --disable-everything --disable-autodetect --disable-programs --disable-doc \
    --disable-avdevice --disable-avfilter --disable-swscale --disable-network --disable-debug \
    --disable-mipsfpu --disable-mipsdsp --disable-mipsdspr2 --enable-small --enable-static --disable-shared \
    --enable-decoder=alac,pcm_s16be
   make -j4 DESTDIR= install-libs install-headers)
fi
cd shairport-core
PKG_CONFIG_LIBDIR="$av/lib/pkgconfig" CC="${tc}gcc" CXX="${tc}g++" AR="${tc}ar" RANLIB="${tc}ranlib" CPPFLAGS="-I$deps/usr/include -I$deps/usr/include/mipsel-linux-gnu" \
 CFLAGS="-O2 -march=74kc" LDFLAGS="-static -L$deps/usr/lib/mipsel-linux-gnu" LIBS="-L$av/lib -lavcodec -lavutil -lm -latomic" \
 "$source/configure" --host=mipsel-linux --without-pkg-config --with-stdout --with-ssl=openssl --with-avahi-core --sysconfdir=/etc
if [ -n "${LUX_RELINK_DIR:-}" ]; then
  make -j4 "CXXLD=python3 \"$here/relink/capture.py\" --strip-after shairport-sync -- \"${tc}g++\""
else
  make -j4
fi
"${tc}strip" -o ../shairport-sync shairport-sync
