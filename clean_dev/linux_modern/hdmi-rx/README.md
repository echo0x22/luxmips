# hc16xx-hdmirx: HDMI input driver (bring-up)

Research and register map: [docs/linux/reverse/HDMI_RX.md](../../../docs/linux/reverse/HDMI_RX.md).
On the VF320, passive load on drm1 preserved the clock and UART registers and exposed the real cable-presence GPIO. The VF320 receives 1280×720p60 from the tested NVIDIA laptop. Home → HDMI opens the moving image, and holding Back returns to Home. The owner verified the upright top-left marker on the physical panel.

## Direct display

The source-flipped viewer requests a completed capture frame through the receiver FD. VIN writes a free page. The viewer submits the finished luma and chroma planes to the display controller and acknowledges them after both have latched. This yielded roughly 28–29 full page presentations per second for 1080p60 and 720p60 input. An older receiver that returns ENOTTY uses the original single-page path. Setting LUXHDMI_BUFFERED=0 explicitly selects single-page display.
During a 1080p run the VIN reported frame start and remained busy without raising FINISH. Two VIN-only retries each produced another complete frame while the link stayed up. The last retained VIN status was `80000002`. That run (20 November) polled the buffered capture; the VIN interrupt came on 22 November. [1080p receiver trace](../../../scratchpad/hdmi-20261120/vinsoak1080-stage.log)

Local recovery for buffered 1080p is on by default; set `vinrecover=0` to disable it. It runs only when the buffered capture is polled, which the receiver does when the VIN interrupt is not available (an SMP kernel, or no interrupt-enable bank in the device tree). On drm1 the buffered viewer takes the VIN interrupt: `vin_retry_allowed` then refuses (`vin_retry_rc` reads `-16`), a missing FINISH ends the capture and the worker relocks. In polled mode the worker confirms the current mode and checks both display register banks before rearming the offscreen capture. Two attempts are available per burst. After 120 consecutive completed frames with verified active display acknowledgments, the worker restores that allowance. Hidden frames, input errors and reacquisition clear the clean-frame count. The status fields `vin_restarts` and `vin_recovered` count attempts and subsequent clean captures for the session. `vin_burst_used`, `vin_clean_frames` and `vin_refills` show the current allowance and its renewals. [Retry policy and slot ownership test](tests/present.c)

Before the DDR arbitration change a loaded 1080p run presented 122 frames, recorded 25 drops and exhausted both VIN recovery attempts. The receiver returned to Home. [Loaded 1080p trace](../../../scratchpad/hdmi-20261120/burst1080-stage.log)

The receiver now applies three fields from the factory HDMI start routine while it captures buffered RGB 1920×1080p60 at 148.5 MHz on the VF320. In two board comparisons run in opposite order, the disabled setting produced 67 and 34 dropped frames and reproduced the missing FINISH signal. The enabled setting recorded zero dropped frames and zero VIN recoveries across 20 and 30 status samples. Wi-Fi continued passing traffic, the same read-only 4 KiB USB block kept its SHA-256, and both raw register words returned to their initial values after Home. [Factory routine](../../../analysis/golden_reverse/decompiled/main/functions/801ae36c.c) · [First comparison, disabled](../../../scratchpad/hdmi-20261120/ddr-ab/arm1-0-8bd934d7.log) · [First comparison, enabled](../../../scratchpad/hdmi-20261120/ddr-ab/arm2-1-acc14415.log) · [Repeat, enabled](../../../scratchpad/hdmi-20261120/ddr-ab/reverse1-1-a47ca776.log) · [Repeat, disabled](../../../scratchpad/hdmi-20261120/ddr-ab/reverse2-0-93b183d9.log)

Set the module parameter `ddr1080=0` to disable this adjustment. Writing `N` to `/sys/module/hc16xx_hdmirx/parameters/ddr1080` during capture releases the fields at the next completed and idle VIN frame or during stream teardown. Writing `Y` allows the next qualified capture to acquire them. Release reads the current words, restores the saved fields in reverse order and checks readback. The status entries `ddr_before`, `ddr_applied`, `ddr_after` and `ddr_restore_ok` retain the result. The 720p and single-page paths keep their original arbitration. [DDR regression](tests/ddr.py)

A five-second run of the released 1080p receiver counted 142 panel page flips. All 10,572 frame-buffer snapshots had consistent rows and all 271 sampled top/middle/bottom raster triplets matched. VIN recorded zero drops. The displayed page and the page being captured stayed distinct. [Panel sampling receipt](../../../scratchpad/hdmi-20261120/video-production1080.log)

