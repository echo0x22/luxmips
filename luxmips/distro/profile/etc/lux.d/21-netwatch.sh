#!/bin/sh
# Wi-Fi watchdog (/usr/local/sbin/lux-netwatch): saves the kernel log of a network drop to
# /var/log/netwatch/ and tries to restore the network. Off: touch /etc/lux-netwatch.disable
[ -x /usr/local/sbin/lux-netwatch ] && [ ! -e /etc/lux-netwatch.disable ] || exit 0
pidof lux-netwatch >/dev/null ||
	(setsid nice -n 19 /usr/local/sbin/lux-netwatch </dev/null >/dev/null 2>&1 &)
exit 0
