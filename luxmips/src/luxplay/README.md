# luxplay

LuxMIPS Media launches `/usr/local/bin/luxplay FILE.mp4`. The default build
uses the same H.264 decoder, display plane and ALSA output as LuxCast. Local
MP4 samples are read from the file and fed in decode timestamp order. The
presenter receives their original presentation timestamps on a fixed
monotonic clock, including reordered B-pictures. At EOF the decoder thread
drains its reorder buffer and waits for the last frame to reach scanout.
AAC runs on the second CPU if its resident audio service is available, with
fixed-point FAAD2 on the Linux CPU as fallback.

The original Media clip `avsync720.mp4` ran through Home → Media on the
projector. The shared receiver showed all 600 frames, presented the last
timestamp at 20.033 seconds and returned to Home. The complete-track build
submitted all 863 AAC packets. OK pauses/resumes, Left/Right seek by ten
seconds and Back exits. The stage log defaults to
`/var/log/luxplay-last.log`; `LUXPLAY_LOG` selects a different path.

## Build and stage the player

Run from the repository root:

```sh
make -C luxmips/src/luxplay
make -C luxmips/src/luxplay install DESTDIR="$PWD/scratchpad/luxplay-rootfs"
```

The first command produces `luxmips/src/luxplay/build/luxplay-rx`. The
second installs the same binary as `usr/local/bin/luxplay` below `DESTDIR`.
`PREFIX` defaults to `/usr/local`. The build uses public sources and works
offline when the compiler and FAAD2 sources are cached. A fresh cache fetches
FAAD2 2.11.2 from Git at commit
`673a22a3c7c33e96e2ff7aae7c4d2bc190dfbf92` and builds its static
fixed-point target with CMake. Set `FAAD_DIR` for a different source cache
and `FAAD_ARCHIVE` to select an existing target archive. The compiler defaults
to the project's Bootlin `clean_dev/linux_modern/toolchain-7x/bin/mipsel-linux-`.
Set `CROSS_COMPILE` to the prefix of a compatible MIPS32r2 little-endian
Linux toolchain. Only the host compiler and project files are used for staging.

`make -C luxmips/src/luxplay check` generates a small H.264/AAC clip with
B-pictures, runs the shared receiver to EOF, and exercises pause, seek,
resume and Back with simulated hardware. It needs host FFmpeg with libx264,
a C compiler and host libfaad. Set `BUILD_DIR` to choose another output
directory. For an existing MP4, run `build/luxplay-rx-sim FILE.mp4` from
this directory after `make check`. `make soft` builds the optional CPU
decoder described below.

## Original direct VE implementation

The initial player drove the video engine and `vf-play` directly. The source
and its decoder checks are retained for hardware diagnostics.

MP4 (H.264 + AAC) on the VF320 with no vendor code:

- Demux: own ISO-BMFF reader (moov/trak/stbl: stsz, stsc, stco/co64, stts, ctts, stss; avcC for
  SPS/PPS; esds for the AAC AudioSpecificConfig). Samples are turned into Annex-B for the decoder.
- Video: `clean_dev/linux_modern/vfh264` (our H.264 driver) on the SoC decoder; its secondary
  scaler writes a vertically flipped copy of each picture (`0x18802404 = 0x18000000`) because the
  panel is upside down; the display engine's video plane shows the copy (`vplane.h`, which
  includes the one copy in `../luxcast/`), scaled and letter/pillar-boxed in hardware, flipped at
  presentation time. The CPU never touches pixels.
- Audio: faad2 2.11.2 built FIXED_POINT (`scratchpad/third_party/dl-faad2`, GPL-2.0), linear
  resampling to 48 kHz stereo in integer math, piped into `vf-play -` (system volume). The video
  follows the audio clock = frames the driver has played (`/proc/asound/card0/vf320` "consumed",
  reset per open); pause and seek end the audio session and start a new one.
- AAC is decoded by the second CPU when its firmware has the audio kernels
  (`clean_dev/linux_modern/vfrt/vfrt_audio_client.h`, since 2026-11-17), else with faad2 here as
  before; `VFRT_AUDIO=0` forces the main CPU. `LUXPLAY_NULL_AUDIO=1` plays silently (tests).
- Remote (not grabbed; volume stays with luxvol): OK/PLAY pause, LEFT/RIGHT -/+10 s, BACK stop.
- Memory (physical, above mem=71M): coefficients 0x057FF000, bitstream 0x05800000, decoder work
  0x05A00000-0x06600000, flipped copies 0x06600000-0x07000000 (seven 720p slots; 1080p needs more).
  0x07000000-0x08000000 belongs to Linux (mem=16M@112M).

