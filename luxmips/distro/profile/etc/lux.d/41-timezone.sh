#!/bin/sh
# LuxMIPS time zone from the public IP: after the network is up, ask
# ip-api.com (plain http; the board has no TLS) for the zone of the address we appear from, then
# install it as /etc/localtime (TZif, read by libc's localtime()) and /etc/TZ (its POSIX rule, the
# file's last line, read by LuxMenu and anything using TZ). Runs detached, never blocks the boot.
# Keep a zone by hand: echo Area/City > /etc/lux-tz.manual (that zone is installed instead).
Z=/usr/share/zoneinfo
(
	tz=
	if [ -s /etc/lux-tz.manual ]; then
		tz=$(head -1 /etc/lux-tz.manual)
	else
		i=0
		while [ $i -lt 45 ]; do
			ip route 2>/dev/null | grep -q ^default && break
			sleep 2; i=$((i + 1))
		done
		for url in "http://ip-api.com/line/?fields=timezone" "http://worldtimeapi.org/api/ip.txt"; do
			t=$(wget -q -T 8 -O - "$url" 2>/dev/null | sed -n 's/^timezone: //p; /^[A-Z][A-Za-z_+-]*\/[A-Za-z_+\/-]*$/p' | head -1)
			[ -n "$t" ] && { tz=$t; break; }
		done
	fi
	case "$tz" in
	*..*|"") echo "timezone: none found, staying with $(cat /etc/timezone 2>/dev/null || echo UTC)"; exit 0 ;;
	esac
	[ -f "$Z/$tz" ] || { echo "timezone: $tz not in $Z"; exit 0; }
	if [ "$(cat /etc/timezone 2>/dev/null)" != "$tz" ] || ! cmp -s "$Z/$tz" /etc/localtime; then
		cp "$Z/$tz" /etc/localtime.new && mv /etc/localtime.new /etc/localtime
		tail -n 1 "$Z/$tz" > /etc/TZ.new && mv /etc/TZ.new /etc/TZ
		echo "$tz" > /etc/timezone
		sync
		echo "timezone: set to $tz ($(cat /etc/TZ)), local time $(date)"
	else
		echo "timezone: $tz (unchanged)"
	fi
) </dev/null >/run/lux-timezone.log 2>&1 &
echo "timezone lookup dispatched (async)"
