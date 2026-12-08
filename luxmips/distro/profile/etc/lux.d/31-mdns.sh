#!/bin/sh
# mDNS: answer "<hostname>.local" (luxmips.local) with wlan0's current address, so the laptop can
# `ssh root@luxmips.local` whatever DHCP hands out. Tiny own responder, detached.
[ -x /usr/local/bin/luxmdns ] || exit 0
pidof luxmdns >/dev/null || (setsid /usr/local/bin/luxmdns </dev/null >/dev/null 2>&1 &)
echo "mdns: $(hostname).local"
