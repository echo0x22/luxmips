#!/bin/sh
# Build Luanti's libraries for the projector: static, soft-float MIPS32r2 (musl.cc mipsel-linux-muslsf),
# installed into $SYSROOT (include/, lib/). Sources were downloaded by `make fetch` into $DEPS.
#   zlib 1.3.1, zstd 1.5.7 (lib only), SQLite 3.50.4 (amalgamation; 64 KiB page cache, no lookaside), libpng 1.6.50,
#   libjpeg-turbo 3.0.4 (decoder for la_jpeg.cpp, plain C),
#   FreeType 2.13.3 (no harfbuzz/brotli/bzip2/png), LuaJIT 2.1 (interpreter + JIT, soft-float,
#   dual-number mode: integers stay integers).
# usage: deps.sh DEPS SYSROOT CROSS     (CROSS = .../bin/mipsel-linux-muslsf-)
set -eu
DEPS=$(realpath "$1"); SYSROOT=$(realpath -m "$2"); CROSS=$3
CC="${CROSS}gcc"; AR="${CROSS}ar"; RANLIB="${CROSS}ranlib"
CFLAGS="-O2 -march=74kc -mtune=74kc -msoft-float -mno-mips16 -fno-pic -mno-shared -ffunction-sections -fdata-sections"
W=$SYSROOT/../deps-build
mkdir -p "$SYSROOT/include" "$SYSROOT/lib" "$W"

unpack() {	# archive dir
	[ -d "$W/$2" ] || (cd "$W" && case "$1" in *.zip) unzip -q "$DEPS/$1";; *) tar xf "$DEPS/$1";; esac)
}

if [ ! -f "$SYSROOT/lib/libz.a" ]; then
	unpack zlib-1.3.1.tar.gz zlib-1.3.1
	(cd "$W/zlib-1.3.1" && CC="$CC" AR="$AR" RANLIB="$RANLIB" CFLAGS="$CFLAGS" ./configure --static --prefix="$SYSROOT" >/dev/null &&
	 make -s -j16 libz.a && make -s install >/dev/null)
fi

if [ ! -f "$SYSROOT/lib/libzstd.a" ]; then
	unpack zstd-1.5.7.tar.gz zstd-1.5.7
	(cd "$W/zstd-1.5.7/lib" && make -s -j16 CC="$CC" AR="$AR" CFLAGS="$CFLAGS -DZSTD_DISABLE_ASM" ZSTD_LEGACY_SUPPORT=0 \
		HAVE_PTHREAD=1 libzstd.a && cp libzstd.a "$SYSROOT/lib/" && cp zstd.h zstd_errors.h zdict.h "$SYSROOT/include/")
fi

if [ ! -f "$SYSROOT/lib/libsqlite3.a" ]; then
	unpack sqlite-amalgamation-3500400.zip sqlite-amalgamation-3500400
	(cd "$W/sqlite-amalgamation-3500400" &&
	 $CC $CFLAGS -DSQLITE_OMIT_LOAD_EXTENSION -DSQLITE_THREADSAFE=1 -DSQLITE_DEFAULT_MEMSTATUS=0 \
		-DSQLITE_OMIT_DEPRECATED -DSQLITE_DEFAULT_CACHE_SIZE=-64 -DSQLITE_DEFAULT_LOOKASIDE=0,0 -c sqlite3.c -o sqlite3.o &&
	 $AR rcs "$SYSROOT/lib/libsqlite3.a" sqlite3.o && cp sqlite3.h sqlite3ext.h "$SYSROOT/include/")
fi