During module removal the receiver rejects new sysfs starts, joins the worker and drains register readers before releasing its MMIO mappings. The native and MIPS regression exercises ordinary close/reopen and a queued sysfs write during unload. The installed drm1 receiver SHA-256 is `66f32fc23d30fde51853968fa8dfeafd7483773664676878e36a041bb641e4c2`. The previous receiver is saved as `hc16xx-hdmirx.ko.before-rx-teardown-20261120`. [Teardown regression](tests/teardown.py) · [Install and build-ID receipt](../../../scratchpad/hdmi-20261120/publish-production1080.log)

### VIN stop, interrupt and pixel clock (2026-11-23, fourth revision, not yet run on the board)

The rule comes from the vendor code ([FINDINGS](../../re-ghidra/FINDINGS.md), HDMI RX A1): no VIN access without a pixel clock. Where the receiver goes further than the vendor, and where it goes against it, is stated below. The vendor's side comes from the emulated vendor library. `tests/vin_guard.py` compares ours with it for the stop paths, the busy stop and the VIN interrupt.

**What the vendor does** ([emulation scenarios](tests/run_vendor.py)).

- Its unplug, PHY-unlock and mode-change interrupts first move the PHY PLL onto its reference clock (PHY `0x30 = 0x0187000d`, `0x2c = 0x01001e00`). They then poll PHY `0x00` bit 1 up to 2001 times, 1 µs apart, and disable VIN only if a clock is reported.
- `hdmi_rx_stop` disables VIN with no check at all, sleeps 60 ms and resets the PHY with plain stores (SYS `0x84 = 0x2000`, then `0`). Its unplug task does the same, also after a park that found no clock. Neither polls VIN's busy bit or resets VIN.
- Its VIN open (`vin_drv_open`) reads the busy bit once, without waiting, and skips the VIN sub-reset while VIN is busy.
- Its VIN buffer writes vote +5V (ten T21 samples) before each address and before the latch.
- Its VIN interrupt (`fgPSurFQ`) runs in this order:
  1. Read `VIN_INT_STS`.
  2. Vote +5V. If +5V is absent, return without an acknowledge.
  3. Acknowledge with `0x8000000f`.
  4. Vote again. If +5V is absent, return.
  5. Read `VIN_INT_STS` again.
  6. Program the next buffer.

The vendor interrupt does not look at the clock. With +5V present and the TMDS clock gone it reads, acknowledges and programs VIN as usual: nine VIN register accesses for a frame start, three for an input error. In the vendor driver the PHY-unlock interrupt parks the PLL when TMDS goes, so VIN then usually has the reference clock. With +5V gone the status stays pending, and a level-sensitive controller enters the handler again and again. In the emulation only the T21 interrupt's VIN disable lowers that line, and only after its park reported a clock.

**Board evidence.** On 20 November a 720p capture lost its link, and its stop took 8.49 s (`rc=-67`, VIN idle phase of `stop_ms` 8490, [log line 210](../../../scratchpad/hdmi-20261120/after-cold-recovery.log)). That stop was one CNTR read-modify-write and at most 100 polls of 1–1.2 ms. It took no reset: every build of that day ended a stop reset with `ETIMEDOUT` or `EIO` (`rc=-145` or `-5`). The likely explanation is that the first VIN access without TMDS stalled the CPU until the source came back. In an interrupt handler that would freeze the board, for good if the cable is gone.

**The controller on drm1.** `arch/mips/hc16xx/irq.c` has no `irq_mask` and no `irq_disable`, and it runs every line through `handle_percpu_irq`. `disable_irq_nosync()` therefore masks nothing, and a handler that leaves its level line up re-enters at once. On this uniprocessor kernel that hangs the board. The first revision of this fix relied on that call and would have stormed on an unplug during interrupt-driven capture. The kernel fix (`irq_mask`/`irq_unmask`/`irq_disable` and `handle_level_irq`) is a separate proposal and is not applied.

**The interrupt now.** `vin_irq()` first reads PHY `0x00`, then follows the vendor order. Every call ends in one of three states:

- The status that was read is acknowledged, and a second read confirms it.
- The status was 0 (`IRQ_NONE`).
- The line is switched off at the interrupt controller (`vin_line_off`): `disable_irq_nosync()` plus a direct clear of the line's enable bit, SYS `0x3c` bit 24. VIN itself is not written.

The interrupt is used only on a uniprocessor kernel whose device tree puts the controller's enable bank where drm1 has it (reg 2 at `0x18800038`), so that this bit is the line's. Otherwise the capture is polled. The start, retry and restore checks read the same bit.

The line is switched off in these cases. The worker then ends the capture, and `vin_fault` names the case:

| `vin_fault` | Cause | Capture result |
| --- | --- | --- |
| `irq-noclock` | The PHY reports no pixel clock. VIN is neither read nor written, and its status stays pending behind the switched-off line. | `ENOLINK`, relock |
| `irq-nolink` | +5V is voted absent at either vote, or while the next frame address is written. | `ENOLINK`, relock |
| `irq-stuck` | The status stays set through two acknowledges. | `ENOLINK`, relock |
| `irq-flood` | Too many calls; see below. | `EPIPE`, relock |

