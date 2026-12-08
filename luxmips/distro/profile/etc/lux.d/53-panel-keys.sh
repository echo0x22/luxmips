#!/bin/sh
# Top-panel SAR ADC key ladder (ADC channel 0 at 0x188184d0) via luxpower panel -> uinput.
# Runs off the boot path; luxmenud notices the new "LuxMIPS panel keys" evdev device via inotify.
[ -x /usr/local/bin/luxpower ] || exit 0
(
	modprobe evdev 2>/dev/null
	modprobe uinput 2>/dev/null
	exec /usr/local/bin/luxpower panel
) </dev/null >/run/lux-panel-keys.log 2>&1 &
echo "panel-keys: dispatched (log /run/lux-panel-keys.log)"
