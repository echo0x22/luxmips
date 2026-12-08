#!/bin/bash
# luxsurf: NetSurf 3.11 (framebuffer frontend) for the VF320, static MIPS32r2 soft-float (musl).
#
#   ./build.sh fetch      download the pinned sources (sources.lock) and check their sha256
#   ./build.sh deps       zlib, Mbed TLS, curl, libpng, libjpeg-turbo, libwebp, FreeType -> build/sysroot
#   ./build.sh netsurf    NetSurf + its libraries (patched) -> build/nsfb (stripped) and build/nsfb.unstripped
#   ./build.sh adblock    compile the filter lists (lists.lock) -> build/adblock.idx
#   ./build.sh dist       dist/usr/local/lib/luxsurf (binary, resources, fonts, CA bundle, filters) + .app
#   ./build.sh test       compile the lists, run the ad blocker tests (tests/run-adb-tests.sh) and the
#                         input-device test of the vf320 surface (tests/run-input-test.sh)
#   ./build.sh qcount     the qemu instruction-count plugin for tools/qemu-*.sh (build/qcount.so)
#   ./build.sh mkpatch    patches/netsurf-0001-luxsurf.patch from build/src/netsurf-all (after editing it)
#   ./build.sh all        fetch deps netsurf adblock dist
#
# Everything third-party is downloaded to scratchpad/third_party/dl-luxsurf and built under build/.
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
TP=$ROOT/scratchpad/third_party
DL=$TP/dl-luxsurf
B=$HERE/build
SYS=$B/sysroot
MUSL=$TP/dl-toolchain-muslsf/mipsel-linux-muslsf-cross
CROSS=$MUSL/bin/mipsel-linux-muslsf-
JOBS=${JOBS:-$(nproc)}
# soft-float is the toolchain default; said again so nothing can override it. -fno-pic -mno-shared:
# non-PIC abicalls code (direct addressing, links with musl's libc.a). DSP R2 only where a library
# has its own DSP R2 code (libjpeg-turbo, libwebp).
ARCH="-march=74kc -mtune=74kc -msoft-float -mno-mips16 -fno-pic -mno-shared"
OPT=${OPT:--O2}
CFLAGS_T="$OPT $ARCH -ffunction-sections -fdata-sections -fno-ident"

msg() { printf '\n== %s\n' "$*"; }

fetch() {
	mkdir -p "$DL"
	grep -v '^#' "$HERE/sources.lock" | while read -r file sum url _; do
		[ -n "$file" ] || continue
		if [ "$file" = mipsel-linux-muslsf-cross.tgz ]; then
			[ -x "${CROSS}gcc" ] && continue
			d=$TP/dl-toolchain-muslsf
		else
			d=$DL
		fi
		mkdir -p "$d"
		[ -f "$d/$file" ] || { echo "fetch $url"; curl -sSfL --retry 2 -o "$d/$file.part" "$url"; mv "$d/$file.part" "$d/$file"; }
		echo "$sum  $d/$file" | sha256sum -c --quiet - || { echo "checksum mismatch: $d/$file"; exit 1; }
		if [ "$file" = mipsel-linux-muslsf-cross.tgz ]; then tar -C "$d" -xzf "$d/$file"; fi
	done
	echo "sources ok"
}

unpack() {	# unpack TARBALL into build/src (once)
	mkdir -p "$B/src"
	local name=$1 dir=$2
	[ -d "$B/src/$dir" ] || tar -C "$B/src" -xf "$DL/$name"
}

cmake_cross() {	# cmake_cross SRC OBJ extra-args...
	local src=$1 obj=$2
	shift 2
	cmake -S "$src" -B "$obj" -G Ninja -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=mipsel \
		-DCMAKE_C_COMPILER="${CROSS}gcc" -DCMAKE_AR="$(realpath "${CROSS}ar")" -DCMAKE_RANLIB="$(realpath "${CROSS}ranlib")" \
		-DCMAKE_BUILD_TYPE=None -DCMAKE_INSTALL_PREFIX="$SYS" -DCMAKE_INSTALL_LIBDIR=lib \
		-DCMAKE_FIND_ROOT_PATH="$SYS" -DCMAKE_FIND_ROOT_PATH_MODE_PROGRAM=NEVER \
		-DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY \
		-DCMAKE_PREFIX_PATH="$SYS" -DBUILD_SHARED_LIBS=OFF -DCMAKE_EXE_LINKER_FLAGS="-static -no-pie" "$@" >"$obj.cmake.log" 2>&1 || { tail -30 "$obj.cmake.log"; exit 1; }
	cmake --build "$obj" --parallel "$JOBS" >"$obj.build.log" 2>&1 || { tail -30 "$obj.build.log"; exit 1; }
	cmake --install "$obj" >"$obj.install.log" 2>&1
}

