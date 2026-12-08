#!/bin/sh
# LuxMIPS time sync — the board has no RTC (boots in 1970) and no TLS, so:
# clock from an HTTP Date: header (plain http, port 80, via busybox wget -S).
# Runs detached so boot never waits on the network.
# Close rcS's logging pipe in the child; '&' alone leaves its reader waiting.
(
	i=0
	while [ $i -lt 45 ]; do
		ip route 2>/dev/null | grep -q ^default && break
		sleep 2; i=$((i + 1))
	done
	for host in google.com cloudflare.com example.com; do
		d=$(wget -S -q -O /dev/null "http://$host" 2>&1 |
			sed -n 's/^ *[Dd]ate: //p' | head -1)
		[ -n "$d" ] || continue
		date -u -D '%a, %d %b %Y %H:%M:%S' -s "${d% GMT}" >/dev/null 2>&1 &&
			{ echo "time set from $host: $(date -u)" > /run/lux-timesync; break; }
	done
) </dev/null >/run/lux-timesync.log 2>&1 &
echo "timesync dispatched (async)"
