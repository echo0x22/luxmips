#!/bin/sh
# Build hc16xx-hdmirx.ko against the running drm1 kernel tree and the host trace test.
set -e
here=$(cd "$(dirname "$0")" && pwd)
lm=$here/..
KDIR=${KDIR:-$lm/worktrees/linux-7.4-rc5}
export PATH=$lm/toolchain-7x/bin:$PATH
make -C "$KDIR" ARCH=mips CROSS_COMPILE=mipsel-linux- M="$here" modules
cc -O1 -Wall -Wextra -o "$here/tests/host_trace" "$here/tests/host_trace.c" "$here/hdmirx_core.c"
audio_test=$(mktemp)
trap 'rm -f "$audio_test"' EXIT
cc -O1 -Wall -Wextra -o "$audio_test" "$here/tests/audio.c" "$here/hdmirx_core.c"
"$audio_test"
python3 "$here/tests/audio_fifo.py"
cc -O1 -Wall -Wextra -Werror -o "$audio_test" "$here/tests/reoffer.c"
"$audio_test"
cc -O1 -Wall -Wextra -Werror -o "$audio_test" "$here/tests/present.c"
"$audio_test"
python3 "$here/tests/teardown.py"
python3 "$here/tests/md_capture.py"
python3 "$here/tests/ddr.py"
# vendor-trace comparison of the VIN guard, interrupt and busy stop (Unicorn, ~25 s; SKIPs without the vendor ELF)
[ "${VENDOR_TRACE:-1}" = 0 ] || python3 "$here/tests/vin_guard.py" --host-trace "$here/tests/host_trace"