`vin_fault_status` keeps the reason bits (`0x100` +5V, `0x200` stuck, `0x400` flood, `0x800` no clock) with the status that was read. `vin_line_offs` counts the switch-offs.

Two budgets of 32 calls bound whatever keeps the line up: an event that is back as the handler returns (a FINISH, an overflow, an input error) or a cause outside `VIN_INT_STS`. A FINISH renews neither.

- **Back to back.** A call that begins less than 250 µs after the previous call returned continues a burst. The 33rd call of a burst switches the line off. A level line that is still up enters the handler again within microseconds, so a storm stops after 33 calls however long each call takes. The time is `ktime_get_mono_fast_ns()`.
- **Per jiffy.** Events that come back after longer gaps are bounded to 32 calls in a jiffy (10 ms). One that starts just before a jiffy ends gets the rest of that jiffy too, at most 65 calls in all.

The only storm neither budget bounds needs both slow calls (over 10 ms / 32 each) and over 250 µs of other interrupt handlers between every two calls. The longest path of the handler, a FINISH with its seven +5V votes, is about 90 register accesses.

Capture at 60 Hz brings one FINISH per frame, 16.7 ms apart. With the link fine, only 33 error events in a jiffy, or 33 in a row each within 250 µs of the last, trip the rule. The worker then ends the capture with `EPIPE` (`irq-flood`) and relocks the PHY, which takes seconds. The previous receiver acknowledged each such event, dropped the frame, and relocked only after seven bad frames in a row. How many error interrupts one bad frame raises on the board is not known: all drop evidence (25 drops in a loaded 1080p run before the DDR change) comes from the polled receiver. The board test below counts `vin_line_offs` and `irq-flood` with `ddr1080=0` before this is accepted.

The worker then stops VIN as described below. Only the status bits that were read are acknowledged, so an event that arrives later raises the line again instead of being cleared unseen. The host test drives the real handler with the line held up, on drm1's controller and on the proposed one. It checks both bounds with calls of 20 µs to 20 ms and gaps of up to 200 µs. Against the emulated vendor interrupt, while the PHY reports a clock, ours is the vendor's call plus the PHY read. Ours also switches the line off where the vendor returns with it up. Without a clock, ours makes no VIN access where the vendor's makes up to nine.

**In the capture loop.** An input error is acknowledged with the clock. Before VIN is touched again the link is checked. If it is gone (an unplug raises the error and drops the clock together), the capture ends as a loss, `ENOLINK`, and VIN is not read again. Seven errors in a row with the link up end the capture with `EPIPE` (`input-error`) as before. `vin_fault_now` is read only while the PHY reports a clock, and reads 0 otherwise. The host test runs the real streaming loop, polled and with the interrupt, and pulls the cable at that point.

For repeat-open diagnostics, `vin_frame_fault` retains the last error that ended the frame loop,
including when teardown subsequently records `stop-reset` in `vin_fault`.
`last_probe_error` retains the last negative return from acquisition before user cancellation.
Both reset when a new streaming session starts. Reading these fields uses cached software state.

**Stop.** While the source still sends the captured mode, VIN is disabled in the vendor's `hdmi_rx_stop` order. First the link (+5V, PHY clock, PLL and lane locks) is confirmed; the vendor does not check it. After a loss or a mode change, the interrupt order above is used: PLL parked first, VIN touched only with a reported clock. An input error or a FINISH timeout with the link up does not park. Neither does a session cancelled while its capture was starting.

**Busy wait and reset, against the vendor.** After the disable, VIN gets up to 100 polls, 1 ms apart, to finish its frame. Each poll follows a PHY clock check. A VIN that is still busy is then reset (SYS `0x84` bit 2 for 10 ms), but only while the PHY reports a clock: the source's own, or the reference clock after the park. After that reset the capture returns `ETIMEDOUT` and `vin_fault` reads `stop-reset`. The same reset runs at the next start for a VIN found busy (below) and in the buffered 1080p retry (polled mode only).

The vendor does neither, and FINDINGS A2 recommends not resetting a busy VIN. The receiver keeps the wait and the reset because the previous receiver found VIN still busy 100 ms after its stop in 9 board sessions on 20 November. All 9 followed 1080p FINISH stalls (`rc=-145`, VIN idle phase of `stop_ms` 130–150 ms), and its reset recovered each. [1080p receiver trace](../../../scratchpad/hdmi-20261120/vinsoak1080-stage.log) The 720p session above is not one of them: it took no reset.

`tests/vin_guard.py` checks the difference step by step against the emulated `hdmi_rx_stop` with VIN busy:

- The `vin_disable` writes are the same.
- The vendor then sleeps 60 ms and resets the PHY.
- The receiver reads the PHY clock twice for the link check before the disable. Then it polls 100 times, each poll after a clock read, and resets VIN for 10 ms after one more clock read.

