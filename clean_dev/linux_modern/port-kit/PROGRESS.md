# hc16xx → mainline Linux — porting progress

## Port on 7.4-rc5 (rc1134), installed 2026-12-06

Branch `hc16xx-7.4-rc5`, worktree `../worktrees/linux-7.4-rc5`: the published overlay (with the
rc1133 USB1 PIO isolation, now also in `linux-drm-next`) on v7.4-rc5, no conflicts. Same config,
DTB and module list as rc1133. Booted and committed 2026-12-06 00:15; the public tree builds it
(gen_kernel_tree.py on v7.4-rc5, KSRC `../worktrees/linux-drm-next-rc5`). Package: `images/releases/2026-12-05-luxmips-rc1134/`. Details:
`docs/linux/RELEASE_PREP_2026-12-05.md`.

## Framebuffer mode-change timeout, 2026-11-20

The drm1 fbdev driver now gives the graphics layer 100 ms to acknowledge a disable before changing framebuffer format. A missed latch returns `ETIMEDOUT` from `FBIOPUT_VSCREENINFO`. A pending signal returns `EINTR`. Both paths restore the previous shadow enable request and preserve the software mode. The regression reproduced the indefinite wait in the preceding source. Native and MIPS-emulated tests passed for a stalled register, cancellation, timer wrap and normal delayed acknowledgement. Verification covered the compiled MIPS driver object and host tests. Hardware qualification is pending. [Patch for the drm1 tree](patches/fb-latch-20261120/0001-fbdev-hc16xx-bound-GMA-mode-latch-wait.patch) · [Regression test](tests/test_fb_mode_latch.py)

## DRM/KMS candidate `drm1` — 2026-11-16, host-built, never run on the device

`../artifacts/linux-mainline-drm1/` holds a complete `7.4.0-rc2-vf320-drm1` kernel, the
unchanged DTB and 450 modules, built in `../worktrees/linux-drm` (branch `hc16xx-drm`, same
HEAD as audio1-uart1, changes uncommitted, patch in `repro/applied-kernel.patch`). New driver
`drivers/gpu/drm/tiny/hc16xx-drm.c`: one CRTC and primary plane on the GMA layer, shmem
framebuffers copied bottom-up into the static scanout buffer, timer vblank, fbdev emulation.
A new kernel was unavoidable: `CONFIG_DRM` selects built-in `DMA_SHARED_BUFFER`, `SYNC_FILE`,
`KCMP`, `HDMI`, `I2C_BOARDINFO`. Host checks only (GMA register sequence and block header
compared against `hcfb.c`, flip blit against a model). It binds to the same DT node as
`hc16xx_fb`; load one of the two. Open integration points: `/etc/lux.d/56-console.sh` gates
on `hc16xx_fb`'s `console_flip_y`, raw `/dev/fb0` clients (`luxanim`, splash, `luxcast-rx`)
store bottom-up and would come out upside down on the emulated fb0, and the audio userspace
allowlist does not know the `drm1` release. Details: `repro/README.md` in the artifact.

## DDR back to 1066, smooth intro, apps closable — 2026-11-17 day

- DDR3-1200 hung under DMA load (video start, Wi-Fi wedge) although the idle memtest was clean →
  loader 2611171202..1204 at DDR3-1066. 1203: chime fades instead of delaying the handoff;
  1204: update screen drawn 1:1 (DT scale 1280x720→1920x1080 ignored) + `vf320.preview-update`.
- rcS gate: the menu intro runs alone until `/run/luxmenu.intro-done`; 0 missed vsyncs under boot load.
- `/run/luxmenu.front` + `/run/luxmenu.ctl` (launch/close/home); phone Close; gamepads in the menu.
- vfrt merged image with AAC/Opus kernels: correct, but only 1–2 % main-CPU gain.

## Boot to Home in ~17 s, no black gap — 2026-11-17 early morning

Measured on UART + `/run/lux-boot.log`, from "reboot: Restarting system" (hardware reset):

| | before (loader 2611171102) | loader 2611171200 | loader 2611171201 + Linux fixes |
|---|---|---|---|
| stick found | ~11.6 s | 4.2 s | 4.5 s |
| handoff to Linux | ~16.4 s | 5.4 s | 5.4 s (dimmed last logo frame stays on the plane) |
| rcS (kernel uptime) | 7.41 | 7.11 | 6.49 (`usb-storage.delay_use=0`) |
| first menu frame (uptime) | 13.52 (luxanim) | 15.83 | 8.00 (menu starts right after mdev, lazy LMD2 assets) |
| Home | ~34.7 s | ~24.7 s | **~17.0 s** |

