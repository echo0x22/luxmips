#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# The five libretro cores LuxRetro runs, and the soft-float musl runtime they and luxretro load
# from /usr/lib/luxretro. Upstream sources at the commits the installed cores were built from
# (fetched into scratchpad/third_party/dl-libretro), built with the musl.cc mipsel-linux-muslsf
# toolchain that luxcube's `make fetch` downloads. Output: build/cores/*.so, build/runtime/.
#
#   ./build-cores.sh            all five
#   ./build-cores.sh gpsp ...   only the named ones
set -eu
here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../../.." && pwd)
dl="$top/scratchpad/third_party/dl-libretro"
musl=${MUSL:-$top/scratchpad/third_party/dl-toolchain-muslsf/mipsel-linux-muslsf-cross}
cross="$musl/bin/mipsel-linux-muslsf-"
out="$here/build"
[ -x "${cross}gcc" ] || { echo "build-cores: no ${cross}gcc (run make fetch in luxmips/src/luxcube)" >&2; exit 1; }

# name  repository  commit  make arguments
cores='fceumm libretro-fceumm 77468e568d9fe9c48d684ca911f1a3fe7259fdf7 -f Makefile.libretro platform=unix
snes9x2005 snes9x2005 a79dfe9047e7fec58808aefe48ad2bf499c7af11 platform=unix
gpsp gpsp 5819380c2ffb0900219d700a382ee68c464ebb99 platform=unix HAVE_DYNAREC=0
gambatte gambatte-libretro 138bcbbf311300a271896bf93a76370c72cab339 -f Makefile.libretro platform=unix
picodrive picodrive 1890c2932234c9d30f4cd3851d02228baae8f09e -f Makefile.libretro platform=unix use_sh2drc=0'

mkdir -p "$dl" "$out/cores" "$out/runtime"
echo "$cores" | while read -r name repo commit args; do
	[ $# -eq 0 ] || case " $* " in *" $name "*) ;; *) continue ;; esac
	src="$dl/$repo"
	if [ ! -d "$src/.git" ]; then
		git clone -q "https://github.com/libretro/$repo.git" "$src"
	fi
	git -C "$src" checkout -q -f "$commit"
	git -C "$src" submodule -q update --init		# PicoDrive: Cyclone, libchdr, emu2413, dr_libs, libpicofe
	# gpSP: validate_addr_section_mips() takes the number of tries since this commit; memmap.c
	# still calls it with two arguments
	if [ "$name" = gpsp ]; then
		sed -i 's/validate_addr_section_mips(ptr, size)$/validate_addr_section_mips(ptr, size, 256)/' "$src/memmap.c"
	fi
	echo "== $name ($commit)"
	# shellcheck disable=SC2086
	make -C "$src" $args clean >/dev/null 2>&1 || true
	# shellcheck disable=SC2086
	CC="${cross}gcc" CXX="${cross}g++" AR="${cross}ar" \
	CFLAGS="-march=74kc -msoft-float" CXXFLAGS="-march=74kc -msoft-float" LDFLAGS="-march=74kc -msoft-float" \
		make -C "$src" -j"$(nproc)" $args CC="${cross}gcc" CXX="${cross}g++" AR="${cross}ar"
	"${cross}strip" -o "$out/cores/${name}_libretro.so" "$src/${name}_libretro.so"
done
# the dynamic loader is musl's libc.so itself (the toolchain's ld-musl link points at /lib)
cp "$musl/mipsel-linux-muslsf/lib/libc.so" "$out/runtime/ld-musl-mipsel-sf.so.1"
for f in libgcc_s.so.1 libstdc++.so.6; do
	cp -L "$musl/mipsel-linux-muslsf/lib/$f" "$out/runtime/$f"
done
"${cross}strip" "$out/runtime/libgcc_s.so.1" "$out/runtime/libstdc++.so.6"
ls -l "$out/cores" "$out/runtime"