**No clock at stop.** In three cases the stop ends without having seen VIN stopped. `vin_fault` names the case:

- `stop-no-clock`: the park found no clock. VIN is neither read, written nor reset. It stays enabled in continuous mode with its interrupt enables, aimed at its last frame in the shared pool at `0x05800000`.
- `stop-busy`: the clock went while VIN was polled. VIN was disabled while the clock was there, but may still be busy.
- `stop-reset-failed`: VIN stayed busy, its reset (with the clock) did not take. Unlike the other two, the capture returns `EIO`, so the worker ends the viewer with `hardware-error` instead of relocking. The next session's start stops and resets VIN again.

In all three cases:

- VIN's clock (`SYS_GATE2` bit 9) and the receiver's (bit 11) stay on. The references move to `vin_held` until a later start finds VIN stopped.
- `vin_left` reads 1, and `vin_writer` keeps the physical luma address VIN may still write. After a module reload the address is not known: `vin_writer` then reads 0 while `vin_left` reads 1.
- The snapshot of VIN from before that capture is kept (`vin_orig_pending`). The next capture restores it instead of the stopped state.

The status fields `vin_left`, `vin_held`, `vin_writer`, `vin_orig_pending` and `vin_line_offs` show this state.

**What remains after such a stop.** The session itself ends. The capture regions are released, and `luxhdmi` exits and drops `/run/lxrx.lock`. LuxPlay and LuxCast take that lock for the same pool, and `vfh264` maps `0x05800000–0x08000000` through `/dev/mem`. VIN cannot write without a pixel clock. At rest the PHY is powered down (PHY `0xf0` bit 0 clear: `0x7f04` at rest, `0x7f05` active). So VIN should stay dormant until something powers the PHY while a source is connected. It may then write the frame at `vin_writer` again until a capture start stops it.

Only a capture session (`luxhdmi`, which holds `/run/lxrx.lock`) may power the PHY in that state. While `vin_left` is set, every diagnostic probe that powers it returns `EBUSY`: `phy-base`, `mode-timing`, `mode-eq`, `mode-config`, and the capture probes `vin-frame`, `vin-cea`, `vin-reset` and `vin-cont`. The capture probes would calibrate the PHY for hundreds of milliseconds to seconds before they stop the leftover VIN, and their caller does not own the pool. `link-read` and `ctrl-interface` leave the PHY as it is and stay allowed. None of this has been run on the board.

**At start.** The link is checked without a PLL park. A loss returns `ENOLINK`, so the worker relocks. VIN found enabled, busy or with interrupt enables is judged from its registers alone, whether this module or an earlier instance left it so:

- It is disabled with the source's clock. The window starts are read back from the registers.
- It gets 100 polls to go idle, and is reset if it stays busy (only with a clock, as above).

The link is checked once more right before VIN is enabled. Pending status is acknowledged before the interrupt line is requested again.

After a reload, the new instance finds VIN's clock open, because the earlier instance never gates it while VIN may run. It sets `vin_left`, takes a clock reference on each of VIN's and the receiver's gates it finds open (bits 9 and 11, shown in `vin_held`), and logs `VIN clock found ungated`. Its first capture start stops VIN from its registers, then gates those clocks as after a stop of its own. The load after that finds them gated, with no message and no refused probe. The earlier instance's snapshot is gone, so the cleaned state becomes the baseline. When an instance is unloaded with `vin_held` set, the clock framework warns that it unregisters prepared clocks; the bits stay open for the next load.

**Every VIN access.** The PHY clock (PHY `0x00` bit 1, alone or within the link check) is checked before each VIN access or short run of accesses. It is checked again after every sleep or wait before VIN is touched again: the 10 ms VIN reset pulses (the stop, the 1080p retry and the `vin-reset` probe), the busy polls and the frame waits. This covers the interrupt, the polled FINISH loop in every mode, the one-shot stop, the read-back after a reset, the sysfs `regs` dump and the `vin-status` probe. Within one run, such as a stop's disable, a restore or a configuration, there is no further check. A check narrows the window in which the source can leave; it cannot close it.

The `vin-reset` probe pulses the VIN sub-reset for 10 ms. If the PHY then reports no clock, VIN is not configured, the probe returns `ENOLINK` and the stop leaves VIN alone. The vendor's `vin_drv_open` does not check; this read is the one place where our VIN open differs from it, and `tests/vin_guard.py` checks exactly that.

All SYS `0x80/0x84` read-modify-writes use one spinlock with interrupts disabled. Other drivers that modify those reset words would need the same lock.

The vendor's stop paths also write `0x2c0 = 4`, the MD/PDEC/HDMI interrupt clear and enable-clear banks, `AUD_MUTE_CTRL` and PHY `0xec`. The receiver does not, because it never enables those interrupts and the link probe restores the fields it changed.

