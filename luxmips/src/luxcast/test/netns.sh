#!/bin/sh
# The phone page advertises the receiver's LAN address. Give the simulated
# projector a private WLAN with no peer and no default route.
exec unshare -Urn sh -ec '
    ip link set lo up
    ip link add wlan0 type dummy
    ip addr add 192.0.2.10/32 dev wlan0
    ip link set wlan0 up
    export no_proxy="*" NO_PROXY="*"
    exec "$@"
' sh "$@"
