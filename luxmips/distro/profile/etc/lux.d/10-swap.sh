#!/bin/sh
# LuxMIPS tiered swap: zram(96M, prio 100) -> raw sda2 LUXSWAP (prio 10).
# Keep fast zram in the ordered boot path; dispatch slow USB swap separately.

swap_active() {
	grep -q "^$1[[:space:]]" /proc/swaps 2>/dev/null
}

ZRAM_DEV=/dev/zram0
ZRAM_SYS=/sys/block/zram0
ZRAM_SIZE=$((96 * 1024 * 1024))

if swap_active "$ZRAM_DEV"; then
	echo "zram swap already active"
else
	[ -e "$ZRAM_SYS" ] || modprobe zram 2>/dev/null
	if [ -e "$ZRAM_SYS" ]; then
		# The kernel is built with forced LZO and defaults to lzo-rle. Preserve
		# that default; comp_algorithm cannot be changed after initialization.
		disksize=$(cat "$ZRAM_SYS/disksize" 2>/dev/null)
		if [ "${disksize:-0}" = 0 ]; then
			echo "$ZRAM_SIZE" > "$ZRAM_SYS/disksize" 2>/dev/null
		fi
		if mkswap "$ZRAM_DEV" >/dev/null 2>&1 &&
			swapon -p 100 "$ZRAM_DEV" 2>/dev/null; then
			echo "zram swap 96M (prio 100)"
		else
			echo "zram swap activation failed"
		fi
	fi
fi

# Raw USB swap is overflow capacity and must not hold rcS or its logging pipe.
# Under the stick guard (luxstick) the partition is reached through its device-mapper device,
# which waits instead of failing while the stick is away.
SWAP_DEV=/dev/sda2
[ ! -b /dev/lux/swap ] || SWAP_DEV=$(readlink -f /dev/lux/swap)
if swap_active "$SWAP_DEV"; then
	echo "sda2 raw swap already active"
elif [ -b "$SWAP_DEV" ] || [ -e /sys/class/block/sda2 ]; then
	if mkdir /run/lux-swap.lock 2>/dev/null; then
		(
			trap 'rmdir /run/lux-swap.lock 2>/dev/null' EXIT INT TERM
			if swap_active "$SWAP_DEV"; then
				echo "sda2 raw swap already active"
			elif swapon -p 10 "$SWAP_DEV"; then
				echo "sda2 raw swap active (prio 10, $SWAP_DEV)"
			else
				rc=$?
				echo "sda2 raw swap activation failed (rc=$rc, $SWAP_DEV)"
			fi
		) </dev/null >/run/lux-swap.log 2>&1 &
		echo "sda2 raw swap dispatched (async; log: /run/lux-swap.log)"
	else
		echo "sda2 raw swap worker already pending"
	fi
fi
