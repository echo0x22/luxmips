#!/bin/sh
# The legacy ScreenStream PIN dialog uses a WebSocket and JSON.
set -eu
top=$(cd "$(dirname "$0")/../../.." && pwd)
prefix=$1
cross=${2:-}
work="$top/scratchpad/third_party/dl-screenstream-ws"
mkdir -p "$work" "$prefix/include"
fetch() {
    archive=$1
    if [ ! -f "$work/$archive" ]; then
        curl -fL --retry 2 "$2" -o "$work/$archive.part.$$"
        mv "$work/$archive.part.$$" "$work/$archive"
    fi
    echo "$3  $work/$archive" | sha256sum -c -
}
fetch jsmn.h https://raw.githubusercontent.com/zserge/jsmn/fdcef3ebf886fa210d14956d3c068a653e76a24e/jsmn.h 1ed6154dedf009212a08a397e9c4ed50a0ce31d5a8301bb294e137ae3188c13b
cp "$work/jsmn.h" "$prefix/include/"
[ -n "$cross" ] || exit 0
version=8.23.0
fetch "curl-$version.tar.xz" "https://curl.se/download/curl-$version.tar.xz" 8dadd7d2536a314f982ad05a651b713f426bf7d02cc2c76cffb9796f2218e6c5
[ -d "$work/curl-$version" ] || tar -C "$work" -xf "$work/curl-$version.tar.xz"
set --
for protocol in DICT FILE FTP GOPHER IMAP IPFS LDAP LDAPS MQTT POP3 RTSP SMB SMTP TELNET TFTP; do
    set -- "$@" "-DCURL_DISABLE_$protocol=ON"
done
cmake -S "$work/curl-$version" -B "$prefix/obj" \
    -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=mipsel -DCMAKE_C_COMPILER="${cross}gcc" \
    -DCMAKE_BUILD_TYPE=MinSizeRel -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_INSTALL_LIBDIR=lib \
    -DBUILD_SHARED_LIBS=OFF -DBUILD_STATIC_LIBS=ON -DBUILD_CURL_EXE=OFF -DBUILD_TESTING=OFF -DBUILD_LIBCURL_DOCS=OFF \
    -DCURL_ENABLE_SSL=OFF -DCURL_ZLIB=OFF -DCURL_BROTLI=OFF -DCURL_ZSTD=OFF -DCURL_USE_LIBPSL=OFF \
    -DCURL_USE_LIBSSH2=OFF -DUSE_NGHTTP2=OFF -DUSE_LIBIDN2=OFF -DENABLE_THREADED_RESOLVER=OFF "$@"
cmake --build "$prefix/obj" --target libcurl_static --parallel 2
mkdir -p "$prefix/lib"
cp "$prefix/obj/lib/libcurl.a" "$prefix/lib/"
cp -R "$work/curl-$version/include/curl" "$prefix/include/"
