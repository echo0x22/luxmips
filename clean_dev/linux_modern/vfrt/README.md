# vfrt — our firmware on the D3100's second CPU

Status 2026-11-16: the skeleton runs on the device, loaded and controlled from mainline Linux.

```
# /root/vfrt-load start /root/stage0.bin /root/vfrt.bin
vfrt: v1 state=1 heartbeat=30405 ticks=3 count=0x078c62cb
cp0:  prid=0x00019655 config=0x86a70183 config1=0x00d96c9e status=0x04108001 ebase=0x85000000
log:  vfrt: hello from the second CPU / ebase=85000000 / vfrt: own vectors, timer interrupt on
# /root/vfrt-load freq      -> CP0 Count 297007528/s  => SCPU pipeline clock about 594.0 MHz; ticks 297.0/s
# /root/vfrt-load ping 41   -> 42
# /root/vfrt-load peek 0xb8800000 -> 0x1600ab01
```

| File | Role |
|---|---|
| `stage0.S` | resident 64-byte stage at phys `0x04f60000`: invalidates both caches, jumps to the entry in SYS `0xb8800004` |
| `start.S` | exception vectors at EBase (`+0x000/+0x180/+0x200`), runtime entry at `+0x400`, save/restore stub, `eret` |
| `main.c` | CP0 dump, EBase to own vectors, CP0 timer interrupt, shared page: status, log, ping/peek/poke/park |
| `vfrt.h` | addresses and the shared page layout (image at phys `0x05000000`, shared page `0x05100000`) |
| `vfrt-load.c` | Linux tool (`/dev/mem`): `start`, `status`, `freq`, `ping`, `peek`, `poke`, `park`, `stop` |

Prerequisite: `avp.uImage` (our 240-byte launcher, `../scpu-probe/launcher.S`) on VFBOOT so the
bootloader starts the SCPU once per boot. Build: `make` (bootlin mipsel GCC, `-mips32 -msoft-float`).

Hardware rules found the hard way (details in `../scpu-probe/README.md`):
- Enter RAM code only through KSEG0; an uncached instruction fetch from DDR wedges the core until reboot.
- The I-cache survives reset — hence the resident stage 0 that never changes.
- **Never execute `wait` with interrupts disabled:** the core's clock stops and the reset bit
  (`0xb8800220` bit 1) no longer has any effect; only a SoC reboot recovers it. `vfrt` parks with
  the timer interrupt on.
- When writing the reset register write bit 4 as 0.
- EBase is writable on this core (R2-style), so BEV can be dropped and vectors live in our image.
- Clock select 0 (the reset default) = 594 MHz; the factory DT asks for select 7 + 800 MHz PLL (not tried).

## Start without a reset, reloads, jobs (v3, 2026-11-16 night)

The reset start hung the core 1 time in 2. The core is now never reset:

- **First start per boot** (`/etc/lux.d/15-vfrt.sh`): the loader's launcher leaves the SCPU in
  `b . ; sb t1,0x6b(t0)`, fetched uncached from the boot-instruction registers every turn.
  `vfrt-load` writes `lui t0,0x84f7` into the delay slot, then `jr t0` over the branch, and the
  core walks into stage 0 by itself. Worked on the first try (more boots to be counted).
- **Reload**: the running firmware gets `EXEC`, switches interrupts off and jumps to stage 0
  entry B (`+0x40`), which copies the new image from staging (`0x05200000`) over the old one
  through KSEG1, invalidates both caches and enters it. **20 of 20** reloads in a row.
  Bug found on the way: the new firmware must take the pending `cmd_seq` as done, or it executes
  the EXEC that started it again (a reload loop; broken without a reset by `vfrt-load stage`).
- Stage 0 v2 lives at a fresh address, `0x04f70000` (64 KiB aligned for one `lui`).
- **Jobs**: a 16-entry ring in the shared page (`struct vfrt_ring`, offset `0xa00`). The
  firmware polls it about every microsecond and calls `vfrt_kernels[fn](a)`. An app links its
  own kernel file (`make KERNELS=my_kernels.c`, see `kernels_demo.c` and `vfrt_rt.h` for the
  cache rules) and loads that image with `vfrt_load()`; shared buffers live at
  `VFRT_APP_PHYS` (`0x05300000`, 5 MiB). Linux side: header-only `libvfrt.h` (`vfrt_open`,
  `vfrt_ready`, `vfrt_load`, `vfrt_submit`, `vfrt_wait`).
