#!/bin/bash
# The vf320 surface's input-device handling on the laptop (tests/vf320_input_test.c: fake evdev
# devices, a device unplugged twice, no descriptor may leak). Needs the libnsfb headers that
# ./build.sh fetch unpacks into build/src/netsurf-all.
set -euo pipefail
HERE=$(cd "$(dirname "$0")/.." && pwd)
B=$HERE/build
NSFB=$B/src/netsurf-all/libnsfb
mkdir -p "$B/tests"
gcc -O1 -g -Wall -Wextra -Wno-format-truncation -fsanitize=address,undefined -I"$NSFB/include" -I"$NSFB/src" \
	-o "$B/tests/vf320_input_test" "$HERE/tests/vf320_input_test.c"
"$B/tests/vf320_input_test" 2>&1 | grep -v '^vf320: input '
