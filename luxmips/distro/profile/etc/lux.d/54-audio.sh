#!/bin/sh
# Speaker audio: load the SoC I2SO/SPO PCM driver before the boot visuals so the
# intro can have sound. Nothing is played here.
# peak = full-scale ceiling of the driver's software limiter (1..32767). The
# amplifier is very loud at full scale; 8192 leaves "PCM Playback Volume" 100
# at a normal listening level. Override in /etc/lux-audio.conf (peak=, intro_sound=0).
# Playback: vf-play FILE.wav   (handles the AC6955F mute/source commands)
peak=8192
[ -r /etc/lux-audio.conf ] && . /etc/lux-audio.conf
modprobe snd-vf320 peak="$peak" 2>/dev/null || echo 'LuxMIPS: audio driver not loaded'
# The amplifier's enable line (T05: GPIO bank 3 bit 5, output 0x18800354, direction 0x18800358).
# The loader raises it when it plays its boot chime; with the chime muted or skipped nothing
# else did (Safe Mode was silent for that reason, 2026-12-07). Raise it here as well.
if o=$(devmem 0x18800354 32 2>/dev/null) && d=$(devmem 0x18800358 32 2>/dev/null); then
	devmem 0x18800354 32 $(( o | 0x20 )) 2>/dev/null && devmem 0x18800358 32 $(( d | 0x20 )) 2>/dev/null
fi
# System volume (luxvol): the remembered level, then the daemon that follows the remote's
# VOL+/VOL-/MUTE keys. Apps that need those keys grab the remote and offer volume themselves.
if [ -x /usr/local/bin/luxvol ]; then
	/usr/local/bin/luxvol --apply >/dev/null 2>&1
	(setsid /usr/local/bin/luxvol --daemon >/dev/null 2>&1 </dev/null &)
fi
exit 0