- `vfrt-load bench`: a dependent multiply-add loop, 20 M iterations: SCPU 238 ms, 74Kc
  533 ms, both at once 484 ms (1.59x; the 24KE's shorter pipeline wins on dependent multiplies).

## Old problem (solved above): the reset start was not reliable

`vfrt-load start` has worked 2 times out of 4 on freshly booted systems (same binaries); the two
failures left the core wedged at PC `0xbfc00000` until the next reboot. Counting the earlier probes,
RAM entry through KSEG0 succeeded 4 of 6 times and through KSEG1 0 of 4. One failure was with stage 0
at a never-used address, one at the resident address; a start at the resident address after a warm
reboot also succeeded, so "stale I-cache" does not explain it.

Working hypothesis (not tested): every start asserts the reset bit while the SCPU is in a loop that
does a bus access per iteration (the launcher stub stores to a SYS register); a reset in the middle
of a bus transaction may leave the SCPU's bus bridge stuck, and the next DDR access then hangs. If
so, "KSEG1 hangs" may be the same effect and not a property of KSEG1.

Plan: never reset a running core. (1) First start per boot by live-patching the boot-instruction
registers under the looping stub (`lui t0,0x84f6` into the delay slot, then `jr t0` over the `b .`),
(2) reloads through an EXEC command to the running firmware (jump to stage 0), (3) count outcomes
over ~10 boots, and try a KSEG1 entry the same way to settle that question.

Next after that: mailbox interrupts both ways (MMBOX/SMBOX), a proper IPC ring instead of polling the shared
page, then first real work for this core (candidates: JPEG/video helper for luxcast, audio DMA
servicing, instant-on splash once the loader hands over earlier).

## Audio decoding on the second CPU and the merged default image (2026-11-17)

The default build includes demo, fixed-point audio, menu and ClassiCube services in one
resident image. Build with `make all r1-check` after building the audio dependencies.
`make install DESTDIR=/path/to/luxmips/rootfs` installs the userspace loader and both RAM
images used by the existing boot hook. The game checks its renderer ABI at startup.

| Ops | File | What |
|---|---|---|
| 0x000-0x003 | `kernels_demo.c` (included by `kernels_default.c`) | echo, fill, sum, spin |
| 0x100-0x104 | `kernels_audio.c`, layout in `vfrt_audio.h` | AAC (faad2 2.11.2) and Opus (libopus 1.5.2), fixed point: one access unit per job into 48 kHz stereo s16 (linear resampling on this core); hello / open / decode / close / info |
| 0x200-0x201 | `kernels_menu.c` (LuxMenu), layout in its header comment | the menu's soft-layer cross-fade (`vfrt_menu_blend`) and the boot intro's wipe (`vfrt_menu_wipe`), soft.c's math bit for bit: one band of rows per job into the linear "shown" copy and the tiled video plane. Registered; runtime use by the menu remains open (see below) |
| 0x202-0x203 | `kernels_menu.c`, layout in `vfrt_menu.h` | the menu's ember drift at rest (`vfrt_menu_drift`): picture + three lights, dithered, into one tiled plane page, in 40-row bands; `vfrt_menu_hello` returns the ABI. Used by the menu when the running image has them (see "The menu's drift" below) |
| 0x300-0x303 | `luxmips/src/luxcube/lc_scpu_kern.c` | begin, draw, end and ABI probe for the game's split 3D renderer |
| 0x400–0x401 | `kernels_hdmi.c` | HDMI capability probe and one complete vertical flip of a 1280×720 tile-mode-0 Y/CbCr 4:2:2 frame |

The HDMI worker reads a VIN capture slot and writes a separate scanout slot. The first
capture starts at `0x05800000`, with two captures followed by two scanout slots of
`0x1c2000` bytes each. The job accepts only those slots and 1280×720. Its cache flush
finishes before the ring reports completion. The display owner selects a completed slot.
Every frame moves 1,843,200 bytes of image data, requiring at least 110.6 MB/s of combined
DDR reads and writes at 30 fps, or 221.2 MB/s at 60 fps.

`vfrt_hdmi_client.h` checks the resident ABI, claims the client lease and submits one
`VFRT_HDMI_FLIP` per frame. A return value of −2 keeps the input and output leased until
`vfhdmi_idle()` observes completion. A previous image without the new ops takes the CPU
fallback. Run `sh test/test_hdmi.sh` for the frame oracle and timeout handling on the
host and emulated MIPS. On 18 November the resident candidate with SHA-256
`89acc6d93cd62ef939bdc772c0f425ad314f1f7a0a8aa19cb2b391584ee68828`
completed 24 synthetic 720p flips on the projector. Both planes matched and both test
slots were restored byte-for-byte, with zero new exceptions. Median round trip was
38.511 ms and p95 was 38.855 ms. With a real HDMI source, 399 completed SCPU frames
were queued at 21.2 fps and mean flip time was 37.857 ms. A separate prefetch candidate
measured 39.083 ms median and was excluded. [Idle test](../../../scratchpad/settings-hdmi-20261118/scpu-bench.log)
and [live source](../../../scratchpad/settings-hdmi-20261118/scpu-first-rate.log).

- Unused slots are NULL; `main.c` answers them with 0xffffffff.
- The decoders are built for this core by `./build-audio-libs.sh` (MIPS32 R1, `-msoft-float`, no PIC;
  `include/gnu/stubs-o32_soft.h` lets the hard-float glibc headers parse; they are never linked).
  faad2 had two init-time spots using doubles through `REAL_CONST()`'s `+0.5` (mdct scale, SBR
  limiter table): the script compiles patched copies with the exact integer forms. This core has no
  FPU and nothing emulates one, and this toolchain's libgcc float helpers are hard-float code:
  `make` now fails if any of them gets linked, and `make r1-check` greps the image for MIPS32 R2
  and FPU instructions. `__divdi3` (integer) is linked and uses neither `$gp` nor `$t9`.
