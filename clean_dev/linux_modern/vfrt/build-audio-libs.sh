#!/bin/bash
# Build the audio decoders for the second CPU (24KE: MIPS32 Release 1, no FPU, bare metal, no PIC):
#   faad2 2.11.2 fixed point  -> scratchpad/third_party/dl-faad2/build-scpu/libfaad_scpu.a
#   libopus 1.5.2 fixed point -> scratchpad/third_party/dl-opus/build-scpu/.libs/libopus.a
# Sources are the ones luxplay / luxcastd already use (dl-faad2, dl-opus). glibc headers are only
# parsed, never linked; include/gnu/stubs-o32_soft.h makes them accept -msoft-float.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
TOP=$HERE/../../..
TC=${TC:-$HERE/../toolchain-7x/bin/mipsel-linux-}
TP=$TOP/scratchpad/third_party
SC="-mips32 -EL -msoft-float -mno-abicalls -fno-pic -G0 -O2 -fno-stack-protector -ffunction-sections -fdata-sections -isystem $HERE/include"

# faad2: the definitions of its CMakeLists (FAAD_DEFINES) + FIXED_POINT
F=$TP/dl-faad2
rm -rf "$F/build-scpu" && mkdir -p "$F/build-scpu"
# This core has no FPU and no kernel to emulate one: two init-time spots use double maths through
# REAL_CONST() (its +0.5): replace them with their exact integer equivalents in SCPU-only copies.
mkdir -p "$F/build-scpu/patched"
sed 's|real_t scale = REAL_CONST(4.0/N);|real_t scale = (real_t)(((4 << (REAL_BITS + 1)) + N) / (2 * N)); /* vfrt: = REAL_CONST(4.0/N) */|' \
	"$F/faad2/libfaad/mdct.c" > "$F/build-scpu/patched/mdct.c"
sed 's|REAL_CONST(limTable\[k-1\])|((real_t)limTable[k-1] << REAL_BITS) /* vfrt: = REAL_CONST() */|' \
	"$F/faad2/libfaad/sbr_fbt.c" > "$F/build-scpu/patched/sbr_fbt.c"
grep -q "vfrt: = REAL_CONST(4.0/N)" "$F/build-scpu/patched/mdct.c" && grep -q "vfrt: = REAL_CONST()" "$F/build-scpu/patched/sbr_fbt.c"
for f in "$F"/faad2/libfaad/*.c; do
	case "$(basename "$f")" in mdct.c|sbr_fbt.c) f="$F/build-scpu/patched/$(basename "$f")";; esac
	"${TC}gcc" $SC -DHAVE_INTTYPES_H=1 -DHAVE_MEMCPY=1 -DHAVE_STRING_H=1 -DHAVE_STRINGS_H=1 -DHAVE_SYS_STAT_H=1 \
		-DHAVE_SYS_TYPES_H=1 '-DPACKAGE_VERSION="2.11.2"' -DAPPLY_DRC -DFIXED_POINT -DNDEBUG \
		-I"$F/faad2/include" -I"$F/faad2/libfaad" -c -o "$F/build-scpu/$(basename "$f" .c).o" "$f"
done
"${TC}ar" rcs "$F/build-scpu/libfaad_scpu.a" "$F"/build-scpu/*.o
if "${TC}nm" "$F/build-scpu/libfaad_scpu.a" | grep -qE " U __[a-z]+[sd]f[0-9]?$"; then
	echo "faad2 for the SCPU still uses floating point:"; "${TC}nm" -A "$F/build-scpu/libfaad_scpu.a" | grep -E " U __[a-z]+[sd]f"; exit 1
fi

# libopus: the 74Kc build's configure (fixed point, no float API, no DRED/deep PLC), other CFLAGS
O=$TP/dl-opus
if [ ! -f "$O/build-scpu/Makefile" ]; then
	mkdir -p "$O/build-scpu" && cd "$O/build-scpu"
	"$O/opus-1.5.2/configure" --host=mipsel-linux CC="${TC}gcc" AR="${TC}ar" RANLIB="${TC}ranlib" CFLAGS="-O2 -march=74kc" \
		--enable-fixed-point --disable-float-api --disable-shared --enable-static --disable-extra-programs \
		--disable-doc --disable-dred --disable-deep-plc > configure.log
fi
cd "$O/build-scpu" && make clean > /dev/null && make -j16 CFLAGS="$SC" libopus.la > make.log
ls -la "$F/build-scpu/libfaad_scpu.a" "$O/build-scpu/.libs/libopus.a"
