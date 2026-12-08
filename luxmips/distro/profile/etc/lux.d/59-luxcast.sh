#!/bin/sh
# Cast receiver: luxcastd (luxmips/src/luxcast). Laptops (scripts/luxcast) and phones (the LuxCast
# app, or ScreenStream via the page on port 7380) cast to the projector after pairing with a PIN
# shown on the screen; state for the home menu's Cast screen in /run/luxcast.state.
# Settings: /etc/luxcast.conf (name=, pairing=idle|always|off, latency=auto|MS, sync=1|0).
# Restarted after a crash, at most 5 times. Not at boot: touch /etc/luxcast.disable
[ -x /usr/local/bin/luxcastd ] || exit 0
[ -e /etc/luxcast.disable ] && { echo "luxcast: disabled (/etc/luxcast.disable)"; exit 0; }
pidof luxcastd >/dev/null && { echo "luxcast: already running"; exit 0; }
# Detach completely: rcS reads our output through a pipe and waits for it to close.
(setsid sh -c 'n=0
	while [ $n -lt 5 ]; do
		/usr/local/bin/luxcastd -f && break
		n=$((n + 1)); sleep 3
	done' </dev/null >>/run/luxcast.log 2>&1 &)
echo "luxcast: started (log /run/luxcast.log)"
exit 0