deps() {
	mkdir -p "$SYS/lib/pkgconfig" "$SYS/include" "$B/obj"
	local O=$B/obj

	msg zlib
	if [ ! -f "$SYS/lib/libz.a" ]; then
		unpack zlib-1.3.1.tar.gz zlib-1.3.1
		(cd "$B/src/zlib-1.3.1" && make distclean >/dev/null 2>&1 || true
		 CHOST=mipsel-linux CC="${CROSS}gcc" AR="${CROSS}ar" RANLIB="${CROSS}ranlib" CFLAGS="$CFLAGS_T" \
			./configure --static --prefix="$SYS" >"$O/zlib.log" 2>&1 && make -j"$JOBS" libz.a >>"$O/zlib.log" 2>&1 &&
		 make install >>"$O/zlib.log" 2>&1)
	fi

	msg "Mbed TLS 4.1.2 (client-only config: config/lux_*_user.h)"
	if [ ! -f "$SYS/lib/libmbedtls.a" ]; then
		unpack mbedtls-4.1.2.tar.bz2 mbedtls-4.1.2
		cp "$HERE/config/lux_tls_user.h" "$HERE/config/lux_crypto_user.h" "$SYS/include/"
		cmake_cross "$B/src/mbedtls-4.1.2" "$O/mbedtls" -DENABLE_PROGRAMS=OFF -DENABLE_TESTING=OFF \
			-DCMAKE_C_FLAGS="$CFLAGS_T -I$SYS/include -DMBEDTLS_USER_CONFIG_FILE=\\\"lux_tls_user.h\\\" -DTF_PSA_CRYPTO_USER_CONFIG_FILE=\\\"lux_crypto_user.h\\\""
	fi
	local MBX="-I$SYS/include -DMBEDTLS_USER_CONFIG_FILE=\\\"lux_tls_user.h\\\" -DTF_PSA_CRYPTO_USER_CONFIG_FILE=\\\"lux_crypto_user.h\\\""

	msg "curl 8.23.0 (HTTP/HTTPS, Mbed TLS, zlib, threaded resolver)"
	if [ ! -f "$SYS/lib/libcurl.a" ]; then
		unpack curl-8.23.0.tar.xz curl-8.23.0
		for p in "$HERE"/patches/curl-*.patch; do
			[ -f "$p" ] || continue
			[ -f "$B/src/curl-8.23.0/.$(basename "$p")" ] && continue
			patch -s -d "$B/src/curl-8.23.0" -p1 <"$p" && touch "$B/src/curl-8.23.0/.$(basename "$p")"
		done
		local off=()
		for o in DICT FILE FTP GOPHER IMAP IPFS LDAP LDAPS MQTT POP3 RTSP SMB SMTP TELNET TFTP WEBSOCKETS \
			ALTSVC NETRC DOH KERBEROS_AUTH NEGOTIATE_AUTH NTLM AWS BINDLOCAL VERBOSE_STRINGS SHUFFLE_DNS; do
			off+=("-DCURL_DISABLE_$o=ON")
		done
		cmake_cross "$B/src/curl-8.23.0" "$O/curl" "-DCMAKE_C_FLAGS=$CFLAGS_T $MBX" \
			-DBUILD_STATIC_LIBS=ON -DBUILD_CURL_EXE=OFF -DBUILD_TESTING=OFF -DBUILD_LIBCURL_DOCS=OFF \
			-DBUILD_MISC_DOCS=OFF -DENABLE_CURL_MANUAL=OFF -DCURL_USE_MBEDTLS=ON -DCURL_USE_OPENSSL=OFF \
			-DMBEDTLS_INCLUDE_DIR="$SYS/include" -DMBEDTLS_LIBRARY="$SYS/lib/libmbedtls.a" \
			-DMBEDX509_LIBRARY="$SYS/lib/libmbedx509.a" -DMBEDCRYPTO_LIBRARY="$SYS/lib/libtfpsacrypto.a" \
			-DCURL_ZLIB=ON -DZLIB_INCLUDE_DIR="$SYS/include" -DZLIB_LIBRARY="$SYS/lib/libz.a" \
			-DCURL_BROTLI=OFF -DCURL_ZSTD=OFF -DCURL_USE_LIBPSL=OFF -DCURL_USE_LIBSSH2=OFF -DUSE_NGHTTP2=OFF \
			-DUSE_LIBIDN2=OFF -DENABLE_THREADED_RESOLVER=ON -DENABLE_IPV6=ON -DCURL_CA_BUNDLE=none \
			-DCURL_CA_PATH=none -DCURL_DISABLE_INSTALL=OFF "${off[@]}"
		# NetSurf asks pkg-config for libcurl; a static link needs its dependencies spelled out
		cat >"$SYS/lib/pkgconfig/libcurl.pc" <<-EOF
		prefix=$SYS
		Name: libcurl
		Description: curl (static, Mbed TLS)
		Version: 8.23.0
		Libs: -L$SYS/lib -lcurl -lmbedtls -lmbedx509 -ltfpsacrypto -lz -lpthread
		Cflags: -I$SYS/include
		EOF
	fi

	msg libpng
	if [ ! -f "$SYS/lib/libpng.a" ]; then
		unpack libpng-1.6.50.tar.gz libpng-1.6.50
		cmake_cross "$B/src/libpng-1.6.50" "$O/libpng" "-DCMAKE_C_FLAGS=$CFLAGS_T" -DPNG_SHARED=OFF -DPNG_STATIC=ON \
			-DPNG_TESTS=OFF -DPNG_TOOLS=OFF -DPNG_HARDWARE_OPTIMIZATIONS=OFF -DPNG_FRAMEWORK=OFF \
			-DZLIB_INCLUDE_DIR="$SYS/include" -DZLIB_LIBRARY="$SYS/lib/libz.a"
	fi

	msg "libjpeg-turbo (DSP R2 SIMD)"
	if [ ! -f "$SYS/lib/libjpeg.a" ]; then
		unpack libjpeg-turbo-3.0.4.tar.gz libjpeg-turbo-3.0.4
		cmake_cross "$B/src/libjpeg-turbo-3.0.4" "$O/jpeg" "-DCMAKE_C_FLAGS=$CFLAGS_T -mdspr2" \
			-DENABLE_SHARED=OFF -DENABLE_STATIC=ON -DWITH_SIMD=ON -DWITH_TURBOJPEG=OFF -DWITH_JPEG8=OFF
	fi

	msg "libwebp (decoder, MIPS32/DSP R2 code paths)"
	if [ ! -f "$SYS/lib/libwebp.a" ]; then
		unpack libwebp-1.6.0.tar.gz libwebp-1.6.0
		cmake_cross "$B/src/libwebp-1.6.0" "$O/webp" "-DCMAKE_C_FLAGS=$CFLAGS_T -mdspr2" \
			-DWEBP_BUILD_ANIM_UTILS=OFF -DWEBP_BUILD_CWEBP=OFF -DWEBP_BUILD_DWEBP=OFF -DWEBP_BUILD_GIF2WEBP=OFF \
			-DWEBP_BUILD_IMG2WEBP=OFF -DWEBP_BUILD_VWEBP=OFF -DWEBP_BUILD_WEBPINFO=OFF -DWEBP_BUILD_WEBPMUX=OFF \
			-DWEBP_BUILD_EXTRAS=OFF -DWEBP_BUILD_LIBWEBPMUX=OFF -DWEBP_USE_THREAD=OFF -DWEBP_NEAR_LOSSLESS=OFF
	fi

	msg "expat (libdom's XML parser: SVG)"
	if [ ! -f "$SYS/lib/libexpat.a" ]; then
		unpack expat-2.11.0.tar.xz expat-2.11.0
		cmake_cross "$B/src/expat-2.11.0" "$O/expat" "-DCMAKE_C_FLAGS=$CFLAGS_T" -DEXPAT_SHARED_LIBS=OFF \
			-DEXPAT_BUILD_TOOLS=OFF -DEXPAT_BUILD_EXAMPLES=OFF -DEXPAT_BUILD_TESTS=OFF -DEXPAT_BUILD_DOCS=OFF
	fi

	msg "FreeType (TrueType only, no zlib/png/harfbuzz)"
	if [ ! -f "$SYS/lib/libfreetype.a" ]; then
		unpack freetype-2.14.3.tar.xz freetype-2.14.3
		cmake_cross "$B/src/freetype-2.14.3" "$O/freetype" "-DCMAKE_C_FLAGS=$CFLAGS_T" \
			-DFT_DISABLE_ZLIB=ON -DFT_DISABLE_BZIP2=ON -DFT_DISABLE_PNG=ON -DFT_DISABLE_HARFBUZZ=ON \
			-DFT_DISABLE_BROTLI=ON
	fi
	ls -l "$SYS/lib"/*.a
}

# NetSurf's own build: netsurf-all-3.11 copied to build/src/netsurf-all, patches/netsurf-*.patch applied,
# our files dropped in (nsfb/: the VF320 surface; adblock/: the filter engine; frontend/: remote navigation)
ns_tree() {
	local S=$B/src/netsurf-all
	if [ ! -f "$S/.patched" ]; then
		rm -rf "$S"
		mkdir -p "$B/src"
		tar -C "$B/src" -xzf "$DL/netsurf-all-3.11.tar.gz"
		mv "$B/src/netsurf-all-3.11" "$S"
		for p in "$HERE"/patches/netsurf-*.patch; do
			[ -f "$p" ] || continue
			echo "patch $(basename "$p")"
			patch -s -d "$S" -p1 <"$p"
		done
		touch "$S/.patched"
	fi
	# resource and font paths: ${LUXSURF_HOME} first (laptop tests), then the installed place
	cat >"$S/netsurf/Makefile.config" <<-'EOF'
	NETSURF_FB_RESPATH := $${LUXSURF_HOME}/res:/usr/local/lib/luxsurf/res
	NETSURF_FB_FONTPATH := $${LUXSURF_HOME}/fonts:/usr/local/lib/luxsurf/fonts
	EOF
	# our sources are copied every time (edits need no re-patch)
	cp "$HERE/nsfb/vf320.c" "$S/libnsfb/src/surface/vf320.c"
	for f in "$HERE"/core/content/*.[ch] "$HERE"/adblock/adb.[ch] "$HERE"/adblock/adb_format.h; do
		[ -f "$f" ] && cp "$f" "$S/netsurf/content/"
	done
	for f in "$HERE"/core/html/*.[ch]; do [ -f "$f" ] && cp "$f" "$S/netsurf/content/handlers/html/"; done
	for f in "$HERE"/frontend/*.[ch]; do [ -f "$f" ] && cp "$f" "$S/netsurf/frontends/framebuffer/"; done
	cp "$HERE/../luxi18n.h" "$S/netsurf/frontends/framebuffer/"	# the LuxMIPS UI language (lux_nav.c)
	# about:testament: no user name or directory of the build machine in the binary
	sed -i -e 's/^\(\s*\$userinfo{USERNAME} = \).*/\1"luxsurf";/' -e 's/^\(\s*\$userinfo{GECOS} = \).*/\1"";/' \
		-e 's/^my \$qroot = \$root;/my $qroot = "netsurf";/' -e 's/^my \$hostname = \$ENV{HOSTNAME};/my $hostname = "build";/' \
		"$S/netsurf/tools/git-testament.pl"
	rm -f "$S"/netsurf/build/*/testament.h
	true
}

# NetSurf build variables shared by the MIPS and host builds
ns_config() {
	echo TARGET=framebuffer NETSURF_FB_FONTLIB=freetype NETSURF_FB_FRONTEND=vf320 \
		NETSURF_USE_DUKTAPE=YES NETSURF_USE_OPENSSL=NO NETSURF_USE_JPEGXL=NO NETSURF_USE_ROSPRITE=NO \
		NETSURF_USE_NSSVG=YES NETSURF_USE_WEBP=YES NETSURF_USE_PNG=YES NETSURF_USE_BMP=YES NETSURF_USE_GIF=YES \
		NETSURF_USE_VIDEO=NO NETSURF_USE_HARU_PDF=NO NETSURF_LOG_LEVEL=INFO \
		VARIANT=release
}

netsurf() {
	ns_tree
	local S=$B/src/netsurf-all
	msg "NetSurf (framebuffer, vf320 surface) for mipsel"
	rm -f "$S/inst-framebuffer/build-stamp"
	(
		export PATH="$MUSL/bin:$PATH"
		export PKG_CONFIG_LIBDIR="$SYS/lib/pkgconfig:$S/inst-framebuffer/lib/pkgconfig"
		export PKG_CONFIG_PATH=
		# shellcheck disable=SC2046
		# CFLAGS/LDFLAGS through the environment: on the command line they would replace the
		# libraries' own include paths
		export CFLAGS="$CFLAGS_T -I$SYS/include -I$SYS/include/freetype2"
		export LDFLAGS="-static -no-pie -Wl,--gc-sections -L$SYS/lib"
		make -C "$S" -j"$JOBS" HOST=mipsel-linux-muslsf BUILD_CC=cc \
			TARGET=framebuffer NETSURF_CONFIG="$(ns_config) CC=${CROSS}gcc AR=${CROSS}ar" >"$B/netsurf.log" 2>&1 || { grep -n -B3 -A6 "error:\|Error [0-9]\|undefined reference" "$B/netsurf.log" | head -60; tail -5 "$B/netsurf.log"; exit 1; }
	)
	cp "$S/netsurf/nsfb" "$B/nsfb.unstripped"
	"${CROSS}strip" -o "$B/nsfb" "$B/nsfb.unstripped"
	ls -l "$B/nsfb" "$B/nsfb.unstripped"
	"${CROSS}size" "$B/nsfb"
}

# the filter lists (lists.lock, checked) -> build/adblock.idx (+ report, + the generic CSS)
adblock() {
	local L=$DL/lists args=()
	mkdir -p "$L"
	while read -r file sum url _; do
		[ -n "$file" ] || continue
		[ -f "$L/$file" ] || { echo "fetch $url"; curl -sSfL --retry 2 -o "$L/$file.part" "$url"; mv "$L/$file.part" "$L/$file"; }
		echo "$sum  $L/$file" | sha256sum -c --quiet - || { echo "checksum mismatch: $L/$file (tools/update-lists.sh?)"; exit 1; }
		args+=("$L/$file")
	done < <(grep -v '^#' "$HERE/lists.lock")
	python3 -I "$HERE/adblock/compile.py" -o "$B/adblock.idx" --report "$B/adblock-report.json" \
		--css "$B/adblock-generic.css" "${args[@]}" >/dev/null
	python3 -I -c 'import json,sys; r=json.load(open(sys.argv[1])); print("index %d bytes, %d hosts, %d token buckets, %d records" % (r["index_bytes"], r["host_entries"], r["token_entries"], r["records"]))' "$B/adblock-report.json"
}

# dist/: what goes onto the projector (new files only): /usr/local/lib/luxsurf and the .app entry
dist() {
	local L=$HERE/dist/usr/local/lib/luxsurf S=$B/src/netsurf-all/netsurf/frontends/framebuffer/res
	rm -rf "$HERE/dist"
	mkdir -p "$L/res" "$L/fonts" "$L/licences" "$HERE/dist/usr/share/luxmips/apps"
	install -m 755 "$B/nsfb" "$L/nsfb"
	install -m 755 "$HERE/res/luxsurf.sh" "$L/luxsurf"
	for f in Messages default.css quirks.css internal.css welcome.html credits.html licence.html \
		favicon.png netsurf.png; do
		cp -L "$S/$f" "$L/res/$f"
	done
	cp "$HERE/res/Choices" "$HERE/res/SearchEngines" "$L/res/"
	# the start page in every language (start.<code>.html, start.html = English) and the texts of
	# the frontend (on-screen keyboard), /usr/share/luxmips/lang/luxsurf/<code>.lang
	python3 "$HERE/../../tools/luxi18n.py" check "$HERE/lang"
	python3 "$HERE/tools/mkstart.py" "$HERE/lang" "$HERE/res/start.tmpl.html" "$L/res"
	mkdir -p "$HERE/dist/usr/share/luxmips/lang/luxsurf"
	cp "$HERE"/lang/*.lang "$HERE/dist/usr/share/luxmips/lang/luxsurf/"
	cp -L "$S/adblock.css" "$L/res/"		# NetSurf's own (off: block_advertisements:0)
	[ -f "$B/adblock.idx" ] && cp "$B/adblock.idx" "$L/adblock.idx"
	tar -C "$B" -xjf "$DL/dejavu-fonts-ttf-2.37.tar.bz2" dejavu-fonts-ttf-2.37/ttf dejavu-fonts-ttf-2.37/LICENSE
	for f in DejaVuSans DejaVuSans-Bold DejaVuSans-Oblique DejaVuSans-BoldOblique DejaVuSerif DejaVuSerif-Bold \
		DejaVuSansMono DejaVuSansMono-Bold; do
		cp "$B/dejavu-fonts-ttf-2.37/ttf/$f.ttf" "$L/fonts/"
	done
	cp "$B/dejavu-fonts-ttf-2.37/LICENSE" "$L/licences/DejaVu.txt"
	# Inter (the projector menu's face) for sans-serif: static Regular and SemiBold instances of
	# InterVariable.ttf (Inter 4.001, SIL OFL 1.1: res/fonts/ when present, else the build machine's
	# copy, or INTER_TTF), made with fontTools at opsz 14, with Noto Sans Thai and Noto Sans Arabic
	# merged in (NetSurf has one font per face, no fallback)
	INTER_TTF=${INTER_TTF:-$HERE/res/fonts/InterVariable.ttf}
	[ -f "$INTER_TTF" ] || INTER_TTF=/usr/share/fonts/inter/InterVariable.ttf
	python3 "$HERE/tools/instance-inter.py" "$INTER_TTF" "$L/fonts"
	cp "$HERE/res/fonts/OFL-1.1-Inter.txt" "$L/licences/Inter-OFL-1.1.txt"
	cp "$DL/cacert-2026-11-05.pem" "$L/ca-bundle.pem"
	cp "$B/src/netsurf-all/netsurf/COPYING" "$L/licences/NetSurf-GPL-2.0.txt"
	cp "$HERE/LICENCES.md" "$L/licences/" 2>/dev/null || true
	cp "$HERE/res/luxsurf.app" "$HERE/dist/usr/share/luxmips/apps/luxsurf.app"
	# the guard for device measurements (not installed: tools/device-measure.sh uploads it to /root)
	"${CROSS}gcc" -O2 $ARCH -static -no-pie -o "$B/fxguard" "$HERE/../luxbrowser/kiosk/fxguard.c"
	(cd "$HERE/dist" && find usr -type f | sort | xargs sha256sum > "$HERE/dist/SHA256SUMS")
	du -sh "$L" "$L"/*
}

# the patch file from the working tree (after editing build/src/netsurf-all by hand)
mkpatch() {
	local S=$B/src/netsurf-all P=$B/pristine/netsurf-all-3.11
	[ -d "$P" ] || { mkdir -p "$B/pristine"; tar -C "$B/pristine" -xzf "$DL/netsurf-all-3.11.tar.gz"; }
	(cd "$B/src" && diff -ruN --exclude='build-*' --exclude=build --exclude='inst-*' --exclude='*.o' \
		--exclude='*.d' --exclude=.patched --exclude=vf320.c --exclude='lux_*' --exclude='adb.[ch]' --exclude=adb_format.h --exclude=luxi18n.h --exclude=Makefile.config --exclude=nsfb \
		--exclude='*.pc' --exclude='autogenerated*' --exclude=aliases.inc --exclude=entities.inc --exclude=testament.h --exclude='*.orig' --exclude='Messages' \
		../pristine/netsurf-all-3.11 netsurf-all | sed -e 's|^--- \.\./pristine/netsurf-all-3.11/|--- a/|' \
		-e 's|^+++ netsurf-all/|+++ b/|' -e 's|^diff -ruN.*||' -e 's|^\(+++ [^	]*\)	.*|\1|' -e 's|^\(--- [^	]*\)	.*|\1|' | grep -v '^$' ) > "$HERE/patches/netsurf-0001-luxsurf.patch" || true
	grep -c '^+++ ' "$HERE/patches/netsurf-0001-luxsurf.patch"
}

case "${1:-all}" in
fetch) fetch ;;
deps) deps ;;
tree) ns_tree ;;
netsurf) netsurf ;;
adblock) adblock ;;
qcount) gcc -O2 -shared -fPIC $(pkg-config --cflags glib-2.0) -I/usr/include/qemu -o "$B/qcount.so" "$HERE/tools/qcount.c" ;;
dist) dist ;;
test) adblock; "$HERE/tests/run-adb-tests.sh"; "$HERE/tests/run-input-test.sh" ;;
mkpatch) mkpatch ;;
all) fetch; deps; netsurf; adblock; dist ;;
*) echo "usage: $0 fetch|deps|netsurf|adblock|dist|test|qcount|mkpatch|all"; exit 2 ;;
esac
