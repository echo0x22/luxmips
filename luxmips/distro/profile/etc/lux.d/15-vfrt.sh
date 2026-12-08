#!/bin/sh
# Second CPU (SCPU, 594 MHz): start our firmware vfrt on it, so programs find a ready
# coprocessor (libvfrt.h: jobs, own kernels). The loader's avp.uImage launcher leaves the SCPU
# in a boot loop; vfrt-load patches that loop into our stage 0 without a reset (a reset start
# hung the core 1 time in 2). Fast, never blocks the boot; off with /etc/vfrt.disable.
[ -e /etc/vfrt.disable ] && exit 0
L=/usr/local/bin/vfrt-load
D=/usr/lib/vfrt
[ -x "$L" ] && [ -f "$D/stage0.bin" ] && [ -f "$D/vfrt.bin" ] || exit 0
# rcS starts this early in the background and the lux.d pass runs it again: one start only.
mkdir /run/vfrt.lock 2>/dev/null || { echo "vfrt: second CPU already started ($(head -1 /run/vfrt.log 2>/dev/null))"; exit 0; }
if "$L" start "$D/stage0.bin" "$D/vfrt.bin" > /run/vfrt.log 2>&1; then
	echo "vfrt: second CPU running ($(head -1 /run/vfrt.log))"
else
	rmdir /run/vfrt.lock 2>/dev/null	# not started: a later pass may try again
	echo "vfrt: second CPU not started (see /run/vfrt.log)"
fi
exit 0
