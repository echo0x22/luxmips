#!/bin/sh
# Infrared remote: the receiver (DT node hichip,hc16xx-irc at 0x18818100, IRQ 19) needs pad
# GPIO_L_14 in function 1, which the vendor firmware sets through pinctrl (golden DT
# pctl_irc); Linux has no pinctrl provider for this SoC yet, so set the mux byte directly.
# The remote speaks NEC; keymap rc-vf320 (golden-port/kernel/rc-vf320.c).
# Off the boot path (the menu picks the remote up when it appears): the modules load in the
# background; log /run/lux-remote.log.
[ -d /proc/device-tree/soc/ir-receiver@18818100 ] || exit 0
(
	devmem 0x188004ae 8 1		# PINMUXL (0x188004a0, hc16xx peripherals.ld) + pad 14
	modprobe evdev 2>/dev/null	# not built into the drm1 kernel; extra/evdev.ko
	modprobe rc-vf320 2>/dev/null
	modprobe ir-nec-decoder 2>/dev/null
	modprobe hc16xx-ir || { echo "remote: driver failed"; exit 0; }
	for p in /sys/class/rc/rc*/protocols; do [ -w "$p" ] && echo +nec > "$p"; done
	echo "remote: $(grep -l 'hc16xx\|HiChip\|IR' /sys/class/rc/rc*/input*/name 2>/dev/null | head -1)"
) </dev/null >/run/lux-remote.log 2>&1 &
echo "remote: dispatched (async; log /run/lux-remote.log)"