[Trace comparison](tests/vin_guard.py) · [VIN interrupt, start and stop regression](tests/teardown.py)

## HDMI audio

The `trialpcm=1` parameter adds a two-channel 48 kHz 16-bit LPCM descriptor to the selected 720p or 1080p EDID and serves DDC throughout that viewer session. The bridge accepts stereo 48 kHz. CTA requires the basic-audio flag when an Audio Data Block is present. That flag implies 32 and 44.1 kHz in addition to 48 kHz. Sources using either lower rate retain video.

While VIN is locked, `status` reports the recovered CTS, N, sample rate, Audio InfoFrame, sample-packet status and `audio_pcm48`. The last field requires the ordinary HDMI audio-sample packet type, compatible stereo InfoFrame and measured 48 kHz. A source can send valid CTS, N and InfoFrames while its HDMI playback switch is off. The tested NVIDIA source then reports zero in the low four bits of `audio_sample_status`.

The receiver sets `AUD_MUTE_CTRL[6:3]` to zero during qualified PCM and restores the saved fields on lost samples, AVMUTE, link loss or viewer exit. Hardware captures recovered 997 Hz on the left and 1511 Hz on the right in 6160 frames at 1080p60 and 6144 frames at 720p60. Both channels reached at least 80 dB tone-to-residual ratio in each mode. Selector 2 produced digital silence with the same 1080p input and running DMA. [1080p capture](../../../scratchpad/hdmi-20261120/sentinel.log) · [720p capture](../../../scratchpad/hdmi-20261120/pcm720.log)

Gate changes for VIN, HDMI RX, receive audio and DDC run under the Linux common clock framework. The sound driver uses the same framework for its gates in the shared SYS clock register. The receiver acquires gates that were closed on entry and retains the outer EDID clock references until the stream ends and the DDC worker joins.

| File | What |
| --- | --- |
| `hdmirx_core.[ch]` | OS-independent port of the vendor HDMI RX + PHY + VIN code |
| `hdmirx_main.c` | Linux module: clocks, DDC/EDID slave (I2C3, hwirq 43), kernel thread, sysfs |
| `edid-luxmips.bin`, `edid_default.h` | default EDID (`tools/mkedid.py`) |
| `tests/run_vendor.py`, `tests/emu_hrx.py` | emulate the vendor driver, write its MMIO trace (`--scenario` for the VIN stop paths, a stop with VIN busy and the VIN interrupt) |
| `tests/host_trace.c`, `tests/compare.py` | run our core on the same register model and diff (`--guard` for one VIN stop scenario, `--guard isr-*` for the VIN interrupt, `--guard stopbusy` for the busy stop) |
| `tests/teardown.py` | the module's VIN interrupt, start and stop code against a model of the board's interrupt controller, clock counts and VIN (`--trace` prints our interrupt or our busy stop for the comparison) |
| `tests/vin_guard.py` | all VIN stop, busy-stop and interrupt scenarios, both modes, vendor against ours |
| `build.sh` | module for `worktrees/linux-drm` (7.4.0-rc2-vf320-drm1) + host tests (`VENDOR_TRACE=0` skips the emulation) |

```sh
./build.sh
python3 tests/run_vendor.py --out /tmp/v.txt --vpath 1 --mode 720p60 --events 0x20,0x80,0x200
tests/host_trace 720p60 > /tmp/o.txt && python3 tests/compare.py /tmp/v.txt /tmp/o.txt
python3 tests/run_vendor.py --out /tmp/v.txt --mode 720p60 --scenario unplug --refclk 0
tests/host_trace 720p60 unplug refclk=0 > /tmp/o.txt && python3 tests/compare.py --guard unplug /tmp/v.txt /tmp/o.txt
```

## KDE laptop audio output

Open HDMI input on the projector and enable its display on the laptop. Run the commands
from the repository root as the desktop user, with Python 3, `amixer` and PipeWire-Pulse.

- `scripts/luxhdmi-audio use` selects HDMI as the KDE default and moves playing
  applications from the previous default output. Apps playing on other outputs keep their routes.
- `scripts/luxhdmi-audio stop` restores the previous default and the affected applications
  that still play on HDMI, releases the helper-created sink and restores the same port's IEC958 switch.
- `scripts/luxhdmi-audio watch` watches for HDMI sessions in the foreground. It selects
  HDMI when the connected display identifies as LuxMIPS and
  the projector reports active capture, then restores audio after returning Home, disconnecting,
  or pressing Ctrl-C. It reads capture status through `vf320sh.py` using the laptop's SSH
  access to `luxmips.local`. A Wi-Fi outage or a video relock preserves an active route
  while the laptop still sees the projector. Use `--board HOST` for another SSH hostname
  or address. `watch --adopt` takes over routing previously selected by `use` and
  remembers the original desktop output and streams.
