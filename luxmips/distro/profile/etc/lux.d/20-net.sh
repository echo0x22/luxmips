#!/bin/sh
# LuxMIPS WiFi: rtl8733bu module -> wpa_supplicant -> udhcpc.
KVER=$(uname -r)
KO=/lib/modules/$KVER/extra/8733bu.ko

network_worker() {
	if ! grep -q '^8733bu ' /proc/modules 2>/dev/null; then
		if modprobe 8733bu 2>/dev/null; then
			echo "8733bu loaded for $KVER"
		elif [ -f "$KO" ] && insmod "$KO"; then
			echo "8733bu loaded for $KVER"
		else
			echo "no loadable 8733bu.ko for $KVER — WiFi off"
			return
		fi
	fi

	# Module probing and the netdev wait are detached from the ordered boot path.
	i=0
	while [ $i -lt 20 ]; do
		[ -d /sys/class/net/wlan0 ] && break
		sleep 0.5; i=$((i + 1))
	done
	[ -d /sys/class/net/wlan0 ] || { echo "wlan0 never appeared"; return; }

	# rcS dispatches this script early and the lux.d pass runs it again: one DHCP client only
	# (a second one starts with "deconfig" and flushes the address the first one set).
	if [ -s /run/udhcpc.wlan0.pid ] && kill -0 "$(cat /run/udhcpc.wlan0.pid)" 2>/dev/null; then
		echo "wlan0 already set up (udhcpc running)"
		return
	fi

	ip link set wlan0 up
	mkdir -p /run/wpa_supplicant
	# -s: its link events (disconnects, authentication, scans) go to syslog, for the Wi-Fi stall
	# reports. Only when this build lists -s: an unknown option would keep it from starting at all.
	log=
	wpa_supplicant -h 2>&1 | grep -q -- '-s = log output to syslog' && log=-s
	wpa_supplicant -B $log -Dnl80211 -iwlan0 -c/etc/wpa_supplicant.conf \
		-P /run/wpa_supplicant.pid 2>/dev/null && echo "wpa_supplicant up${log:+ (log: syslog)}"
	# -f keeps this child alive for retries/renewal, -S logs via syslog.
	udhcpc -f -S -i wlan0 -s /etc/lux.d/udhcpc.script -p /run/udhcpc.wlan0.pid \
		</dev/null >/dev/null 2>&1 &
	echo $! > /run/udhcpc.wlan0.pid	# now, not when udhcpc gets to it: the next pass must see it
	echo "udhcpc dispatched (async; log: /var/log/messages)"
}

if mkdir /run/lux-net.lock 2>/dev/null; then
	(
		trap 'rmdir /run/lux-net.lock 2>/dev/null' EXIT INT TERM
		network_worker
	) </dev/null >/run/lux-net.log 2>&1 &
	echo "WiFi setup dispatched (async; log: /run/lux-net.log)"
else
	echo "WiFi setup worker already pending"
fi