- Audio area 0x05300000-0x0537FFFF: input slot, output slot, the kernels' own 64 KiB stack (Opus
  uses C99 VLAs; the firmware stack is 16 KiB), a 288 KiB bump arena (one decoder instance at a
  time). The menu's area is 0x05380000-0x053FFFFF.
- Linux side: `vfrt_audio_client.h` (header-only): `vfa_open / vfa_decode / vfa_close`. The client claims
  `/run/vfrt.client.lock` for the lifetime of the decoder so two players cannot overwrite the
  shared packet buffer or codec state. The game and firmware loader honour the same lease.
  Each audio call additionally owns the producer ring lock through receipt of its result.
  Jobs are waited for with 250 µs sleeps. Firmware/lock failures and decode timeouts return -1 and
  the caller decodes on the 74Kc as before; `VFRT_AUDIO=0` forces that.
- Users: lxrx (luxcastd: laptop/app casts with Opus or AAC; the Miracast sink) and luxplay (AAC).
- Test without the device: `test/test_audio.sh` runs `kernels_audio.c`, built exactly as for the
  SCPU, under qemu-mipsel (74Kf model, the harness links glibc) and compares with ffmpeg: AAC (ADTS
  and AudioSpecificConfig, 44.1 kHz resampled to 48 kHz) SNR 40.4 dB, Opus at the right pitch.
- 2026-11-23: the resampler position no longer wraps when one decoded frame fills the 6144-frame
  output slot. faad2 upsamples 8 kHz AAC-LC to 2048-sample frames at 16 kHz, which need 6145 output
  frames: only the first frame was returned (0.13 s of a 3 s clip under qemu-mipsel, 3.07 s now).
  The image rebuilt with this change has SHA-256
  `554246b7a59601c5b8e67a67b3248c6b2e9998f61378e1641f0b9d3cbbafc465`; it passed `r1-check` and
  the four test scripts and has not run on the projector yet. The hardware results in this file
  were measured with `89acc6d9...`.