- `scripts/luxhdmi-audio start` makes the HDMI output available for individual applications
  through KDE's Volume panel. It preserves the desktop default. `scripts/luxhdmi-audio status`
  reports the PCM, IEC958 switch and matching sink.

For the project laptop, the user unit [luxmips-hdmi-audio.service](../../../luxmips/host/luxmips-hdmi-audio.service) starts the watcher on graphical login. Its executable is a symlink at `~/.local/bin/luxhdmi-audio` pointing to the repository helper. `systemctl --user disable --now luxmips-hdmi-audio.service` turns automatic routing off and restores the previous output.

All modes check the connected monitor identity and its stereo 48 kHz support before selecting
an output. The helper uses an existing desktop HDMI output if available. When WirePlumber
exposes only the Off card profile, it creates a session-local output named `LuxMIPS-HDMI`.

## Install and use

From the repository root, build the helper and stage the matching kernel module and boot hook:

```sh
make -C luxmips/src/luxhdmi install DESTDIR=/path/to/staged-root
```

The hook loads the module with `ddc=1 stream=1`. Module load and menu status polling only read always-on SYS registers.
Opening HDMI first tries the existing 720p60 link without an HPD pulse. If the source has no supported
mode, it offers the EDID and retries. Clock-class selection, per-lane EQ and CEA video realignment
precede a fresh timing check. VIN then writes tiled 4:2:2 frames continuously. The buffered viewer
(default) takes the VIN FINISH interrupt (hwirq 56) to latch the next free page; the single-page path
keeps the VIN interrupt enables off and polls FINISH. An isolated overflow drops a frame, and sustained errors trigger bounded
reacquisition. After the first captured frame, a transmitter that pauses with +5 V still present gets
up to 12 seconds to reacquire. Two seconds of sustained 60 Hz capture renew that allowance on the
next loss. The viewer returns to Home after 15 seconds without a fresh frame. Closing the session
stops DMA, waits for idle and verifies the restored controls, as long as the PHY reports a pixel clock. If the source left without one, VIN is left as it is (`vin_left=1`, see "No clock at stop" above). The 1080p60 hardware test disabled the laptop output for two seconds. The same viewer process reacquired the picture and stereo samples, then counted 557 more frames over 9.44 seconds. [Board reconnection](../../../scratchpad/hdmi-20261120/relock3-board.log)
The helper takes the same `/run/lxrx.lock` as LuxPlay and LuxCast. It opens `/dev/luxhdmi` for the
capture lifetime, which lets the driver stop DMA (with a pixel clock, as above) and restore the saved UART/DDC pins when the process exits.
The default capture mode is progressive RGB source video converted to 4:2:2. In foreground watch mode the helper corrects the panel orientation into alternate display pages, using the coprocessor when available. The tested 720p60 input produced 21.2 queued pages per second.

The audio worker uses the existing companion speaker route and feeds real stereo samples to ALSA.
The 1080p60 board trial showed the playback DMA consuming these samples. The fixed-rate viewer
also drained its 1,024-frame queue and restarted. The viewer requests a 4,096-frame ring and starts playback with 2,048 frames. On older modules it requests a 1,024-frame ring and starts with 768 frames. It checks ALSA delay after each 256-frame period. If the speaker and source clocks diverge, it
interpolates 252 or 260 captured frames into one output period. The native and MIPS-emulated
worker each ran for 15 seconds at both +1% and −1% simulated drift through four 25 ms scheduling delays without restarting. On the board, desktop speech went through PipeWire, HDMI and the playback DMA. HDMI audio was audible. With the 4,096-frame ring, one session submitted 2,591,488 frames (53.99 seconds). The board sampled 41.13 seconds of uninterrupted active playback with zero underruns. When the source stopped, the capture timed out and the output ring emptied. ALSA closed and the original mixer setting returned. [Desktop speech](../../../scratchpad/hdmi-20261120/desktop.log) · [Sustained playback](../../../scratchpad/hdmi-20261120/large-speaker.log)

Some sources suspend HDMI audio between applications. When a qualified 48 kHz stream leaves the running SPIN capture empty for 100 ms across multiple reads, the viewer asks the receiver to pulse its local audio FIFO for 20 µs. The receiver checks the current stream on its capture thread. It allows one pulse at startup and requires two seconds between attempts. The viewer earns another pulse after 48,000 frames reach the speaker queue. Older receiver modules keep the ordinary ALSA reopen behavior. The `status` fields `audio_fifo_resyncs` and `audio_fifo_epoch` count applied pulses and identify the last playback generation. `audio_fifo_status` and `audio_fifo_irq` show the raw FIFO and interrupt status before and after the pulse.

