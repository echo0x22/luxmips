# VF320 Linux audio bring-up

## HDMI input, November 20

By default `snd-vf320` claims the factory HDMI SPIN input at physical `0x1880a400` and creates the root-only receive endpoint `/dev/vf320-hdmi-pcm`. The regular playback card remains available if the optional capture resource is busy. Use `hdmipcm=0` for playback alone. The viewer prepares the existing ALSA 48 kHz stereo playback stream before opening the endpoint read-only with `O_NONBLOCK`. Each read returns interleaved S16_LE in multiples of 16 bytes, up to 4096 bytes. `EAGAIN` means more data is needed. Timeout, overrun, compressed-burst detection and playback reset end the capture generation. Closing the FD releases the DMA and restores the input registers. The existing playback gain, mute and companion session apply to audio delivered to the speaker.

For diagnostic use, `spindiag=1` requires the capture resource and adds the raw `hdmi_capture` sysfs command alongside the capture FD. With playback closed it records samples for up to 200 ms and exposes them in `hdmi_samples`. Both interfaces discard the first producer transition after enable and check subsequent cursor distances against the stereo sample rate. This prevents a stale cursor resetting from 1572 to zero from being counted as 40384 incoming bytes. The native and MIPS register tests exercise this case alongside normal wrap, unplug/stall, buffer overrun, invalid indices, repeated opens and register restoration.

The factory SPIN trigger writes zero to the DMA reader before each START. The Linux trigger follows that order even when the writer still shows the previous clip's position. The host and MIPS restart regression runs two 86400-frame clips with the producer resetting during START. To inspect an actual restart, read `/proc/asound/card0/vf320`. The `spin_generation` line reports writer positions before and after START, the last observed cursor, accepted changes and captured bytes for that generation. The `spin_last_rd` line retains the last STOP snapshot after clocks close. The capture indices are in 16-byte units.