- Loader (`images/releases/2026-11-17-loader-fastboot{,-v3}/`): logo loops on its own task, the stick
  scan ends when the stick is found (min 1 s for the UART `hcrtos` window), kernel loads while the
  logo plays, at handoff the plane keeps a 640x360 dimmed copy of the logo's last frame in the menu's
  buffers (Y 0x04B01000, C 0x04B3D000, coef 0x04B00000); the kernel never touches the plane block.
  Writes `vf320.loader` = "OmniBoot 2611171201 · DDR3-1200".
- rcS: depmod ran every boot (busybox writes `modules.dep.bb`, mtime check always true at 1970; a
  later `wc -c` signature read all 18 MB). Now a `stat` name+size signature (0.4 s) in `.luxdepmod`.
- `luxvol --daemon` spun at ~87 % CPU after every luxremote restart (dead evdev fds poll ERR/HUP);
  fixed with inotify + dropping dead fds. The menu got the same handling.
- Still slow: kernel start → rcS 6.5 s (USB root), intro 3 s; shutdown `sync` once took 10 s.

## DDR3 at 1333 MHz, time zone from the IP — 2026-11-17 night

- The loader's DDR init now uses the vendor timing of `hc16xx_ddr3_128M_1333MHz.abs` (23 bytes
  differ from the 1066 blob; the Winbond W631GG6KB-12 on the board is a DDR3-1600 part). Package
  `images/releases/2026-11-17-ddr1333/` (version 2611170300) flashed through stick-fota; UART
  shows `DDR Info: freq:1333MHz`; pattern tests clean. Rollback = the `dump1` boot region via CH341A.
  Raw membench after the change: memcpy ~111 MB/s, memset ~900 MB/s, line reads ~200 MB/s (the
  "before" numbers were taken under load and are not comparable; game benchmarks will tell).
