#!/bin/sh
# LuxTerm: SSH sessions mirrored on the wall (Apps > System > Terminal). luxtermd keeps one
# terminal emulator per mirrored login (interactive SSH logins go through
# /usr/share/luxterm/login.sh, sourced by /etc/profile) and draws them when the Terminal app
# (luxterm) is opened. Restarted after a crash, at most 5 times; a clean stop (SIGTERM) stays.
# Not at boot, and no mirroring: touch /etc/luxterm.disable
[ -x /usr/local/bin/luxtermd ] || exit 0
[ -e /etc/luxterm.disable ] && { echo "luxterm: disabled (/etc/luxterm.disable)"; exit 0; }
pidof luxtermd >/dev/null && { echo "luxterm: already running"; exit 0; }
# Detach completely: rcS reads our output through a pipe and waits for it to close.
(setsid sh -c 'n=0
	while [ $n -lt 5 ]; do
		/usr/local/bin/luxtermd && break
		n=$((n + 1)); sleep 3
	done' </dev/null >>/run/luxterm.log 2>&1 &)
echo "luxterm: started (log /run/luxterm.log)"
exit 0