The receiver setup, qualifications and matched stereo hardware tones are documented in the [HDMI receiver notes](../hdmi-rx/README.md#hdmi-audio). The remainder of this document records the original November 16 bring-up.

`/proc/asound/card0/vf320` retains the last playback XRUN observation and totals for the lifetime of the module. `last_gap_us` and `max_tick_us` are measured timer intervals. `queued` counts published frames awaiting DMA when the event was recorded. `alsa-empty-stop` denotes an ALSA STOP with the stream still in RUNNING and its stop threshold already reached. ALSA publishes the final state after invoking the callback. `late-tick` records the driver's 10 ms polling cutoff for 1024 frames or 40 ms for 4096 frames. `dma-stall` distinguishes 10 ms of stationary DMA with data queued from an `empty-ring`.

Playback accepts 1024 or 4096 frames with 256-frame periods. HDMI requests 4096 to absorb scheduler and capture timing variation. The 1024-frame hardware configuration is available to existing clients. The proc `buffer` field reports bytes. At two channels and 16 bits per sample, the two choices occupy 4096 and 16384 bytes respectively.

Built **2026-11-16**. There is now a real ALSA playback module, a bounded
ALSA test client and an AC6955F control library. **Root verified 12000 zero PCM
frames on the projector with normal drain and muted, stopped cleanup. Linux
audible output is not yet confirmed.** This work is host-side only;
deployment and all device I/O are separate steps. The original console1 tree is preserved.

The separate [explicit SPO diagnostic](DIAGNOSTIC.md) now joins exclusive
companion ownership to a bounded 250 ms PCM preview while preserving UNKNOWN
companion outcome and production quarantine. Host native/ASan/MIPS and an
independent guardian cleanup race regression pass; live audio remains pending.
It requires read-only T05 amplifier-enable preflight before root's acoustic test.

Final staging artifact: `../artifacts/linux-mainline-audio1-r3/`. It contains
the kernel, enabled audio DTB, all 441 matching modules including Wi-Fi and IR,
the bounded probe, an ABI audit, manifest and SHA256SUMS. All 471 artifact hashes
were verified. Earlier `audio1`/`audio1-r2` outputs are superseded. Two independent
reviews checked ALSA lifecycle/locking and the prepare/RESET/app-pointer flow;
the final module also rejects publishing frames that were never copied, and
checks the hardware read cursor after reset instead of assuming it is zero.

The first live zero-sample audio1 run reached 12000 DMA frames, but exposed an
incorrect nonblocking DRAIN completion check in the userspace probe. The
[separate drain correction](DRAIN_FIX.md) has native/ASan/MIPS regression coverage
and independent review; it leaves the frozen r3 kernel/modules unchanged and is
provided as `package/audio-probe-drain1-20261116/`. Root's subsequent live test
returned `result=0`, observed DRAINING before SETUP, and read both ALSA pointers
as 12000. Post-test inspection confirmed Switch0 and closed/stopped PCM. Evidence:
`../../../scratchpad/boot-uart-sound-20261115/audio1-alsa-drain1-live.log`.

## Implemented

The staged playback reset fix changes SYS80 bit 5 separately on each edge of the 1 ms
pulse. USB0 uses bit 28 of the same word. A host interleaving test reproduced both a
lost USB reset assertion and a stale reassertion with the previous snapshot. The fix
preserved both edges. Its hardware validation is pending.

- `kernel/snd-vf320.ko`: ALSA PCM backed by a real 4096-byte coherent DMA ring,
  hardware read/write cursors, I2SO → SPO, 48 kHz S16_LE stereo, four 256-frame
  periods. `dma_set_mask_and_coherent(29)` and the DMA API handle noncoherent
  MIPS memory; `dma_wmb()` precedes publishing the write cursor.
- The module owns explicit MMIO resources and 14 clocks through CCF; audio reset
  SYS80.bit5, 1 ms delay, APLL/divider setup and L05 SPO mux are reconstructed
  from the exact SDK/golden evidence. It does not open ttyS1.
- Probe maps resources and registers ALSA only. Opening PCM enables clocks and
  initializes hardware. Playback Switch defaults off. The fixed hardware target
  is 255 only while playback is enabled; every submitted sample is scaled in
  software to absolute amplitude≤128. There is no mmap bypass. Logical volume
  uses a quadratic software curve; no claim is made about physical dB or the
  vendor hardware gain law.
- This first module polls the real cursor every 1 ms; it does not fabricate IRQ
  progress. A late poll or stalled DMA at 10 ms becomes XRUN. Rewind, arbitrary
  sample rates, capture, mmap and partial 32-byte transfers are unsupported;
  invalid transfers fail explicitly. It reserves 32 bytes to distinguish a full
  ring from an empty ring and publishes that tail as the hardware progresses.
- `/proc/asound/card0/vf320` exposes consumed/produced/published counters and,
  while open, actual DMA address, read/write indices, control and gain registers.
- `vf-audio-probe`: target-only `--inspect`, `--silence`, `--quiet`. Both playback
  modes last 250 ms, handle partial nonblocking writes, have a 1.5 s overall
  deadline and leave Playback Switch off. The quiet triangle after the driver's
  mandatory scaling is ≤ 127. It requires release `7.4.0-rc2-vf320-audio1` and
  card 0 identified as `VF320`/`snd-vf320`; it never talks to UART or `/dev/mem`.
- `libvfcompanion.a`: C7 mute/unmute, C8 AUX/FIBER, verified framing/checksum,
  bounded incremental parser, explicit ACK/NACK/deadline states. No network or
  UART is opened by the library. `vfcp_exchange_fd` uses a previously configured,
  exclusively owned nonblocking UART fd on the target. RX callbacks never wait
  for their own reply.

## Companion protocol boundary

`vfcp_init` requires a known fresh link epoch. The vendor generic ACK contains
no transaction sequence; a local request ID cannot magically distinguish an
old reply. After timeout, partial TX failure, NACK or premature ACK the engine
is poisoned and rejects further requests until the runtime establishes a new
epoch. Merely reopening the UART or calling init again is not recovery. Valid
non-ACK events remain separate from command completion. An ACK confirms the
protocol response, never acoustic output or actual source readiness.

The fd adapter expects a UART; a program adapting another fd class must also
handle that class's signal semantics (e.g. SIGPIPE on sockets/pipes).

[The companion runtime](COMPANION_RUNTIME.md) now provides a persistent daemon
and local client as a separate addon. Root verified passive ownership, duplicate
refusal, local mute/readback and shutdown on the projector; evidence is
`../../../scratchpad/boot-uart-sound-20261115/audio1-companion-passive-live.log`.
Production starts passive: hardware epoch evidence is
still missing, so C7/C8 requests return unavailable and send no UART bytes.

Optional addon: `package/companion-owner-20261116.1.tar.gz`, SHA256
`d8233e8aaf252cf48411cd9d224b3e427353db5473eaecf8f80beefad386e37f`
(569628 bytes). `installation.json` pins the two static MIPS binaries and the
runtime document; no fixture, init hook, module or kernel is included. Both
binary help paths run under QEMU after stripping. Native, ASan/UBSan and MIPS
owner/protocol/fd checks pass, including 10 PTY integration tests. Independent
review reproduced and closed a queued-client deadline bug: expired requests
are rejected before dispatch using a fresh timestamp, even after a scheduler
pause or another client's wire transaction. The final archive inventory,
content hashes and root-owned member metadata are verified. The frozen addon
remains unchanged by subsequent source updates or live verification.

The subsequent [typed client facade](CLIENT_API.md) exports the shared strict
IPC parser/exchange for HDMI workers. It keeps terminal owner failure separate
from unknown completion after send; local ALSA mute and quarantine never count
as companion confirmation. Native, ASan/UBSan and MIPS/QEMU checks pass, and the
source CLI uses this same library. Frozen audio1-r3 and owner addon20261116.1
remain unchanged; this integration is a source/library update only.

## Evidence and limits

`trace_vendor_audio.py` executes the actual fixed-mode vendor callbacks from
the frozen quiet2 ELF in Unicorn MIPS32 little endian. RAM and MMIO are local
arrays. KSEG is translated to physical addresses. OS/cache/allocator/pinmux/DSP
stubs are recorded explicitly; unknown execution stops the trace. The MMIO hook
is restricted to the physical register range, avoiding a Unicorn delay-slot
issue seen with global stack-write hooks. This is instruction-level evidence,
not an electrical simulation or a hardware test.

`src/audio_hw.c` reproduces the register programming and is shared by the module
and host tests. `tests/compare_vendor.py --random 16` matched its resulting
register state against the vendor instructions for 18 initial MMIO patterns.
Unrelated bits remain unchanged; SND164 intentionally copies SND160 as in the
vendor code. Tests exclude the vendor's conditional initial gain setup because
the Linux driver deliberately sets deterministic muted gain separately.

Key sources:

- `SDK-rtos/components/prebuilts/sysroot/usr/lib/libauddrv.a`, SHA256
  `a93df60230458b293450cdcbe8364a62b758a08a201f07590e160030a224c6b8`.
- `scratchpad/boot-uart-sound-20261115/hcrtos-audio-quiet2/artifacts/projector.out`;
  exact ELF SHA256 is stored in each trace JSON.
- SDK`snd_core.c` for all 14 clock gates;`hc_clk_gate.c` for their registers/bits.
- SDK`snd.h`: period_size is actually frames in the linked implementation,
  despite the header's bytes comment. `avsync.h`: FREERUN=0. Mode 2 adds STC
  metadata and cannot be used for an ordinary Linux PCM ring.
- `analysis/golden_reverse/audio/true_golden_main.dts`: L05 mux3 SPO pin.
- `evidence/vendor-{dai,init,pll,transfer}.asm` and the two trace JSON files.

The source reset/clock recipe and callbacks are grounded; Linux DMA progress,
clock/pad readback, stop/reprepare behavior and speaker output still require
live verification. The trace does not model clock locking, DMA, W1C status,
interrupt delivery or the external AC6955F. The actual board heard the HCRTOS
test with target 255 and PCM peak 128 very quietly; that is not Linux validation.
The initial polling design is intentionally restrictive. A later IRQ driver
needs the actual interrupt mapping verified before replacing it.

## Reproduce the host checks

From this directory:

```sh
make check          # includes vf-play's busy-PCM and stream tests
make check-all      # also the probe, release-gate, client, owner (PTY) and diagnostic suites
python3 tests/compare_vendor.py --random 16
make all OUT=build/asan CFLAGS='-O1 -g -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer' LDFLAGS='-fsanitize=address,undefined'
make check OUT=build/asan CFLAGS='-O1 -g -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer' LDFLAGS='-fsanitize=address,undefined'
```

The installed `/usr/local/bin/vf-play` is a static glibc build, stripped:
`../toolchain-7x/bin/mipsel-linux-gcc -O2 -static -Iinclude src/vf_play.c -o vf-play`
followed by `mipsel-linux-strip vf-play`. From the committed source this recipe reproduces
the installed `dcd262deba1d` byte for byte.

Native and ASan/UBSan protocol tests, actual nonblocking socket-pair tests and
static MIPS tests under QEMU pass. The PCM limiter was checked exhaustively over
all 65536 input values and 101 volume levels. The ALSA module compile/modpost uses
the complete separate kernel build with SOUND/SND/PCM/TIMER enabled, not the
sound-disabled console1 tree.

`build_candidate.py` uses the existing isolated branch `audio-bringup` in
`../worktrees/linux-audio-candidate`, at console1 HEAD `8ca22b6e7376`. It invokes
the canonical port-kit builder, builds matching 8733bu from a separate source
copy, installs audio and optional reviewed IR modules, checks every vermagic,
and records sources/artifacts in the manifest. It performs no deployment. It
also verifies exact console1 initramfs member bytes, permissions and links
(CPIO build timestamps may differ) and preserves the base DT memory,
framebuffer and reserved regions. `kernel/vf320-audio.dtsi` is disabled by itself;
the packaged audio1 board DTS explicitly enables the node.

## Device verification, performed only by root via vf320sh.py

The session helper is `scratchpad/boot-uart-sound-20261115/stage-audio1-usb.py`
(paths below are relative to the repository root). It pins r3 manifest SHA256
`2ef68d3165720a7e3f341e6f083fa7bc2882b6b6b1d91232d38d44aa49db84eb`, checks
all artifact hashes, uImage CRCs, DTB header and all 441 module vermagics. Source
validation is host-only and has passed:

```sh
python3 scratchpad/boot-uart-sound-20261115/stage-audio1-usb.py --validate-only
python3 scripts/tests/test_audio1_usb_stage.py
```

When the reviewed Samsung USB is mounted on the host, its default mode validates
the disk/layout and reports a plan without writing. Root may then use `--apply`
to stage the candidate. The helper requires `/dev/sda`, serial
`<serial>`, VFBOOT/LUXSWAP/vf320root partition identity and `findmnt`
agreement for VFBOOT, Debian and LuxMIPS destinations; nested/bind mounts fail
closed. It does not mount, unmount, boot, or start anything.

```sh
python3 scratchpad/boot-uart-sound-20261115/stage-audio1-usb.py
SUDO_ASKPASS="$PWD/scratchpad/askpass.sh" sudo -A python3 scratchpad/boot-uart-sound-20261115/stage-audio1-usb.py --apply
```

Publication adds only `vmlinux.audio1.uImage` and `dtb_audio1.bin` to VFBOOT,
the audio1 module tree and `usr/local/bin/vf-audio-probe` to both roots. It
preserves current/previous kernel pairs and every selector. Before publication,
it verifies a complete VFBOOT backup and backups of any replaced audio1 modules
or probe under `scratchpad/boot-uart-sound-20261115/usb-before-audio1-stage/`.
`receipt.json` records each completed publication, source identity, previous
content, final readback, and any remaining stage/old paths after a partial
failure. A failed run is not success and is not retried over the existing
receipt; root must inspect it first. Fifteen focused fixture tests cover both
roots, usrmerge, backups, preservation, identity rejection, partial failure,
changed source, VFAT execute-bit semantics and new-directory permissions.
No real USB staging was performed for this package.

Stage the new kernel/DTB as pending alternatives and install the complete
matching module tree into the active rootfs before booting it. Keep the prior
kernel/DTB and its modules. Nothing here changes the flash boot chain. The new
module depends on`snd-pcm`, which depends on`snd-timer`/`snd`; Wi-Fi remains the
matching`8733bu`. No autoload or startup sound configuration is added.

After a deliberate audio1 boot, first inspect uname, cmdline, Wi-Fi address,
rootfs mount and dmesg. Then explicitly load`snd-vf320`; inspect ALSA cards and
`vf-audio-probe --inspect`. Loading the module should leave PCM unopened and
Playback Switch off. Inspect`/proc/asound/card0/vf320` to distinguish this state
from active DMA.

Next run`vf-audio-probe --silence` once. Confirm exit 0, frames 12000, no XRUN or
kernel diagnostics and a stopped/muted PCM afterward. Inspect the driver proc
entry during playback if needed. **A verified companion epoch is still missing**:
the separate daemon addon supports passive ownership/status and local ALSA mute,
while blocking C7/C8 until an evidence-backed reset/barrier exists.
The candidate initramfs does not write ttyS1; old blind UART shell scripts are
not an owner and must not be used as one. An installed-root startup audit and a
single exclusive runtime with a provably fresh companion epoch are required
before C7/C8 or the explicitly bounded`--quiet` test. This gap does not block
the zero-sample`--silence` test. Hearing confirmation is separate from
protocol/DMA success. On any failure, stop/close PCM and disable Playback Switch.
Request companion mute only while its epoch remains healthy; a poisoned owner
must not claim that a later ACK is trustworthy. Retain the old Linux pair for
rollback.