- A freeze at 00:27 was out-of-memory (Luanti's server thread plus a looping 33 MB memory test),
  not DDR.
- `/etc/lux.d/41-timezone.sh`: zone from the public IP (ip-api.com, worldtimeapi fallback) into
  `/etc/localtime` + `/etc/TZ`, `/etc/lux-tz.manual` overrides; tzdata in `/usr/share/zoneinfo`.

## Second CPU as a coprocessor — 2026-11-16 night

`clean_dev/linux_modern/vfrt` v3: the SCPU (24KE, 594 MHz) is never reset any more. First start
per boot patches the launcher's boot loop live into stage 0 (`/etc/lux.d/15-vfrt.sh`), reloads go
through an EXEC command and stage 0's copy entry (20/20). A job ring with app-supplied kernels and
a header-only Linux API (`libvfrt.h`) make it a coprocessor; integer benchmark: SCPU 238 ms vs
74Kc 533 ms, 1.6x with both. Next users: ClassiCube split rendering, LuxMenu's drift background.

## LuxMenu on the device, Minecraft Classic with DualSense — 2026-11-16 night

- `luxmips/src/luxmenu` (LuxMenu, design round 2) runs on the projector in plane mode on its own
  VT; started at boot by `/etc/lux.d/57-luxmenu.sh` (also in the distro profile). Idle 0.2 % CPU,
  RSS 4.5 MB. Added a slow "ember drift" background (three warm blobs on the video plane);
  first cut cost 20 % CPU (13 ms compose + 4.7 ms uncached plane write per frame), a 60 Hz
  performance pass (DSP ASE, hardware fades, no 50-110 ms frames) is in progress.
- `luxmips/src/luxcube` (ClassiCube 1.3.9, own fixed-point renderer): 24.4 fps average at 1008 MHz
  on the benchmark world, ~10 MB RSS. DualSense support (ClassiCube pad 1, console-style layout,
  legend with controller glyphs, PS = system panel); played on the device: works. The DualSense also
  works behind a USB hub on the USB-C port (Genesys 05e3:0610).
- Bluetooth: the RTL8733BU exposes only its Wi-Fi interface; the projector's Bluetooth is the
  JieLi AC6955F on ttyS1, an audio-only firmware (A2DP to speakers / from phones, prompts,
  backlight PC7, amp). DualSense over Bluetooth needs either custom AC6955F firmware (HID host)
  or a USB dongle; recon of the chip (ROM UART ISP, flash dump, voice prompts) started.
- CPU facts: `ASEs implemented: mips16 dsp dsp2` (DSP ASE rev 2 usable for integer SIMD).

## Video player with sound; two hangs at 1188 MHz — 2026-11-16 late night

`luxmips/src/luxplay`: MP4 H.264+AAC through our decoder driver, the decoder's flipped scaler
copy and the video plane; AAC via fixed-point faad2, video slaved to the audio driver's played-
frames counter; A/V sync confirmed by eye. Two hard hangs (no network, no console, no remote) after
~5 h of uptime at 1188 MHz, the second during a plain SSH upload; no log survived. Clock returned to
1008 MHz (`dtb-1008-screen-ir.bin`, committed), a permanent serial capture runs on the laptop
(`scratchpad/flash-20261116/uart-watch.log`) to catch the next one if it happens.

## System volume, louder and quieter than stock — 2026-11-16 night

`luxmips/src/luxvol`: 31 levels from -66 dB to +12 dB (snd-vf320 `peak` may now exceed unity,
with a soft limiter in the driver), remote VOL/MUTE keys with an on-screen bar, remembered
across boots. Games grab the remote and offer volume in a "hold MENU" (or MENU then INPUT)
system panel; Doom has it.

## Own H.264 decoder driver: 26/27 streams bit-exact on hardware — 2026-11-16 night

`clean_dev/linux_modern/vfh264/` (our parser + queue generator, no vendor code) decodes on the
SoC's H.264 engine from Linux user space: 26 of 27 test streams bit-exact against ffmpeg,
including High profile, B pyramids, MBAFF and 1080p (~9.5 ms per 1080p picture). Remaining:
16-reference corner case, interrupt instead of polling, kernel V4L2 wrapper, H.264 casting.

## IR remote works under Linux; Doom II runs natively — 2026-11-16 night

The remote is received by the SoC's IR block (not the companion MCU). Needed: pad GPIO_L_14 in
function 1 (PINMUXL base `0x188004a0`, so `devmem 0x188004ae 8 1`), a DT node
`/soc/ir-receiver@18818100` (IRQ 19, keymap rc-vf320; committed `dtb-1188-screen-ir.bin`), an
out-of-tree `evdev.ko` (drm1 has no CONFIG_INPUT_EVDEV) and two driver fixes in
`golden-port/kernel/hc16xx-ir.c`: the return value of `ir_raw_event_store_with_filter()` was read
as an error, and since the block never raised IRQ 19 the FIFO is drained by a 1 ms hrtimer. All 13
keys decode (NEC address 0x01), holding a key autorepeats. Boot: `/etc/lux.d/52-remote.sh`.
Doom II (doomgeneric, `luxmips/src/luxdoom/`) runs on the projector with the remote.

## Clean boot screen + autologin — 2026-11-16 night

Goal: no text on the screen before the animation, and log in automatically. Bootargs lost
`console=tty0` (kernel and rcS output now go to the serial port only) and gained
`vt.global_cursor_default=0`; DTB `artifacts/linux-mainline-drm1/dtb-1188-screen.bin` is the
committed `VFBOOT:/dtb.bin` (previous pair = 1008 MHz, old bootargs). tty1 runs
`getty -n -l /usr/local/sbin/lux-autologin` (root, cursor re-enabled); the serial console still asks
for the password. Verified: tty1 is empty right before the intro (`/run/lux-vcs-before-splash`),
after it shows the luxfetch badge and a root prompt. luxfetch's colour bar uses coloured spaces
(the console font has no block glyph).

## Video plane from Linux, decoder reversed — 2026-11-16 night

The display engine's video plane works from Linux (user space, /dev/mem): register map and tile
format reversed from the vendor library's DWARF + emulation (`docs/linux/reverse/DE_VIDEO_PLANE.md`)
and confirmed live. Casting uses it: 1280x720 MJPEG at 30 fps (was 23), checked by eye.
The hardware H.264 decoder is reversed statically with a full emulation harness
(`docs/linux/reverse/H264_DECODER.md`); live dumps during the loader's own decode confirm the
command-queue format and the output tiling. **First hardware decode from Linux works, bit-exact** (I + 2 P frames of 720p, 3.3 ms each,
`clean_dev/linux_modern/vdec-probe/`). Next: own header parser filling the queue, the flipped scaler
copy for this upside-down panel, then H.264 casting.

## CPU at 1188 MHz, casting limits — 2026-11-16 night

Default DTB now sets the digital PLL to 1188 MHz (was 1008); previous pair = same kernel at 1008.
1104/1188/1296 boot and pass a self-checking stress run, 1392 breaks ttyS0. Details and rollback:
`docs/linux/OVERCLOCK_2026-11-16.md`. Software MJPEG casting is CPU-bound: 1024x576 at 30 fps
(`scripts/luxcast --hd30`), 1280x720 tops out at ~23 fps; table and the list of optimisations that
did not help in `luxmips/src/luxcast/README.md`. Lag-free 720p/1080p needs the hardware H.264
decoder + video plane (HCRTOS uses them for Miracast), i.e. the V4L2/DRM-overlay work in the one-OS plan.

## Loader updates from Linux — 2026-11-16 late evening

Loader `stickfota-r2` (HCFOTA 2611162100) is installed. It applies a package staged on VFBOOT by
`vf-boot fota` / `scripts/vf320sh.py --ssh <ip> --fota <pkg>` once, after verifying it; the loader
itself was reflashed that way from Linux. Contract, tests and the version rule:
`docs/upgrade/STICK_FOTA_2026-11-16.md`. Boot chime is now peak 2300, Linux intro chime 55 %.

## drm1 kernel is the default — 2026-11-16 evening

`7.4.0-rc2-vf320-drm1` (same sources + DRM core and `hc16xx-drm`, see the DRM/KMS section)
was trial-booted, validated and committed to `auto`; previous pair on VFBOOT is now `audio1-uart1`.
It boots with `hc16xx_fb` exactly as before (intro, sound, Wi-Fi, luxcast unchanged). Switching to the
DRM driver at run time works: `/dev/dri/card0`, fbdev emulation 160x45 console, `hc16xx-drmtest`:
vblank 60.0/s (timer), damage updates 60/s, full-frame page flips 15/s (uncached 3.7 MB copy per
flip). dmesg complains once that ARGB8888 is exposed without a blend-mode property. Picture
orientation under DRM has not been checked by eye. `snd-vf320` for this release was rebuilt with the
`peak` parameter (`scratchpad/drm-trial-20261116/`). Second-CPU firmware and network casting:
`../vfrt/README.md`, `../../../luxmips/src/luxcast/README.md`.

## Boot chime restored, loader reflashed — 2026-11-16

The SPI bootloader is now `chime4096-r2` (HCFOTA 2611161430, flashed over the air from
HCRTOS, boots fine): `VF320 pcm logo: result=0 frames=146376 peak<=4096`. The chime
is audible. eromfs carries the amber boot clips; Linux plays an animated intro with its own chime
(`luxanim` + `vf-play`, verified on a real boot).

## Linux speaker audio is audible — 2026-11-16

Both test beeps were audible (driver ceiling 512 and 2048: moderate, even quiet).
The night's "inaudible" result was the driver's fixed /256 limiter (peak 128 = -48 dBFS)
plus a 250 ms tone, not a broken path. `snd-vf320` now has a `peak` module parameter
(1..32767, default 128); `/etc/lux.d/60-audio.sh` loads it with `peak=8192`. New player
`vf-play` (WAV/raw, any rate, mono/stereo -> 48 kHz stereo, SCHED_FIFO) sends the
AC6955F C7/C8 commands itself; a 0.95 s WAV and the 4.03 s boot chime played with 0 xruns.
The companion ACK is the 9-byte frame `ac 69 09 00 00 00 00 1e 01` (zero-length payload);
the earlier 10-byte ACK parser never matched it. Sources: `../audio-port/` (kernel/, src/vf_play.c);
work log `../../../scratchpad/audio-20261116/NOTES.md`.
## UART0 RX resolved — 2026-11-16

External UART0 reception works on `7.4.0-rc2-vf320-audio1-uart1` after the
adapter-to-HDMI-breakout jumper wires were replaced: 28 bytes in, `rx +29 fe 0 brk 0`,
byte-exact echo, getty answers. No kernel/DT/bootloader change was needed; the old
unit was equally deaf with the old wires. Statements below that RX is unresolved
are historical.

## Latest device trial — 2026-11-16

Root booted frozen audio1-r3 (`7.4.0-rc2-vf320-audio1`) after first validating
quiet4's HCRTOS USB root-poll repair. A 64KiB Wi-Fi write/read passed; the full
audio1 kernel/DTB were then published over Wi-Fi with SHA256 readback. Future
USB updates should use Wi-Fi. Current Linux has working
Wi-Fi/SSH, F2FS root, matching modules and an executable DHCP hook. A
**readable LuxMIPS terminal** was confirmed on the wall; tty1 is80x22 and Y-flip enabled.
After these checks root committed `auto` without reboot: trial marker absent,
current/previous pairs present and next boot Linux were read back. The active
kernel, DTB, quiet4 backup and previous pair hashes were rechecked from Linux.

ALSA module loading leaves PCM closed and Switch0. The first zero-sample test
reached 12000 frames but the probe reported EPIPE. The separately packaged
[userspace drain correction](../audio-port/DRAIN_FIX.md) then passed on the
projector: observed DRAINING→SETUP, `hw_ptr=appl_ptr=12000`, `result=0` and
`silence_rc=0`. Cleanup left PCM closed/stopped and Switch0. This verifies zero
PCM playback, not audible Linux output. Evidence is
`../../../scratchpad/boot-uart-sound-20261115/audio1-alsa-drain1-live.log`.
The companion addon passed target passive
ownership, duplicate refusal, local mute/readback and shutdown; C7/C8 remain
blocked pending a real hardware-epoch proof. External UART Enter still received
no response; boot-log output works. Installed SPI bootloader sound is unchanged.

The primary source tree remains console1; audio development is isolated in
`worktrees/linux-audio-candidate`. Older Linux pairs and quiet4 rollback files
are preserved. See [live evidence](../../../docs/linux/BOOT_UART_SOUND_2026-11-15.md).

## Primary Git baseline — 2026-11-15 (console1 boot confirmed, visual acceptance pending)

- Primary source: `../worktrees/linux-mainline`, branch `hc16xx-mainline`, port
  HEAD `8ca22b6e7376662fed72d038df109a34b5ec0b3c`, upstream
  `23c62304dde29abe92013d85910d03a77dada35d` from 2026-11-14.
- Release **7.4.0-rc2-vf320-g23c62304-console1** builds with GCC 14.3. All 293
  modules match; the adapted RTL8733BU's 182 imported symbol CRCs match.
- Canonical builder defaults now select this tree, **1008 MHz / `mem=71M`**,
  4 KiB pages and LuxMIPS. Old July and 7.2.9 trees are preserved.
- Artifact directory: `../artifacts/linux-mainline-23c62304-console1/`. Final
  Linux/core release: `../../../images/releases/2026-11-15-mainline-console1-r3/`.
  All 320 artifact hashes, uImage CRCs and UltraUpgrade plan pass.
- **Console1 trial boot is confirmed.** SSH and UART boot output identify the
  running release. Native tty1 is active at 80×22 with the 16×32 font and real
  tty1/serial gettys; `fb_io_fops` is loaded and Prism core verification passes.
  Console Y-flip is enabled. **Physical console appearance and orientation await
  hardware acceptance; the trial has not been committed to `auto`.** Linux UART
  input still reports RX=0. Evidence:
  `../../../scratchpad/mainline-20261115/console1-postboot.txt`.
- The previous kernel/DTB pair retains base **7.4.0-rc2-vf320-g23c62304**, whose
  live boot, Wi-Fi/SSH, 16 MiB filesystem readback and picture were validated;
  the picture was confirmed and that base was committed to `auto` before
  the console trial. Its modules and the older July/7.2.9 baselines are retained.

[Full record and commands](../../../docs/linux/MAINLINE_GIT_2026-11-15.md).

### Linux audio candidate — 2026-11-16, zero PCM device test passed

`../audio-port/` now contains an actual ALSA I2SO/SPO PCM module and AC6955F
protocol library. The shared C register recipe matches real vendor MIPS
instructions under 18 synthetic MMIO states. Native, ASan/UBSan and static
MIPS/QEMU tests pass; the PCM amplitude limit is exhaustively checked. The
initial driver uses coherent 4096-byte DMA, 48 kHz S16 stereo, real cursor
polling and a 10 ms stall/late-poll XRUN deadline. Playback is muted by default;
every sample is limited to absolute amplitude128. Root's zero PCM test verifies
the DMA/drain path on the projector; audible output remains untested.

The complete isolated `../worktrees/linux-audio-candidate/` build is
`7.4.0-rc2-vf320-audio1`, preserving console1 HEAD `8ca22b6e7376`, the safe
`mem=71M` DT/reserved framebuffer areas and all initramfs member data, modes
and links (CPIO timestamps differ). Candidate package:
`../artifacts/linux-mainline-audio1-r3/`. All 441 modules match its release;
all 471 artifact hashes pass. Imported symbol CRCs of the audio, Wi-Fi and
two IR modules match the complete kernel Module.symvers. No deployment or
device I/O was part of this audio work. Mainline primary and the
older kernel trees remain unchanged. The package contains matching Wi-Fi,
`snd-vf320`, a bounded test utility and a manifest; no startup sound is enabled.

The separate companion userspace owner/client are now host-built and pass
native, ASan/UBSan and static MIPS/QEMU protocol/PTY checks. Production starts
passive with exclusive ttyS1 ownership, event/status reporting and verified
local ALSA Switch-off fallback. No hardware reset/ordered ACK barrier has been
proven for the exact AC6955F firmware, so production C7/C8 remain blocked with
an explicit unresolved-epoch error. This is not Linux acoustic validation.
The companion addon does not modify frozen audio1-r3, initramfs or startup;
see [runtime contract and next live proof](../audio-port/COMPANION_RUNTIME.md).

[Implementation, limitations and bring-up sequence](../audio-port/README.md).

### Later diagnostics and golden reverse — 2026-11-15

The subsequent HCRTOS-to-Linux warm reboot reaches the same console1 serial
login after 32.448s of host capture (12.513s after the first Linux banner).
However, SSH did not return within 120s and MAC discovery found no projector.
The earlier successful Wi-Fi/SSH validation remains valid for its own boot.
The USB primary slot now contains a one-shot HCRTOS audio trial, with the full
Linux VFBOOT backup retained on the laptop. The previous Linux pair remains
unchanged. Core20261115.4 is installed on rootfs: it corrects the DHCP hook's
0644 mode to0755, with its content unchanged. The old package mode explains
the lease-without-interface-address failure; live network verification remains
pending after returning from the HCRTOS trial. That trial produced an excessively
loud tone; the projector was powered off and device I/O stopped. The quiet1 replacement
was subsequently staged on USB.
Quiet1 boot was confirmed; its one-second limited PCM test completed but was
inaudible. Quiet2 with read-only DMA/gain telemetry is now staged
and USB readback-verified; live validation is pending. Linux remains backed up.

UART internal loopback and board TX pass; external RX stays empty across Linux
and HCRTOS. Route/mux tests and GPIO observation during host BREAK found no low
signal at T23. This does not prove a particular connector fault or justify a
Linux UART driver patch.

TRUE golden reverse produced 26,231 C pseudocode files and exposed an inverted
AC6955F C7 mute value in custom firmware. Host-corrected HCRTOS/bootloader
candidates are separate from this kernel; no Linux audio driver was deployed
and no boot-chain flash was performed. See [diagnostics](../../../docs/linux/BOOT_UART_SOUND_2026-11-15.md),
[porting map](../../../docs/linux/GOLDEN_PORTING_MAP_2026-11-15.md) and
[performance plan](../../../docs/linux/PERFORMANCE_PLAN_2026-11-15.md).

## New-unit live validation — 2026-10-10

Linux **7.2.9-vf320+** boots LuxMIPS over USB f2fs with RTL8733BU Wi-Fi,
SSH, zram and USB swap. A complete UltraUpgrade Linux bundle was installed
remotely and both current/previous kernel+DTB pairs were read back successfully.
The working profile retains 1008 MHz but uses **`mem=71M`**, reporting 60,548 KiB
MemTotal. The expanded July RAM profile panicked with a corrupted slab; it is
not the current validated profile. `/dev/fb0` registers at 1280x720x32, but
physical Linux output and UART RX are still unresolved on this new unit.
See the [live release record](../../../docs/linux/USB_RELEASE_2026-10-10.md)
for artifacts, remote recovery work and subsequent results.

## Initial update candidate — 2026-10-10 (historical host checks)

- Upstream stable `v7.2.9` (`5fce161649b4d779d1b76d9fcd52dc77779774b8`)
  plus D3100/USB/framebuffer port commit
  `a9cd47867d9797c09d2ed14de35969ca0b7a3add` builds as **7.2.9-vf320+**.
  Isolated source: `../worktrees/linux-7.2.9`; the July tree is preserved.
- Complete bundle: `../artifacts/linux-7.2.9-candidate/`. RTL8733BU rebuilt from
  pristine vendor sources plus the canonical port overlay. All **294** module
  release strings match; all **182** WiFi imported symbol CRCs match this
  kernel's `Module.symvers`. `depmod -e -E` reports no errors.
- Both uImage CRCs and all **321** artifact hashes verified. Config retains
  4 KiB pages, bulk-OUT PIO, 1008 MHz and the revised RAM-bank DTB profile.
  Exact initramfs inputs/CPIO and compiler version are archived; the three
  external file inputs were matched bytewise against the embedded CPIO.
  Vendor driver warnings remain; compilation success is not a clean-warning
  claim or hardware validation.
- Builder now preserves sources/config and offers a read-only preflight.
  The old script could overwrite `.git` via its overlay and reseed config.
  Two regression tests cover preservation and the 4 KiB f2fs requirement.
- **No new-unit Linux boot/performance measurement yet.** Factory firmware
  with a working picture was confirmed. Host logs and ABI-check receipt are
  in `../../../scratchpad/upgrade-20261010/`.

> **Resume audit, 2026-10-10:** USB artifacts were checked on the laptop: current
> kernel #62, previous #61, both uImage CRCs valid; active DTB has 1008 MHz,
> revised RAM banks and `lux.rootdir=/luxmips`. The new projector currently has
> factory firmware (confirmed); Linux has not been revalidated on it.
> The #49 snapshot below is historical. See the root
> [README](../../../README.md#resume-check--2026-10-10) and July 6
> [handoff](../../../analysis/luxmips/HANDOFF_LINUX_2026-07-06.md).

Live log of the actual forward-port. **Everything here lives in
`clean_dev/linux_modern/`** — kernel in `linux/` (branch `hc16xx-port`),
port kit in `port-kit/`. Build with `port-kit/build-mainline.sh`
(`KSRC=../linux`, `CROSS_COMPILE=mipsel-linux-`, bootlin mipsel **GCC 14.3**).

- **Target kernel:** mainline **linux-next 7.2.0-rc1** (`next-20260703`,
  `7.2.0-rc1-next-20260703-00002-g0ce2061f6afb`).
- **Current build:** **#49** (kernel `#` = build counter in the version string).
- **Device:** HiChip HC16xx / **D3100**, MIPS 74Kc LE, o32 soft-float, 128 MiB
  DDR3 (62 MiB usable, `mem=75M`). Dual-boots via the HiChip BL from a USB stick
  (`sda1`=VFBOOT FAT: `vmlinux.uImage` + `dtb.bin`); an AVP coprocessor runs
  HCRTOS concurrently.

---

## ✅ IT BOOTS, IT WRITES — status 2026-07-04

The mainline kernel **boots to an initramfs/RAM shell on the real device** with a
**writable f2fs rootfs** and reliable USB. Milestones, all verified live over UART:

| area | state |
|---|---|
| **Boot to `/bin/sh`** | ✅ RAM-shell initramfs (`port-kit/initramfs/init`), USB stays up, no wedge |
| **UART0 console (ttyS0 @0x18818300)** | ✅ TX + **RX** both work. RX was dead for weeks: the SoC **gates the receiver on RTS**; `board.c` late_initcall sets **MCR=0x03 (DTR\|RTS) + FCR FIFO**. First interactive mainline console. |
| **PAGE_SIZE** | ✅ **4 KB** (`CONFIG_PAGE_SIZE_4KB`). Was 16 KB (to dodge VIPT aliasing); f2fs needs block==page and 4 KB suits a 62 MiB device. Mainline handles the aliasing. |
| **USB host (2× Mentor MUSB)** | ✅ enumerate; hub + storage + WiFi dongle attach. Glue `drivers/usb/musb/hc16xx.c`. |
| **USB reads (bulk-IN / RX DMA)** | ✅ ~15 MB/s, INVENTRA DMA. |
| **USB writes (bulk-OUT)** | ✅ **FIXED.** INVENTRA **TX-DMA babbled** on SG writes (`Babble` → `scatterlist -143` → host reset → disconnect → f2fs stop → hang). Fix = **force PIO for host bulk-OUT** (`if (is_out) use_dma = 0;` in `musb_host.c:musb_ep_program`); RX DMA kept. |
| **f2fs rootfs (sda3)** | ✅ mounts, **writable**. Verified: 4 MB + 16 MB `dd conv=fsync` at 9.5 MB/s, **zero** babble/offline/disconnect, 16 MB readback **md5 bit-perfect**. |
| **intc** (`hichip,generic-intc`) | ✅ cascade on CPU IP2/IP3, drains all pending bits per entry. musb IRQs (mc/dma 50–53) deliver. |
| **Warnings** | ✅ port is `-W` clean; committed (`arch/mips/hc16xx` + `drivers/clk/hc16xx`). |
| **WiFi (RTL8733BU)** | ✅ **WORKS.** The dongle is a **RTL8733BU** (`0bda:f72b`), NOT 8188FU — mainline `rtl8xxxu` mis-IDs it and runs the wrong power-on seq. Fix = the vendor driver ported to 7.2 (`ports/rtl8733bu/`, `8733bu.ko`). Associates (WPA2, dual-band), real efuse MAC, DHCP. `dev_addr` WARN fixed via `eth_hw_addr_set()`. |
| **Debian mipsel (sda3, daily driver)** | ✅ boots via initramfs `switch_root` into f2fs `sda3`; WiFi + SSH + `apt` all work. |
| **ZRAM / swap policy** | ✅ `CONFIG_ZRAM=y`; **96 MB zram (lzo, prio 100)** is early boot swap. **4 GiB USB swap** is active as `/swapfile` + `/swapfile2` (2 GiB each, prio 10/9) through `vf320-usbswap`, which returns immediately in runlevel 2 and enables swap in a delayed background worker so SSH/UART are not blocked. |
| **Display / fbdev** | ✅ `hc16xx_fb.ko` registers `/dev/fb0` as `hcfb`, `1280x720x32`; ARGB8888 color bars visibly scan out on the panel through the BL quiet handoff + static 4 MiB framebuffer above `mem=71M`. |
| **FAT boot-partition (VFAT/NLS `=m`)** | ✅ modules built + placed on rootfs — the kernel could not mount its own FAT `sda1`, so kernel flashes needed a stick-swap; now over-SSH deploys work. |

### Uncommitted working-tree fixes (build #49 is built from these)
Three files carry the live fixes, pending a cleanup commit (see the cleanup audit
plan — behaviour-neutral, revert dead code + drop debug probes, keep the fix):
- `drivers/usb/musb/musb_host.c` — **FIX#3** `if (is_out) use_dma = 0;` (KEEP, the fix)
  + FIX#2 forced TX-DMA mode-0 (inert dead code now → revert to mainline).
- `arch/mips/hc16xx/irq.c` — drain-all cascade loop (keep) + 3 debug `pr_info` probes (remove).
- `drivers/usb/musb/hc16xx.c` — emptied `musb_enable/disable` RMW (keep: the irqchip
  owns the intc enable word; the glue RMW raced it).

### ⏭ Next

1. ~~Cleanup commits~~ ✅ landed. ~~Debian on sda3~~ ✅ daily driver. ~~WiFi~~ ✅ RTL8733BU works.
2. Deferred: glue `musb_exit` oops on rmmod (cosmetic on a built-in driver).
3. **Gentoo mipsel userland** (see `GENTOO_MIGRATION.md`) — crossdev/binhost,
   rsync to a partition, reuse this kernel + `8733bu.ko`. Multi-session, laptop-side.

### Kernel-deploy note (learned 2026-07-04)

The mainline kernel has **no FAT built-in** (VFAT/NLS are `=m` and weren't shipped),
so it could not mount its own `sda1` boot partition → the first zram-kernel flash
went via a **stick-swap on the laptop** (`scripts/flash_zram_stickswap.sh`, detects
the stick by `blkid -L VFBOOT`, backs up `vmlinux.uImage.prezram`). The FAT/NLS
`.ko`s are now on the rootfs, so subsequent kernel deploys can mount `sda1` over
SSH. Also: the WiFi link **drops under CPU load** (single core starves the driver)
— run heavy device ops so an SSH drop can't kill them, or let boot-time `swapon -a`
do it. Package a uImage with `scripts/mk_linux_uimage.py` (mirrors the known-good
header; no `mkimage` needed).

---

## History — how it got here (2026-07-03 → 04)

### Toolchain
- Codescape `mips-mti-linux-gnu-gcc 6.3.0` **rejected** by 7.x (min GCC 8.1).
- **bootlin `mips32el--glibc--stable` GCC 14.3.0** → `../toolchain-7x`. Accepted.
  `CROSS_COMPILE=mipsel-linux-`, LE o32 soft-float.

### Arch forward-port (from the vendor 5.12.4 set → 7.x)
Platform + Kconfig wiring; `spaces.h` `PHYS_OFFSET auto` placeholder fix (THE
systemic blocker — expanded to `__auto_type` and broke every TU); `prom.c`
`of_platform_default_populate`; `board.c` sys-off framework
(`register_platform_power_off`); `kernel-entry-init.h` empty `smp_slave_setup`;
`Platform` `load-y = 0x…80000000`. Result: **vmlinux links**, packaged uImage.

### First boots (2026-07-04)
- BL accepted the uImage but the first images **hung pre-console**: cmdline lost
  (`CONFIG_MIPS_CMDLINE_FROM_DTB=y` fixed it), `prom_putchar` wrote inside the
  LSR-wait loop (moved after). Then earlycon came up → full boot.
- Base updated to the newest tree (**7.2.0-rc1 / next-20260703**) — clean
  rebase + build + boot.
- Console gotcha corrected vs old notes: the working console is **uart0
  @0x18818300 = ttyS0** (with the RTS/MCR receiver fix), **not** uart1
  @0x18818600 — that old "uart0 disabled" claim was wrong for this port.

### Debug access
Drive the device only via `scripts/vf320sh.py` (`UartTransport`: raw `os.open`,
clears DTR/RTS once — **never** re-touch them, an accidental assert **halts the
SoC**). Send whole command lines as a **burst** (per-char pacing drops chars →
shell PS2 hang). The console is silent when idle — that is normal, not a fault.
