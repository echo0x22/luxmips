#!/bin/sh
# p2p-guard.sh [SECONDS] [PING_TARGET] - safety net for Wi-Fi Direct experiments on the VF320.
# The confirmation (touched over SSH from the laptop) is what proves INBOUND traffic still works:
# starting the p2p0 supplicant has cut inbound traffic for ~90 s while the projector still reached
# the gateway itself, so keep SECONDS short (45) and confirm every 10 s.
#
# Wi-Fi is the only network path to the projector. While this runs, Wi-Fi Direct is ended
# (luxmiracast stopped, the p2p0 wpa_supplicant killed, p2p0 down) when
#   - SECONDS (default 120) pass without /run/luxmiracast/guard-ok being touched again, or
#   - PING_TARGET (default: the wlan0 gateway) does not answer for 20 s.
# If PING_TARGET still does not answer 30 s after that, wlan0's own wpa_supplicant and udhcpc
# are restarted exactly like /etc/lux.d/20-net.sh starts them. wlan0's configuration is never
# changed. Start it detached:  setsid /root/mc/p2p-guard.sh 180 >/dev/null 2>&1 &
T=${1:-120}
TARGET=${2:-$(ip route | awk '/^default/ {print $3; exit}')}
OK=/run/luxmiracast/guard-ok
mkdir -p /run/luxmiracast
touch $OK
echo $$ > /run/luxmiracast/guard.pid
log() { logger -t p2p-guard "$*"; echo "$(date +%T) $*" >> /run/luxmiracast/guard.log; }

stop_p2p() {
	pkill -INT -x luxmiracast
	sleep 2
	pkill -KILL -x luxmiracast
	for p in $(pgrep -f "wpa_supplicant.*p2p0"); do kill $p; done
	sleep 1
	for p in $(pgrep -f "wpa_supplicant.*p2p0"); do kill -9 $p; done
	ip addr flush dev p2p0 2>/dev/null
	ip link set p2p0 down 2>/dev/null
}

restore_station() {
	[ -f /run/wpa_supplicant.pid ] && kill "$(cat /run/wpa_supplicant.pid)" 2>/dev/null
	[ -f /run/udhcpc.wlan0.pid ] && kill "$(cat /run/udhcpc.wlan0.pid)" 2>/dev/null
	sleep 1
	ip link set wlan0 up
	mkdir -p /run/wpa_supplicant
	wpa_supplicant -B -Dnl80211 -iwlan0 -c/etc/wpa_supplicant.conf -P /run/wpa_supplicant.pid
	udhcpc -f -S -i wlan0 -s /etc/lux.d/udhcpc.script -p /run/udhcpc.wlan0.pid </dev/null >/dev/null 2>&1 &
}

log "armed: ${T}s, target $TARGET"
fail=0
while :; do
	sleep 5
	age=$(( $(date +%s) - $(stat -c %Y $OK 2>/dev/null || echo 0) ))
	if ping -c 1 -W 2 "$TARGET" >/dev/null 2>&1; then fail=0; else fail=$((fail + 5)); fi
	[ -f /run/luxmiracast/guard-stop ] && { rm -f /run/luxmiracast/guard-stop; log "disarmed"; exit 0; }
	if [ $age -gt "$T" ] || [ $fail -ge 20 ]; then
		log "ending Wi-Fi Direct (confirmation age ${age}s, ping failing ${fail}s)"
		stop_p2p
		n=0
		while [ $n -lt 10 ]; do
			ping -c 1 -W 2 "$TARGET" >/dev/null 2>&1 && { log "link fine"; exit 0; }
			n=$((n + 1)); sleep 1
		done
		log "no link after stopping Wi-Fi Direct: restarting the station"
		restore_station
		exit 0
	fi
done
