#!/bin/sh
# Build only the pinned upstream receiver libraries and their public dependencies.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
top=$(CDPATH= cd -- "$here/../../../.." && pwd)
out=$1
tc=${TC:-"$top/clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-"}
mkdir -p "$out/download" "$out/src" "$out/notices"
cache=${MIRROR_CACHE:-"$out/download"}
fetch() {
    filename=$1
    hash=$2
    url=$3
    dest="$out/download/$filename"
    if ! test -f "$dest"; then
        if test -f "$cache/$filename"; then cp "$cache/$filename" "$dest.part"
        else curl -fLsS --retry 2 --connect-timeout 10 "$url" -o "$dest.part" ||
            { test -n "${4:-}" && curl -fLsS --retry 2 "$4" -o "$dest.part"; }
        fi
        echo "$hash  $dest.part" | sha256sum -c - >/dev/null
        mv "$dest.part" "$dest"
    fi
    echo "$hash  $dest" | sha256sum -c - >/dev/null
}
rev=566f3460e3cbb16c2c33a7ac607d3d2d0dd09b14
ssl_deb='libssl-dev_3.0.20-1~deb12u2_mipsel.deb'
fetch UxPlay-566f346.tar.gz 7f6f569cba337fa7a89c300eca78f4eb0cc9056dce995f05fe285da82d0734bb "https://codeload.github.com/FDH2/UxPlay/tar.gz/$rev"
fetch libplist.tar.bz2 bd700c1a7862fe732e9292ef65e21bd25e05d09f542ff0b1c49aace0d1bd495e https://deb.debian.org/debian/pool/main/libp/libplist/libplist_2.2.0.orig.tar.bz2
fetch "$ssl_deb" 2815e3aca29fc6eede705fcfad2d173ade003c935813a93c591bd92b32209427 \
    "https://deb.debian.org/debian/pool/main/o/openssl/$ssl_deb" https://snapshot.debian.org/file/5a4f9729d74dafbe68bd6675ca44cf539e3d2af7

patch_id=$(cat "$here/upstream-pin-session.patch" "$here/upstream-mirror-audio.patch" "$here/upstream-lifecycle.patch" | sha256sum | cut -d' ' -f1)
ux="$out/src/pin-$patch_id/UxPlay-$rev"
plist="$out/src/libplist-2.2.0"
ssl="$out/ssl/usr"
if ! test -f "$ux/.luxmirror-patched"; then
    mkdir -p "$out/src/pin-$patch_id"
    tar xzf "$out/download/UxPlay-566f346.tar.gz" -C "$out/src/pin-$patch_id"
    (cd "$ux" && patch --batch --fuzz=0 -p1 < "$here/upstream-pin-session.patch")
    (cd "$ux" && patch --batch --fuzz=0 -p1 < "$here/upstream-mirror-audio.patch")
    (cd "$ux" && patch --batch --fuzz=0 -p1 < "$here/upstream-lifecycle.patch")
    touch "$ux/.luxmirror-patched"
fi
test -d "$plist" || tar xjf "$out/download/libplist.tar.bz2" -C "$out/src"
if ! test -f "$ssl/lib/mipsel-linux-gnu/libcrypto.a"; then
    mkdir -p "$out/ssl"
    member=$(ar t "$out/download/$ssl_deb" | awk '/^data.tar./ {print;exit}')
    ar p "$out/download/$ssl_deb" "$member" | bsdtar xf - -C "$out/ssl"
fi
if ! test -f "$out/deps/lib/libplist-2.0.a"; then
    (cd "$plist" && autoreconf -fi)
    mkdir -p "$out/obj-plist"
    (cd "$out/obj-plist" && "$plist/configure" --host=mipsel-linux --prefix="$out/deps" \
        CC="${tc}gcc" CXX="${tc}g++" --disable-shared --enable-static --without-cython &&
        make -j4 && make DESTDIR= install)
fi
PKG_CONFIG_LIBDIR="$out/deps/lib/pkgconfig" cmake -S "$here" -B "$out/obj-engine" \
    -DUXPLAY="$ux" -DCMAKE_BUILD_TYPE=Release -DNO_MARCH_NATIVE=ON \
    -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=mipsel -DCMAKE_C_COMPILER="${tc}gcc" \
    "-DCMAKE_C_FLAGS=-march=74kc -I$ssl/include -I$ssl/include/mipsel-linux-gnu" \
    -DCMAKE_EXE_LINKER_FLAGS=-static "-DCMAKE_C_STANDARD_LIBRARIES=-lm -latomic" \
    -DOPENSSL_INCLUDE_DIR="$ssl/include" -DOPENSSL_CRYPTO_LIBRARY="$ssl/lib/mipsel-linux-gnu/libcrypto.a" \
    -DOPENSSL_SSL_LIBRARY="$ssl/lib/mipsel-linux-gnu/libssl.a" -DLIBPLIST="$out/deps/lib/libplist-2.0.a"
cmake --build "$out/obj-engine" --parallel 4
"${tc}strip" -o "$out/luxairmirror" "$out/obj-engine/luxmirror"
make -C "$here" renderer OUT="$out" TC="$tc"

cp "$here"/notices/* "$out/notices/"
cp "$here/README.md" "$out/notices/README.md"
cp "$here/upstream-pin-session.patch" "$out/notices/"
cp "$here/upstream-mirror-audio.patch" "$here/upstream-lifecycle.patch" "$out/notices/"
cp "$ux/LICENSE" "$out/notices/UxPlay-GPL-3"
cp "$ux/README.md" "$out/notices/UxPlay-README.md"
cp "$ux/lib/llhttp/LICENSE-MIT" "$out/notices/llhttp-MIT"
cp "$ux/lib/playfair/LICENSE.md" "$out/notices/PlayFair-LICENSE.md"
cp "$plist/COPYING.LESSER" "$out/notices/libplist-LGPL"
cp "$plist/AUTHORS" "$out/notices/libplist-AUTHORS"
cp "$plist/libcnary/COPYING" "$out/notices/libcnary-COPYING"
cp "$ssl/share/doc/libssl-dev/copyright" "$out/notices/OpenSSL-copyright"
# Keep individual upstream copyright notices with the distribution.
(cd "$ux" && find lib -type f \( -name '*.c' -o -name '*.h' \) -exec \
  awk 'FNR==1 {title=FILENAME;printed=0} tolower($0) ~ /copyright/ && length($0)<300 {if (!printed++) print title; print $0}' {} +) > "$out/notices/UxPlay-attribution.txt"
