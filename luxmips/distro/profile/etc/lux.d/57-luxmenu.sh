#!/bin/sh
# rcS starts LuxMenu after mdev. It runs the visual handoff on its own VT.
# Apps > System > Console shows tty1; INPUT brings the menu back.
# Not at boot: touch /etc/luxmenu.disable, or put luxmenu=0 on the kernel command line.
[ -x /usr/local/bin/luxmenud ] && [ -x /usr/local/bin/luxmenu ] || exit 0
[ -e /etc/luxmenu.disable ] && { echo "luxmenu: disabled (/etc/luxmenu.disable)"; exit 0; }
grep -qw 'luxmenu=0' /proc/cmdline 2>/dev/null && { echo "luxmenu: off (kernel command line)"; exit 0; }
pidof luxmenud >/dev/null && { echo "luxmenu: already running (started early)"; exit 0; }
if [ "${1:-}" = --early ] && [ ! -e /run/lux-sound.ready ]; then	# the intro's chime: sound in the background
	( peak=8192; intro_sound=1; [ -r /etc/lux-audio.conf ] && . /etc/lux-audio.conf	# (as 54-audio.sh)
	  { [ -e /dev/snd/pcmC0D0p ] || modprobe snd-vf320 peak="$peak" 2>/dev/null; } && { [ ! -x /usr/local/bin/luxvol ] ||
		/usr/local/bin/luxvol --apply >/dev/null 2>&1; } &&
		: > /run/lux-sound.ready ) </dev/null >/dev/null 2>&1 &	# (the menu chimes after this: mute applied)
fi
if [ ! -e /dev/fb0 ] && [ "${1:-}" = --early ]; then	# from rcS, before 50-display.sh
	modprobe hc16xx_fb 2>/dev/null
	i=0
	while [ ! -e /dev/fb0 ] && [ $i -lt 20 ]; do sleep 0.05; i=$((i + 1)); done	# (mdev makes the node)
fi
[ -e /dev/fb0 ] || { echo "luxmenu: no framebuffer"; exit 0; }
# Optional user-replaceable OS boot animation (/usr/share/luxmips/boot-custom.lxa or /mnt/vfboot/boot.lxa).
if [ "${1:-}" = --early ] && [ -x /usr/local/bin/luxanim ]; then
	for c in /usr/share/luxmips/boot-custom.lxa /mnt/vfboot/boot.lxa; do
		if [ -r "$c" ]; then
			w="${c%.lxa}.wav"
			# its sound: only once the driver is loaded and the saved volume and mute are applied (above)
			[ -r "$w" ] && [ -x /usr/local/bin/vf-play ] && ( i=0
				while [ ! -e /run/lux-sound.ready ] && [ $i -lt 40 ]; do sleep 0.05; i=$((i + 1)); done
				[ -e /run/lux-sound.ready ] && exec /usr/local/bin/vf-play "$w" ) </dev/null >/dev/null 2>&1 &
			/usr/local/bin/luxanim "$c" >/dev/null 2>&1 && export LUXMENU_FAST_INTRO=1
			break
		fi
	done
fi
# Detach completely: rcS reads our output through a pipe and waits for it to close.
: > /run/luxmenu.intro			# the first luxmenud plays the boot intro (and deletes this)
(setsid /usr/local/bin/luxmenu --daemon </dev/null >>/run/luxmenu.log 2>&1 &)
echo "luxmenu: started (log /run/luxmenu.log)"
exit 0