if [ ! -f "$SYSROOT/lib/libpng.a" ]; then
	unpack libpng-1.6.50.tar.gz libpng-1.6.50
	(cd "$W/libpng-1.6.50" && cp scripts/pnglibconf.h.prebuilt pnglibconf.h &&
	 for f in png pngerror pngget pngmem pngpread pngread pngrio pngrtran pngrutil pngset pngtrans pngwio pngwrite pngwtran pngwutil; do
		$CC $CFLAGS -DPNG_ARM_NEON_OPT=0 -DPNG_MIPS_MSA_OPT=0 -DPNG_MIPS_MMI_OPT=0 -I"$SYSROOT/include" -c $f.c -o $f.o; done &&
	 rm -f "$SYSROOT/lib/libpng.a" && $AR rcs "$SYSROOT/lib/libpng.a" *.o &&
	 cp png.h pngconf.h pnglibconf.h "$SYSROOT/include/")
fi

# plain C (no DSP R2 routines): the qemu harnesses run a CPU model without DSP, and a game decodes
# a dozen pictures once
if [ ! -f "$SYSROOT/lib/libjpeg.a" ]; then
	unpack libjpeg-turbo-3.0.4.tar.gz libjpeg-turbo-3.0.4
	(cd "$W/libjpeg-turbo-3.0.4" && rm -rf build-mips && mkdir build-mips && cd build-mips &&
	 cmake .. -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=mipsel -DCMAKE_C_COMPILER="$CC" \
		-DCMAKE_AR="$(command -v "$AR" || echo "$AR")" -DCMAKE_C_FLAGS="$CFLAGS" -DCMAKE_BUILD_TYPE=Release \
		-DCMAKE_EXE_LINKER_FLAGS="-static -no-pie" \
		-DENABLE_SHARED=OFF -DENABLE_STATIC=ON -DWITH_SIMD=OFF -DWITH_TURBOJPEG=OFF -DWITH_JPEG8=OFF >/dev/null &&
	 make -s -j16 jpeg-static >/dev/null && cp libjpeg.a "$SYSROOT/lib/" &&
	 cp jconfig.h ../jpeglib.h ../jmorecfg.h ../jerror.h "$SYSROOT/include/")
fi

if [ ! -f "$SYSROOT/lib/libfreetype.a" ]; then
	unpack freetype-2.13.3.tar.xz freetype-2.13.3
	(cd "$W/freetype-2.13.3" && rm -rf build-mips && mkdir build-mips && cd build-mips &&
	 cmake .. -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=mipsel -DCMAKE_C_COMPILER="$CC" \
		-DCMAKE_AR="$(command -v "$AR" || echo "$AR")" -DCMAKE_C_FLAGS="$CFLAGS" -DCMAKE_BUILD_TYPE=Release \
		-DCMAKE_INSTALL_PREFIX="$SYSROOT" -DBUILD_SHARED_LIBS=OFF \
		-DFT_DISABLE_HARFBUZZ=ON -DFT_DISABLE_BROTLI=ON -DFT_DISABLE_BZIP2=ON -DFT_DISABLE_PNG=ON \
		-DFT_REQUIRE_ZLIB=ON -DZLIB_LIBRARY="$SYSROOT/lib/libz.a" -DZLIB_INCLUDE_DIR="$SYSROOT/include" >/dev/null &&
	 make -s -j16 >/dev/null && make -s install >/dev/null)
fi

if [ ! -f "$SYSROOT/lib/libluajit.a" ]; then
	rm -rf "$W/luajit" && cp -r "$DEPS/luajit" "$W/luajit"
	# HOST_CC must be 32-bit (the VM's layout is the target's); TARGET_SYS=Linux
	(cd "$W/luajit/src" && make -s -j16 HOST_CC="gcc -m32" CROSS="$CROSS" TARGET_SYS=Linux BUILDMODE=static \
		TARGET_CFLAGS="-march=74kc -mtune=74kc -msoft-float -mno-mips16" XCFLAGS="-DLUAJIT_ENABLE_GC64=0" \
		libluajit.a >/dev/null &&
	 cp libluajit.a "$SYSROOT/lib/" && mkdir -p "$SYSROOT/include/luajit-2.1" &&
	 cp lua.h lualib.h lauxlib.h luaconf.h lua.hpp luajit.h "$SYSROOT/include/luajit-2.1/")
fi
ls -l "$SYSROOT/lib"
