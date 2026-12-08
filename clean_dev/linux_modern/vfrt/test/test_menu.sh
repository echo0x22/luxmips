#!/bin/bash
# The SCPU menu kernels (kernels_menu.c) against soft.c's math and the plane layout: built exactly
# as for the SCPU and run under qemu-mipsel (74Kf model: the harness links glibc, which is MIPS32
# R2; `make r1-check` covers the instruction set of the real image), then once natively.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); V=$HERE/..; TC=${TC:-$V/../toolchain-7x/bin/mipsel-linux-}
W=${W:-$(mktemp -d)}
SC="-mips32 -EL -msoft-float -mno-abicalls -fno-pic -G0 -O2 -fno-stack-protector -Wall -Wextra -isystem $V/include"
"${TC}gcc" $SC -DVFRT_TEST -I"$V" -c -o "$W/km.o" "$V/kernels_menu.c"
"${TC}gcc" -O2 -static -o "$W/menu_test" "$HERE/menu_test.c" "$W/km.o" 2>&1 | grep -v "uses -m.*-float" || true
echo "== MIPS (qemu-mipsel)"
qemu-mipsel -cpu 74Kf "$W/menu_test"
echo "== host"
gcc -O2 -Wall -Wextra -DVFRT_TEST -I"$V" -o "$W/menu_test_host" "$HERE/menu_test.c" "$V/kernels_menu.c"
"$W/menu_test_host"
