#!/bin/sh
# Memory tuning for 64 MB with zram swap first (docs/linux/WIFI_STALL_2026-11-23.md §4). Under
# memory pressure these make the kernel read less back from the USB stick: swappiness 100 sends
# anonymous pages to zram (RAM) rather than dropping file pages that later refault from the stick;
# watermark_boost_factor 0 stops the extra reclaim bursts after fragmentation events (each evicts
# up to ~4 MB of clean file pages). They do not touch the Wi-Fi stall's trigger (sending while the
# stick is read). Revert: remove this file, then
#   echo 60 > /proc/sys/vm/swappiness; echo 15000 > /proc/sys/vm/watermark_boost_factor
for kv in swappiness=100 watermark_boost_factor=0; do
	f=/proc/sys/vm/${kv%%=*}
	[ -w "$f" ] && echo "${kv#*=}" > "$f" && echo "vm.${kv%%=*} = ${kv#*=}"
done
exit 0
