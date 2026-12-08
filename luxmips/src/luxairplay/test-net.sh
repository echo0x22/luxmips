#!/bin/sh
# Private virtual WLAN. The mDNS group needs an outbound route on wlan0.
exec unshare -Urn sh -ec '
    ip link set lo up
    ip link add wlan0 type dummy
    ip addr add 192.0.2.10/24 dev wlan0
    ip link set wlan0 multicast on up
    ip route add 224.0.0.0/4 dev wlan0
    exec "$@"
' sh "$@"
