#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# luxcdb's libraries: pinned, checked against deps.sha256, built static. Nothing binary is kept in
# the repository.
#   Mbed TLS 4.1.2 LTS (with TF-PSA-Crypto; Apache-2.0 OR GPL-2.0-or-later, used under
#     GPL-2.0-or-later), trimmed client-only configuration from config/ (Study B) plus threading
#   curl 8.23.0 (curl licence): HTTP and HTTPS only, Mbed TLS, zlib, threaded resolver, no proxy,
#     no cookies/alt-svc/HSTS/netrc/DoH/authentication
#   jsmn fdcef3eb (MIT): one header
#   curl's CA bundle cacert-2026-11-05.pem (Mozilla roots, MPL-2.0 data file, installed beside
#     the binary, not linked)
#   zlib 1.3.1 and libpng 1.6.50: luxanti's pins (its deps.sh builds them for MIPS; for the host
#     build they are compiled here from the same tarballs)
# usage:
#   deps.sh fetch DL                              download what is missing into DL, check all
#   deps.sh build mips DL PREFIX CROSS LASYSROOT  libraries for the projector into PREFIX
#   deps.sh build host DL PREFIX LADEPS           the same sources for x86 (tests) into PREFIX
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)

fetch() {	# url file
	[ -f "$DL/$2" ] && return 0
	echo "deps: fetching $1"
	curl -fsSL --retry 2 -o "$DL/$2.part.$$" "$1"
	mv "$DL/$2.part.$$" "$DL/$2"
}

cmd=${1:?usage: deps.sh fetch|build ...}
if [ "$cmd" = fetch ]; then
	DL=$2
	mkdir -p "$DL"
	fetch https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-4.1.2/mbedtls-4.1.2.tar.bz2 mbedtls-4.1.2.tar.bz2
	fetch https://curl.se/download/curl-8.23.0.tar.xz curl-8.23.0.tar.xz
	fetch https://raw.githubusercontent.com/zserge/jsmn/fdcef3ebf886fa210d14956d3c068a653e76a24e/jsmn.h jsmn.h
	fetch https://curl.se/ca/cacert-2026-11-05.pem cacert-2026-11-05.pem
	(cd "$DL" && sha256sum -c "$HERE/deps.sha256")
	exit 0
fi

[ "$cmd" = build ] || { echo "deps.sh: unknown command $cmd" >&2; exit 2; }
T=$2; DL=$(realpath "$3"); PREFIX=$(realpath -m "$4")
(cd "$DL" && sha256sum -c --quiet "$HERE/deps.sha256")
W="$PREFIX/../deps-work-$T"
mkdir -p "$PREFIX/include" "$PREFIX/lib" "$W"
CFG="-I$HERE/config -DMBEDTLS_USER_CONFIG_FILE=\\\"lux_tls_user.h\\\" -DTF_PSA_CRYPTO_USER_CONFIG_FILE=\\\"lux_crypto_user.h\\\""
if [ "$T" = mips ]; then
	CROSS=$5; LASYS=$(realpath "$6")
	CC="${CROSS}gcc"
	CFLAGS="-O2 -march=74kc -mtune=74kc -msoft-float -mno-mips16 -mno-dsp -mno-dspr2 -fno-pic -mno-shared -ffunction-sections -fdata-sections"
	XC="-DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=mipsel -DCMAKE_C_COMPILER=$CC -DCMAKE_AR=$(realpath "${CROSS}ar") -DCMAKE_RANLIB=$(realpath "${CROSS}ranlib")"
	ZINC=$LASYS/include; ZLIB=$LASYS/lib/libz.a
	LDF="-static -no-pie"	# the toolchain defaults to PIE; CMake's test programs must link like ours
	[ -f "$ZLIB" ] || { echo "deps.sh: no MIPS zlib in $LASYS (make -C ../luxanti deps)" >&2; exit 1; }
elif [ "$T" = host ]; then
	LADEPS=$(realpath "$5")
	CC=gcc
	CFLAGS="-O2 -g -fPIC -ffunction-sections -fdata-sections"
	XC="-DCMAKE_C_COMPILER=gcc"
	LDF=""
	ZINC=$PREFIX/include; ZLIB=$PREFIX/lib/libz.a
	(cd "$LADEPS" && grep -E 'zlib-1.3.1|libpng-1.6.50' "$HERE/../luxanti/deps.sha256" | sha256sum -c --quiet)
	if [ ! -f "$PREFIX/lib/libz.a" ]; then
		rm -rf "$W/zlib-1.3.1" && tar -C "$W" -xf "$LADEPS/zlib-1.3.1.tar.gz"
		(cd "$W/zlib-1.3.1" && CC=gcc CFLAGS="$CFLAGS" ./configure --static --prefix="$PREFIX" >/dev/null &&
		 make -s -j16 libz.a && make -s install >/dev/null)
	fi
	if [ ! -f "$PREFIX/lib/libpng.a" ]; then
		rm -rf "$W/libpng-1.6.50" && tar -C "$W" -xf "$LADEPS/libpng-1.6.50.tar.gz"
		(cd "$W/libpng-1.6.50" && cp scripts/pnglibconf.h.prebuilt pnglibconf.h &&
		 for f in png pngerror pngget pngmem pngpread pngread pngrio pngrtran pngrutil pngset pngtrans pngwio pngwrite pngwtran pngwutil; do
			gcc $CFLAGS -DPNG_INTEL_SSE_OPT=0 -I"$PREFIX/include" -c $f.c -o $f.o; done &&
		 rm -f "$PREFIX/lib/libpng.a" && ar rcs "$PREFIX/lib/libpng.a" *.o && cp png.h pngconf.h pnglibconf.h "$PREFIX/include/")
	fi
