#!/bin/sh
# Speaker audio: load the SoC I2SO/SPO PCM driver. Nothing is played here.
# peak = full-scale ceiling of the driver's software limiter (1..32767). The
# amplifier is very loud at full scale; 8192 leaves "PCM Playback Volume" 100
# at a normal listening level. Raise it in /etc/lux-audio.conf if wanted.
# Playback: vf-play FILE.wav   (handles the AC6955F mute/source commands)
peak=8192
[ -r /etc/lux-audio.conf ] && . /etc/lux-audio.conf
( modprobe snd-vf320 peak="$peak" 2>/dev/null || true ) &