At 720p60, three independent desktop clients advanced the projector's speaker DMA in one HDMI session, with seven seconds between clients and no silent playback keeping HDMI awake. [Three-client hardware trial](../../../scratchpad/hdmi-20261120/finalgap720-stage.log)

The exclusive session also accepts `HRX_AUDIO_RETRY` with the same epoch and cooldown as `HRX_AUDIO_RESYNC`. It reads the live FIFO status immediately before the pulse. The start threshold must have been passed (bit 2) and underflow or overflow must be set (bit 3 or 4). Otherwise it returns `EAGAIN` and preserves the epoch. The status attribute `audio_fifo_live` reports the worker's most recent FIFO sample. One on-board reset changed FIFO status from 0x0d to zero. A separate capture had zero live status with interrupt bits 0x1f still latched. The native and MIPS host regression covers all 32 low-bit combinations. [On-board reset](../../../scratchpad/hdmi-20261120/listen/volume-retry18.log) · [Interrupt latch](../../../scratchpad/hdmi-20261120/video-chroma420-events.log) · [Regression test](tests/audio_fifo.c)

```sh
luxhdmi status                # passive; plugged is source +5V, vin=1 means active capture
luxhdmi watch                 # foreground; Ctrl-C restores pads and plane
luxhdmi watch --source-vflip  # foreground direct scanout for an already vertically reflected source
luxhdmi start                 # start capture in the background, leave picture hidden
luxhdmi show                  # show an existing session
luxhdmi hide                  # hide its picture, keep capturing
luxhdmi stop                  # end that session
```

The optional `--source-vflip` mode points the display engine at VIN's active capture buffer.
It avoids both pixel copies and preserves the row order transmitted by the source. The source
must reflect its own output vertically for upright projection. VIN and the display engine
share a single buffer in this mode. Settings › Inputs › HDMI direct output enables this
mode on subsequent menu launches. The default Off uses the upright viewer for generic sources.

The default module and `/dev/luxhdmi` keep the 720p60 profile. Enabling module parameter
`trial1080=1` also exposes `/dev/luxhdmi-1080` under the same exclusive lock. Only
`luxhdmi watch --source-vflip` opens that endpoint. Opening it after a standard session
offers the 1080p60 EDID with 720p60 fallback. Opening a standard session after it offers
the standard EDID. Reopening the same viewer with a compatible signal skips the HPD pulse.
The sysfs `edid` binary configures the standard profile and `status` reports the selected
profile in `direct1080`. An older module without the optional endpoint works at 720p.

The 1080 path requires progressive CTA VIC 16 geometry, 2200×1125 totals, 44×5 sync,
192×41 offsets and PHY clock class 3 at 8 bpc. VIN stores full 1920×1080 4:2:2 video in
two 2,088,960-byte tiled planes (storage height 1088). DE scales the captured lines to
the 1280×720 panel using separate vendor 1.5:1 filter coefficients. The corrected CPU
and SCPU copy paths still accept 720p only. The SHA-256 of the generated extended EDID
is `b9a9039dd6e266a48a9c1c5c52b2bc0fec48729fac6b2f267cdbc53c404398dc`.
This is an opt-in path undergoing board qualification.

The optional file `/var/lib/luxmips/hdmi-sharpness` contains one decimal grade from 0 through 10.
The stock Standard grade is 5. The viewer reads it once at session start. When the video becomes
visible, it saves the current hardware value, applies the selected grade to the main video plane
and checks readback. Hiding the plane or ending the session restores the saved value. Omitting the
file keeps the existing picture setting. This works with both the upright and direct viewers.
The stock register mapping is documented in [DE_PQ.md](../../../docs/linux/reverse/DE_PQ.md).
Host and QEMU tests exercise the indexed-port protocol in `luxmips/src/luxhdmi/test_sharpness.c`.

For scoped hardware diagnostics, write a **single** probe name to the sysfs `diagnostic` attribute
while idle, then read its result. `gates` opens and restores only the SYS clock bits. Separate
`controller-status`, `ddc-status`, `phy-status`, and `vin-status` probes open their respective gate and
read exactly one register. `vin-status` first reads PHY `0x00` and reads VIN only if the PHY reports a
pixel clock; otherwise it returns `ENOLINK` and reports the PHY word. Each checks gate readback and restores the gate mask. Those five probes
never request an IRQ, switch pins, reset a device, start DMA or enable another probe. While `vin_left`
is set, the probes that power the PHY without capturing (`phy-base`, `mode-timing`, `mode-eq`,
`mode-config`) return `EBUSY` (see "What remains after such a stop" above).