else
	echo "deps.sh: target mips or host" >&2; exit 2
fi

cp "$DL/jsmn.h" "$PREFIX/include/jsmn.h"

if [ ! -f "$PREFIX/lib/libtfpsacrypto.a" ]; then
	rm -rf "$W/mbedtls-4.1.2" "$W/mbedtls-build"
	tar -C "$W" -xf "$DL/mbedtls-4.1.2.tar.bz2"
	cmake -S "$W/mbedtls-4.1.2" -B "$W/mbedtls-build" $XC -DCMAKE_BUILD_TYPE=None "-DCMAKE_C_FLAGS=$CFLAGS $CFG" \
		"-DCMAKE_EXE_LINKER_FLAGS=$LDF" \
		-DENABLE_PROGRAMS=OFF -DENABLE_TESTING=OFF -DGEN_FILES=OFF -DUSE_SHARED_MBEDTLS_LIBRARY=OFF \
		-DUSE_STATIC_MBEDTLS_LIBRARY=ON -DCMAKE_INSTALL_PREFIX="$PREFIX" -DCMAKE_INSTALL_LIBDIR=lib >"$W/mbedtls-cmake.log" 2>&1
	cmake --build "$W/mbedtls-build" --parallel 16 >"$W/mbedtls-build.log" 2>&1 || { tail -30 "$W/mbedtls-build.log"; exit 1; }
	cmake --install "$W/mbedtls-build" >/dev/null
	cp "$HERE/config/lux_tls_user.h" "$HERE/config/lux_crypto_user.h" "$PREFIX/include/"
fi

if [ ! -f "$PREFIX/lib/libcurl.a" ]; then
	rm -rf "$W/curl-8.23.0" "$W/curl-build"
	tar -C "$W" -xf "$DL/curl-8.23.0.tar.xz"
	set --
	for o in DICT FILE FTP GOPHER IMAP IPFS LDAP LDAPS MQTT POP3 RTSP SMB SMTP TELNET TFTP WEBSOCKETS \
		COOKIES ALTSVC HSTS NETRC DOH PROXY HTTP_AUTH BASIC_AUTH BEARER_AUTH DIGEST_AUTH KERBEROS_AUTH \
		NEGOTIATE_AUTH NTLM AWS MIME FORM_API BINDLOCAL VERBOSE_STRINGS PROGRESS_METER SHUFFLE_DNS HEADERS_API; do
		set -- "$@" "-DCURL_DISABLE_$o=ON"
	done
	cmake -S "$W/curl-8.23.0" -B "$W/curl-build" $XC -DCMAKE_BUILD_TYPE=None "-DCMAKE_EXE_LINKER_FLAGS=$LDF" \
		"-DCMAKE_C_FLAGS=$CFLAGS -I$PREFIX/include $CFG" -DCMAKE_INSTALL_PREFIX="$PREFIX" -DCMAKE_INSTALL_LIBDIR=lib \
		-DBUILD_SHARED_LIBS=OFF -DBUILD_STATIC_LIBS=ON -DBUILD_CURL_EXE=OFF -DBUILD_TESTING=OFF \
		-DBUILD_LIBCURL_DOCS=OFF -DBUILD_MISC_DOCS=OFF -DENABLE_CURL_MANUAL=OFF \
		-DCURL_USE_MBEDTLS=ON -DCURL_USE_OPENSSL=OFF -DMBEDTLS_INCLUDE_DIR="$PREFIX/include" \
		-DMBEDTLS_LIBRARY="$PREFIX/lib/libmbedtls.a" -DMBEDX509_LIBRARY="$PREFIX/lib/libmbedx509.a" \
		-DMBEDCRYPTO_LIBRARY="$PREFIX/lib/libtfpsacrypto.a" \
		-DCURL_ZLIB=ON -DZLIB_INCLUDE_DIR="$ZINC" -DZLIB_LIBRARY="$ZLIB" \
		-DCURL_BROTLI=OFF -DCURL_ZSTD=OFF -DCURL_USE_LIBPSL=OFF -DCURL_USE_LIBSSH2=OFF -DCURL_USE_LIBSSH=OFF \
		-DUSE_NGHTTP2=OFF -DUSE_NGTCP2=OFF -DUSE_LIBIDN2=OFF -DUSE_LIBRTMP=OFF -DCURL_USE_GSSAPI=OFF \
		-DENABLE_THREADED_RESOLVER=ON -DENABLE_ARES=OFF -DENABLE_IPV6=ON -DENABLE_UNIX_SOCKETS=OFF \
		-DCURL_CA_BUNDLE=none -DCURL_CA_PATH=none -DCURL_CA_FALLBACK=OFF "$@" >"$W/curl-cmake.log" 2>&1 ||
		{ tail -30 "$W/curl-cmake.log"; exit 1; }
	cmake --build "$W/curl-build" --target libcurl_static --parallel 16 >"$W/curl-build.log" 2>&1 || { tail -30 "$W/curl-build.log"; exit 1; }
	cp "$W/curl-build/lib/libcurl.a" "$PREFIX/lib/"
	rm -rf "$PREFIX/include/curl" && cp -R "$W/curl-8.23.0/include/curl" "$PREFIX/include/"
fi
ls -l "$PREFIX/lib"
