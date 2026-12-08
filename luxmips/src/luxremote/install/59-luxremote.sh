#!/bin/sh
# LuxRemote: the phone remote (luxmips/src/luxremote). An HTTP + WebSocket server on port 8320
# that turns a paired phone into the remote, a keyboard and a touchpad (three uinput devices),
# takes videos and photos, and starts apps. Pairing URL (with its token) in /run/luxremote.url;
# `luxremote --qr` prints it as a QR code. Restarted after a crash, at most 5 times; a clean stop
# (SIGTERM) stays. Off: touch /etc/luxremote.disable
[ -x /usr/local/bin/luxremote ] || exit 0
[ -e /etc/luxremote.disable ] && { echo "luxremote: disabled (/etc/luxremote.disable)"; exit 0; }
pidof luxremote >/dev/null && { echo "luxremote: already running"; exit 0; }
# drm1 has no CONFIG_INPUT_UINPUT: out-of-tree module (kmod/ in the source)
[ -e /dev/uinput ] || modprobe uinput 2>/dev/null || insmod /lib/modules/$(uname -r)/extra/uinput.ko 2>/dev/null
# Detach completely: rcS reads our output through a pipe and waits for it to close.
(setsid sh -c 'n=0
	while [ $n -lt 5 ]; do
		/usr/local/bin/luxremote --daemon && break
		n=$((n + 1)); sleep 3
	done' </dev/null >>/run/luxremote.log 2>&1 &)
echo "luxremote: started (log /run/luxremote.log)"
exit 0