Measured (CPU 1008-1188 MHz): 1280x720 High with 3 B-frames and Main with B-frames at 25/30 fps,
every frame shown, none dropped; ~15-20 % CPU. A/V sync test (flash + beep each second):
confirmed in sync by eye and ear. Not yet: MKV, 1080p display memory, subtitles, cropping of the 8 padding rows
of 1088-line streams after the flip.

Build: `mipsel-linux-gcc -O2 -static -I../../../clean_dev/linux_modern/vfh264 -I../../../clean_dev/linux_modern/vfrt -I<faad2>/include
luxplay.c <vfh264>/vfh264.c <faad2 build>/libfaad_fixed.a -lpthread`.

### Playback checks (2026-11-18)

Playback takes the same `/run/lxrx.lock` exclusive lock as Cast, checks the
live System RAM ranges before mapping the decoder pool, and reads the VDEC/VE
clock gates and reset in SYS before touching the video registers. The 71 MiB
Linux profile leaves this pool free. Expanded RAM profiles can cover the
decoder or second-CPU buffers. A busy decoder, overlap or gated VE produces an
error before the player hides the console. An overlap limited to the second
CPU's buffers selects software AAC.

A failed video command reports its sample number and hardware status and ends
playback. The video clock continues from the last valid ALSA position if the
counter stops advancing for 250 ms. Back interrupts a full PCM pipe on its
next 50 ms poll. The MP4 reader uses 64-bit file offsets, validates sample
extents and configuration boxes, and limits resident sample indices across
both tracks to 20 MiB plus 8 MiB of temporary tables for one track.

Build `test_media.c` in place of `luxplay.c` using the same compiler, include
paths and libraries. Run the resulting MIPS executable once per clip, e.g.
`qemu-mipsel-static -cpu 74Kf ./test_media scratchpad/luxplay-test/avsync720.mp4`.
It validates the RAM-map gate, stops a writer blocked by an undrained PCM
pipe, builds each H.264 queue in anonymous memory, and decodes AAC with FAAD.
The first Media clip produced 600 displayed-order frames and 862 AAC frames
with PCM. Across five local MP4 fixtures the test produced 2,350 video frames
and 2,082 AAC frames with PCM, with zero AAC errors. Hardware DMA, speaker
output and SCPU execution require a separate device run.

### CPU video backend

`build-soft.sh [output-directory]` builds a separate `luxplay-soft FILE.mp4`
for the 74Kc, plus the two CPU-video test executables. The default output
directory is `scratchpad/luxplay-soft-build`. The ordinary Make target
selects the shared hardware receiver. The CPU build calls FFmpeg's H.264
decoder and converts to bottom-up BGRA in cached RAM. The Linux graphics
layer scales a 640×360 framebuffer to the 1280×720 panel. A contiguous copy
and one cache write-back present each frame. Exit restores the original
framebuffer geometry and scale. The player discards late frames, relaxes
non-reference decoding under pressure and skips to a due sync sample if
more than 350 ms behind. Audio continues through video catch-up. It uses
the same MP4 demuxer, remote controls, PCM sink and audio clock as the VE
build. AAC is decoded in fixed point on the Linux CPU. Neither video nor
audio in this build opens `/dev/mem` or submits a VFRT job.

The script uses the project's Bootlin `mipsel-linux-` toolchain (override
with `CROSS_COMPILE`), FFmpeg 8.1.3 at its pinned release SHA-256, and
FAAD2 2.11.2 at Git commit `673a22a3c7c33e96e2ff7aae7c4d2bc190dfbf92`.
It reuses the Cast download cache and the existing fixed-point FAAD2
library if present. A clean dependency cache requires git, curl, CMake,
make and the cross toolchain. `JOBS` controls parallel compilation.

From the project root, after a default build:

```sh
out=scratchpad/luxplay-soft-build
clip=scratchpad/luxplay-test/avsync720.mp4
qemu-mipsel-static -cpu 74Kf "$out/test_soft" "$clip"
qemu-mipsel-static -cpu 74Kf "$out/test_player_main" controls "$clip"
qemu-mipsel-static -cpu 74Kf "$out/test_player_main" eof "$clip"
```

`test_soft` renders every picture into a framebuffer in RAM and checks
presentation order. An optional second argument saves its first frame as
raw 640×360 bottom-up BGRA. `test_player_main` runs the actual player loop
with an evdev FIFO, an in-memory framebuffer and a paced PCM null sink.
Its controls case sends pause, seek forward, resume and Back. Its `lag` case
adds 100 ms to each video decode and checks that sync-frame catch-up bounds
the playback duration. On the original
20-second clip, the EOF case showed 600 frames and fed 960,753 PCM frames.

Both player builds write a short stage log to `/var/log/luxplay-last.log`.
Set `LUXPLAY_LOG` to a path on the mounted F2FS filesystem to retain it over
power loss on images with a volatile `/var/log`. The player calls `fdatasync`
at startup, video-output and audio initialization, before the first video
submission, after the first presentation, and at shutdown.
