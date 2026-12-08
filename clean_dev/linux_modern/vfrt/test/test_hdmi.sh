#!/bin/sh
set -eu
here=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
v=$here/..
tc=${TC:-$v/../toolchain-7x/bin/mipsel-linux-}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
gcc -std=gnu11 -Wall -Wextra -O2 -DVFRT_TEST "$v/kernels_hdmi.c" "$here/hdmi_test.c" -o "$tmp/native"
"$tmp/native"
"${tc}gcc" -O2 -mips32 -msoft-float -mno-abicalls -fno-pic -G0 -ffreestanding -fno-builtin -isystem "$v/include" -DVFRT_TEST -c "$v/kernels_hdmi.c" -o "$tmp/flip.o"
"${tc}gcc" -static -O2 "$tmp/flip.o" "$here/hdmi_test.c" -o "$tmp/mips"
qemu-mipsel-static -cpu 74Kf "$tmp/mips"
gcc -pthread -O2 "$here/hdmi_client_test.c" -o "$tmp/ring"
"${tc}gcc" -pthread -static -O2 "$here/hdmi_client_test.c" -o "$tmp/ring-mips"
mkdir "$tmp/x86" "$tmp/mips-dir"
(cd "$tmp/x86" && "$tmp/ring")
(cd "$tmp/mips-dir" && qemu-mipsel-static -cpu 74Kf "$tmp/ring-mips")
