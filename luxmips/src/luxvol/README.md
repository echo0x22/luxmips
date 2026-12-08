# luxvol — system volume (2026-11-16)

- 31 levels (`luxvol.h`): 0 silent, 1..25 = -66 dB .. 0 dB (2.75 dB steps), 26..30 = boost to +12 dB.
  The gain is split over snd-vf320's `peak` module parameter (linear, 32768 = unity, now up to
  131072) and the ALSA "PCM Playback Volume" control (squared). Above unity the driver's new soft
  limiter (`audio-port/src/audio_hw.c`, knee at 0.75 FS) keeps the 16-bit output from hard clipping.
  Default level 16 (-24.8 dB). State `/var/lib/luxmips/volume`. No floating point (74Kc has no FPU).
- `luxvol --daemon` (started by `/etc/lux.d/54-audio.sh`): remote VOL+/VOL- (autorepeat) and MUTE,
  with an on-screen bar (bottom of the 1280x720x32 console framebuffer, pixels restored after 1.8 s).
  The first version played a tick through vf-play: it lagged (companion unmute/mute each time) and
  failed when the PCM was busy, so it was replaced by the bar.
- LuxMenu handles the physical remote's volume keys while the menu or a supervised game is in
  front. At the text console the daemon handles them. Both read the current saved level on each
  press or repeat, so a volume change from the phone or an app takes effect on the next step.
  Holding VOL+ or VOL− repeats the step. Mute toggles once per press. Standalone games that grab
  the remote can provide their own volume controls in their game panel.
- CLI: `luxvol`, `luxvol 20`, `luxvol +2`, `luxvol mute|unmute`, `luxvol --apply`, `luxvol --osd-test`.
- Careful: levels 26-30 drive the small speaker hard; the limiter avoids square-wave clipping but
  the average power still rises.