Menu kernels (0x200-0x203): `test/test_menu.sh` builds `kernels_menu.c` as for the SCPU and
checks it under qemu-mipsel and natively against soft.c's math and the plane's tile layout (all
row sets, wipe bands, refused unaligned bands). On the 74Kc the soft layer costs ~5.3 ms per frame during Home and Apps
moves (bench 2026-11-17), those moves already run at 60 Hz, and the SCPU would be slower per byte
(KSEG0 reads 133 MB/s) and needs from/to in memory both CPUs see cheaply (the menu's plane region is
uncached on Linux: writes ~140 MB/s, reads 22 MB/s).

### The menu's drift (0x202, 2026-11-23)

At rest all the menu does is add its three slow lights to the 640x360 picture and write the sum
into a video plane page: 7.2 ms of the 74Kc per page, 14 times a second (11 % of the only Linux
CPU on Home, Apps and Ambient; at every refresh, as before that day, it was 46 %).
`vfrt_menu_drift` writes that page here instead. The menu keeps a copy of the picture without
the lights at `VFRT_MENU_BASE` (renewed when the picture changes: 7 ms on the 74Kc, the region
is uncached there) and sends the falloff tables of each instant (`struct vfrt_menu_light`,
4.5 KiB); nine 40-row jobs make a page, which the menu flips to at its next update. The kernel
accepts only the menu's own buffers and its four plane pages (`vfrt_menu_valid`), reads and
writes through KSEG0 and writes the whole D-cache back before each job returns.

- The arithmetic is soft.c's `plane_out()` bit for bit. `test/test_menu.sh` checks it against
  the formula written out per pixel (host and qemu-mipsel: no light, three lights, saturation,
  nine refused jobs); `make check-soft-pages` in `luxmips/src/luxmenu` runs the menu's real
  client code against this kernel and compares every page with soft.c's own field code, also
  with the second CPU slow, absent, taken away or not answering.
- Not measured on the projector yet: the image with these ops (`bc39cecb…`, `make all
  r1-check` and the four test scripts pass) has not been loaded. The installed image's blend
  kernel (0x200), which moves twice the memory with byte-wise arithmetic, takes 29.8 ms for a
  whole frame in 32-row bands (2.68 ms a band, measured 2026-11-23 with the menu stopped); the
  drift kernel reads one frame and writes one with similar per-byte work, so about 20 ms a
  page is the estimate, under a third of this core at the menu's 14 pages a second.
- The menu holds the client lease only while it is in front and gives it back before it starts
  an app, switches to the console or ends; with an older image (no 0x203) or the lease taken it
  writes the pages itself, as it does when a page takes more than 250 ms.

Measured on the device (2026-11-17, silent: `LUXPLAY_NULL_AUDIO=1` / `LXRX_NULL_AUDIO=1` sinks):

| Path | main CPU, audio on the 74Kc | main CPU, audio on the SCPU | SCPU round trip per packet |
|---|---|---|---|
| luxplay, 720p H.264 + AAC 44.1 kHz (`avsync720.mp4`) | luxplay 28 % | luxplay 27 % | 3.7 ms average, 11.5 ms max (1024-sample frame) |
| luxcast, 720p60 cast + Opus 10 ms | luxcastd 47 % | luxcastd 45 % | 1.6 ms average |

Fixed-point AAC and Opus were already cheap on the 74Kc (~1-2 % of it), so the gain is small; the
rest of luxcastd's time is wakeups (hardware-decode and vsync polling), the network and ChaCha20.
Latency: the round trip adds ~1-3 ms before a packet reaches the ALSA ring; lxrx's audio buffer
(>= 30 ms) absorbs it (cast latency unchanged at p50 31 ms, no late audio); luxplay decodes ahead
of playback and syncs to the ALSA clock, so its A/V sync is unchanged.

### Shared renderer checks

`sh test/test_client.sh` tests the actual Linux client on x86 and qemu-mipsel against a file-backed
mailbox: competing audio/graphics opens, abandoned jobs, a process exiting with its lease open and a legacy ring producer.
It also checks the game kernels on a 16×8 colour/depth surface. The optional native
`cube_test.c --hardware` exercises the resident kernels on 2 KiB of private app scratch,
restores it and requires no framebuffer, sound or input device.