A separate `edid-poll` diagnostic requires `ddc=1`, source +5 V, the baseline strap, and an idle
DDC IRQ. It configures the I2C3 slave at address 0x50, reserves the interrupt without unmasking
it and issues the vendor 100 ms HPD pulse. Process context samples for up to 7 s or 256 events,
including when HPD remains low immediately after release. It records the input levels at four
points (pre-pulse, low, released, end); bits 0, 1 and 2 are T21/HPD, T22/SDA and T23/SCL.
`edid-gpio` is the same bounded test with a GPIO open-drain pulse instead of the controller's
HPD output. It requires T21 to start as a GPIO input, drives low and switches back to input.
The result reports sample count, serviced events, completed read STOPs, bytes queued to FIFO,
and restoration of HPD, pins, clock masks and the IRQ mask. The diagnostic services the FIFO through
the existing golden-profile DDC core. A STOP with SEND disabled preserves unread RX offsets;
a simultaneous read SELECT consumes that offset. After an active transmit, STOP flushes the TX
FIFO. After HPD the first 850 ms are polled with a short delay and scheduling enabled. A read burst during streaming reopens fast polling for 20 ms. Two short reads alone cannot end the initial EDID service early. The service consumes the received offset at the first read address
(0xa1), handles W1C flags separately, and bounds FIFO flush/fill. The read-only `events`
attribute reports the first 24 callbacks with microseconds since HPD release, address, ISR/ISR1,
FCR/HSR/control at entry and exit, actual RX offset, and first FIFO byte written. Bytes queued do not measure bytes
consumed at the source. This probe does not open the full receiver or access PHY/VIN/DMA.
The bounded poll cannot recover a CPU stalled within a peripheral MMIO transaction.

For driver bring-up, sysfs `enable` and `regs` remain available; `regs` lists VIN only while the PHY reports a pixel clock. Raw writes to `enable` require
the caller to reserve the shared DMA pool. Managed sessions reject competing sysfs writes with EBUSY.
The kernel checks the full hardware DMA aperture at 0x05800000–0x05ffffff against Linux System RAM
before enabling VIN, including on larger-memory kernel builds. The qualified path requires `ddc=1 capture=1 out420=0` and an explicit `stream=1`. It accepts measured 1280×720p60 and stores 4:2:2 tiles.
A replacement EDID of 128 or 256 bytes can be written to `edid`; it takes effect after the next HPD pulse.

### Completed-frame handoff for the direct viewer

An exclusive direct viewer can issue `HRX_PRESENT_ENABLE` immediately after opening its session.
VIN then captures one frame per arm into two fixed tiled 4:2:2 slots at `0x05800000` and
`0x05bfc000`. Each slot holds one 1920×1088 padded frame. The two DE coefficient pages follow
the slot area. The driver reserves each capture range and checks actual and queued DE addresses
before selecting the next writer. Legacy viewers retain continuous capture.

During the initial six-second acquisition window the PCM profile can advertise its EDID once
more. A connected source must still lack a qualified mode after two seconds and the previous
probe must have restored its controls cleanly. The driver leaves at least two seconds for the
source to respond. The status counter `cold_reoffers` counts these extra HPD pulses.
If the powered PHY measures a stable advertised TMDS clock before the first frame,
the driver can extend EQ training to twelve seconds from acquisition start.
`training_granted` records the extension. Repeated clock changes share that fixed deadline.

If the first six seconds expire without an advertised clock and the capture still has
+5V, the PCM session offers EDID one final time. The remaining six seconds include
any further EQ work. Disconnect, cancellation and a register restoration failure
still end the corresponding attempt immediately.

After VIN reports FINISH and the capture engine is idle, `poll` signals a readable ticket.
`HRX_PRESENT_FRAME` returns the token, geometry and Y/C addresses. The viewer commits both
planes together at vblank, reads back the active addresses and submits `HRX_PRESENT_DONE`.
The kernel independently verifies the active and queued DE banks. A hidden viewer can retire a
ticket with zero addresses once both banks have disabled the plane. A token issued before a
source interruption stays reserved until the viewer retires it or releases its session.

The status fields `vin_writer`, `de_active_y` and `de_shadow_y` report physical luma
addresses observed at handoff. A zero writer means that DMA is idle. After a session, a writer that
stays set names the frame that a VIN stopped without a pixel clock may still write (`vin_left=1`). `vin_presented` counts
accepted visible retirements since module load. Input timing and completed display cadence
can differ when the two-slot handoff has to wait for the panel.

### First frame on VF320

Keep the mode detector on the active width and height selectors while VIN captures.
A 720p source on this board reported 344 active lines with the original vertical
selector restored, even though the PLL stayed locked and the totals stayed at
1650 × 750. Restore the selectors after capture, including on an error.
`tests/md_capture.py` exercises capture and restore for all eight selector settings.

On the first activation after boot, PHY offset 0x20 can read zero with the
receiver idle, then 0x68686868 after the saved value is written back. A second
write of zero on the board produced the same readback. For that exact idle
transition the stream keeps its capture result and records `cold_phy20` in
the diagnostic. Other mismatches still fail restoration.
