# HDMI input (HDMI RX + VIN) on the VF320, reverse engineering and Linux driver

2026-11-17. Source of truth: the vendor `libviddrv.a` (HCRTOS SDK 2024.02, `SDK-rtos/components/
prebuilts/sysroot/usr/lib/`), which the working custom HCRTOS builds #84-#113 linked; HDMI-in worked
there. The vendor Linux SDK has no native driver: on Linux the AVP runs HCRTOS and
`avp-proxy` forwards `/dev/hdmi_rx` ioctls, so there is nothing to port from it.

Status: all 1260 writes from the ported core appear in order among the 1271 vendor writes for both 720p60 and 1080p60. The vendor performs 11 additional writes of unchanged values. On Nov 18 the board detected connection and disconnection.
The first active capture froze before a durable progress trace. A bounded DDC-only probe subsequently delivered the exact 256-byte EDID to NVIDIA. The board subsequently received a physical 720p frame. The qualified Home → HDMI path then displayed the moving laptop source.

## 1. Result in one screen

| Item | Finding | Evidence |
| --- | --- | --- |
| Controller | **Synopsys DesignWare HDMI RX** (1.4 class) at `0x18810000`: `SETUP_CTRL`, `PLL_LCK_STS 0x30`, `MD_*` mode detection `0x140..0x180`, `PDEC_* 0x300..0x3cc`, `HDCP_* 0xc0..0xfc`, interrupt banks `0xf78..0xfec`, `DMI_SW_RST 0xff0`, `DMI_DISABLE_IF 0xff4`, CEC `0x1f00` | DWARF struct/bitfield names = Synopsys names; pointer table `JyQaZaOw@hdmi_rx_ctrl_lld` |
| PHY | HiChip analog PHY at `0x18814000` (not Synopsys): clock detect `0x54`, reference counter `0x0c`, PLL `0x30`, EQ `0x18/0x1c`, per-lane histogram `0x100..0x17c`, lock `0xb4/0xb8` | `T_HDMI_RX_PHY_REG_*` DWARF, decompiled `hdmi_rx_phy_hal.c` |
| Video DMA | VIN, HDMI instance, at `0x18862000`, tiled output (32x16, = DE tile mode 0) or line output, RGB to YCbCr matrix, 4:4:4 to 4:2:2/4:2:0 | `T_VIN_HAL` DWARF, `RvfUofzs@video_in_hal` |
| Clocks | SYS `0x1880008c` (1 = gated): bit 9 VID_HDMI (VIN), bit 11 HRX, bit 12 HRX_IAUDCLK; DDC slave: `0x18800060` bit 27 (I2C4_CLK) | `hdmi_rx_dev_open` (clk 67, 68, 65), SDK `hc_clk_gate.c` |
| Resets | SYS `0x18800084`: bit 13 PHY (10 ms pulse), bit 12 DDC I2C, bit 2 VIN (10 ms pulse) | `ARLBJuco`, `hc_hdmi_i2cs_deinit`, `tAYpxTUW` |
| IRQs (Linux hwirq = RTOS - 8) | HRX 45, HRX hot-plug 60, VIN (VID_HDMI) 56, DDC I2C3 43, GPIO 0 | `components/ld/hc16xx/peripherals.ld`; checked with IR 19 and musb 50-53 |
| Pins | T21 = HPD and +5V sense (function 0 GPIO 117 input; function 3 = controller HPD output); T22/T23 function 8 = I2C3 = DDC SDA/SCL; **today T22/T23 are function 4 = UART0** (console) | device DTB `hdmi_rx`, `hdmi_i2cs@3`; live `0x18800574 = 0x04040000`; reference schematic DB-D3100 |
| EDID | served by the I2C3 controller in slave mode, address 0x50 (0xa0/0xa1), E-DDC segment 0x60; ISR fills its FIFO | SDK source `drivers/i2c/hdmi_i2c_slave.c` |
| Vendor path on this projector | `HDMI_RX_VIDEO_TO_DE_ROTATE`: VIN -> JPEG encoder -> ES decoder with rotation -> DE. The direct path `HDMI_RX_VIDEO_TO_DE` exists (VIN frame straight to the DE) | app `hdmi_rx.c:639`, emulation |

## 2. Pins, power and the console conflict

Reference board: HDMI pin 19 (HPD) goes through 4.7k + 100R to `HRX_HPD` = T21 ("L: disconnected,
H: connected"); pin 18 +5V has 2.2k; SCL/SDA (pins 15/16) have 2.2k pull-ups to 5V and go to T23/T22.
The vendor reads T21 as GPIO 117 (bank 3: input `0x18800350` bit 21) to see the source (+5V
through the HPD network). For the HPD pulse it sets `SETUP_CTRL.hot_plug_detect = 0`, switches T21 to
function 3 (the controller drives it low), waits 100 ms, sets `0x0f000001`, and switches T21 back to
GPIO input; the line rises again through the board network.

**T22/T23 carry UART0 today.** Serving the EDID needs them in function 8; then ttyS0 is dead until the
driver restores function 4 (it does on stop or module unload). With the serial breakout in the HDMI
socket the pads see the adapter, not a source. The cable test therefore needs: breakout out, real
HDMI cable from the laptop in, all access over SSH.

## 3. Vendor flow (emulated)

Order of calls for `open -> SET_EDID -> SET_VIDEO_DATA_PATH(1) -> SET_AUDIO_DATA_PATH(203) -> START`,
then the `hrx` task (`iuzUSGfx@hdmi_rx_api:345`) on the connect event `0x20`:

1. **open**: ungate clocks 67/68/65; T21 GPIO; `DMI_DISABLE_IF = 1`, 1 ms, `= 0x1ff`, 1 ms;
   `DMI_SW_RST = 0xff`; CEC init (`0x1f00`, logical address 0); ISR on HRX_INTR.
2. **start**: DDR arbiter `0x18801010 &= 0xdffff3ff`, `0x18801080 = (x & 0xffff00ff) | 0x2000`;
   `0x2c0 = 4` (vendor register, not Synopsys); EDID slave init + 256-byte EDID; PHY reset pulse;
   GPIO interrupt on T21.
3. **connect** (`wKNgHRIL@hdmi_rx_ctrl_lld:960`): PHY base setup (`LIDXZPXh`), interface reset, CEC,
   HPD pulse, PHY calibration (`IxTWGVZv`), controller init (`ouLgRRqT`), wait `PLL_LCK_STS` (31 ms),
   wait `0x418` bit 0 (1 s), compare measured clock counter with the programmed reference; repeat on
   mismatch (the vendor loops forever).
4. **PHY calibration**: wait TMDS clock (`PHY 0x00` bit 1); classify the clock from 10 samples of
   `PHY 0x54[15:0]` (spread < 6, value > 34) against 16 classes x 4 deep-colour factors (counter
   ~= 11880 / MHz: 74.25 MHz -> 160, 148.5 -> 80); program the byte-swapped reference into `0x0c`; wait
   PHY state 8; up to 4 analog profiles (`equ_nc_peac` 1/7/15/10, 10 or 32 EQ settings): per setting
   trigger a measurement (`0xf0` bits 11:9 low then high), read 16 histogram bins per lane, score the
   longest circular run of empty bins; pick the best setting per lane, accept by an empty-setting
   threshold; then pulse bit 31 of `0x104` per lane (60 ms), wait channel lock (`0xb4` bits 9/25,
   `0xb8` bit 9), final writes `0xa0 = 3, 0xb0 = 0x80098, 0xa0 = 0x83, 0xac |= 0x11000000,
   0xb0 = 0x380030`.
5. **controller init**: HDCP off and 40 key slots loaded with zeros (no key on this unit), error
   protection, packet decoder `PDEC_CTRL = 0x9fff9131`, audio FIFO thresholds, CEA video config,
   clear all interrupt status banks.
6. **mode**: CEA video reset (`0x400` bit 31, 200 ms), AVI InfoFrame (`PDEC_AVI_HB/PB`), DVI detect
   (`PDEC_STS` bit 28), timing from the mode detector with 100 ms dwells on the source selectors:
   `htot = MD_HT1[31:16]`, `hofs = MD_HT1[15:0]`, `hact = MD_HACT_PX` (with `MD_HCTRL1` bit 5 clear;
   set = the value the vendor calls h_sync), `vtot = MD_VTL`, `vofs = MD_VOL + 1` (`MD_VCTRL` bit 4
   clear) and `vsync = MD_VOL + 1` (bit 4 set), `vact = MD_VAL`; polarity from `HDMI_STS` bits 8/9.
7. **VIN** (direct path): reset, `CFG0` RGB888 in, high-8-bit, three-line, 4:4:4 -> 4:2:2, sync
   polarities; RGB->YCbCr full-range BT.709 (`0x20..0x34`: 0.2126/0.7152/0.0722, chroma +128);
   `CFG1` tiled (bit 31), pitch in 32-pixel tiles, `vcount_len = vtot`; windows `0x70..0x84`
   (h active `hofs..hofs+hact`, v active `vofs..vofs+vact`); buffers `0x50/0x58` (Y) and
   `0x54/0x5c` (C); enable bit 0, latch bit 31.
8. **arm**: PHY `0xec |= 0x7700, 0x770000`, clear interrupt banks, mode-detect thresholds
   `MD_HCTRL1 = 0x200`, `MD_HCTRL2 = 0x2300`, `MD_VTH = 0xcd2`, then the vendor unmasks interrupts.

The shipping projector selects audio path **206**. The custom SDK experiment used path 203.
Section 11 describes the input driver needed for Linux playback.

## 4. Orientation (panel is mounted upside down)

The VIN cannot flip (no such field in `T_VIN_*`, pitch is unsigned). The DE video plane has no known
vertical flip; its vertical increment is a signed field (untested idea: negative increment). The vendor
flips through its JPEG round trip (`DE_ROTATE`). Options, cheapest first: (a) CPU copy with a tile-aware
vertical flip (720p 4:2:0 = 1.4 MB/frame), (b) test the signed DE vertical increment, (c) flip the panel
scan direction in the panel controller (system-wide: OSD and decoder would then stop flipping),
(d) JPEG encoder + decoder like the vendor (adds latency). The original direct-display path exhibited the inversion on hardware. The installed foreground viewer applies the correction described in §10.

## 5. Method and evidence

- Ghidra 12 headless on the linked `viddrv.elf` (DWARF applied: types, fields, globals); function names
  are obfuscated, so functions are cited as `obf8@cu:line`. Script and grouped output were not kept;
  regenerate with `/opt/ghidra/support/analyzeHeadless ... -import viddrv.elf`.
- Unicorn emulation of the real vendor code: `clean_dev/linux_modern/hdmi-rx/tests/run_vendor.py`
  (uses `scratchpad/re-20261116/de/{viddrv.elf,emu.py}`). **Unicorn drops the branch target when a
  memory hook fires in a delay slot** (`jr ra; sb ...` returns to pc 0); `tests/emu_hrx.py` traces
  MMIO with a code hook that decodes loads/stores instead. The register model says: +5V present,
  clock present, PLL and channels locked, HDCP RAM ready, AVI received, fixed mode values.
- Decompiler losses confirmed against the trace (follow the trace): set-then-clear of `0x104` bit 31,
  the two-write EQ trigger on `0xf0`, intermediate writes in `FtbXdGMs`.
- `tests/host_trace` runs `hdmirx_core.c` against the same model; `tests/compare.py` diffs the writes:
  **1260/1260 in order** (720p60 and 1080p60). The vendor's 11 extra writes are same-value VIN
  read-modify-writes.
- Live reads only: HRX clocks gated (`0x1880008c = 0xffff9e7f`), T21 = 0 (no source),
  `0x18800094` bit 18 already set (vendor setbit for `hdmi_i2cs@3`), intc enable for hwirq 32-63 at
  `0x1880003c`.

## 6. Driver

`clean_dev/linux_modern/hdmi-rx/` (README there): `hc16xx-hdmirx.ko` for `7.4.0-rc2-vf320-drm1`,
EDID `edid-luxmips.bin` (1280×720p60 preferred, mandatory VGA fallback, 8-bit RGB, no audio descriptors),
user tool `luxmips/src/luxhdmi`.

## 7. Open

Continuous playback and image alignment; whether `0x2c0`/`0x418`
mean what the vendor code implies; VIN 4:2:0 output with DE tile mode 0; colour range/matrix on the
plane; vertical flip; audio; CEC; HDCP (no key, unprotected sources only); IRQ-driven buffering.

## 8. LuxMenu integration (2026-11-18)

Home → HDMI polls the passive +5 V status. It shows whether capture is available and can open
`luxhdmi watch` in a stream-enabled build. The helper takes the shared LuxPlay/LuxCast pool lock and owns an exclusive
`/dev/luxhdmi` file until exit or disconnect. Kernel teardown returns the original mux and clock
settings. The drm1 boot hook and stage/install target are in `luxmips/src/luxhdmi/Makefile`.
The board reported both cable states. The first active watch timed out after 115 seconds with a frozen
projection, requiring a power cycle. Neither a locked signal nor a projected frame was recorded.
The port had added a controller read at 0x18810ffc, a DDC startup reset and early IRQ unmasking;
the vendor traces/source do not use those operations in that order. They were removed or reordered.
The precise offending operation is unresolved. The initial recovery profile disabled the active path (`stream=0`) while reporting cable presence. Section 10 records the qualified replacement. The `diagnostic` sysfs
attribute can isolate individual blocks without starting DMA. The subsequently tested controller and DDC gates restored exactly (SYS60=0e0c0f8e,
SYS8c=ffff9e7f). Independent reads returned I2C3_HSR=01 and SETUP_CTRL=0f000c00 while
`state=off`, `plugged=1`, `vin=0`.

**VIN and its pixel clock (2026-11-23, fourth revision of the fix, not run on the board).** The
offending operation is still unknown. The vendor code points at VIN accesses made after the source
left (`clean_dev/re-ghidra/FINDINGS.md`, HDMI RX item A1).

What the vendor does, from the emulated `libviddrv`:

- Its unplug, PHY-unlock and mode-change interrupts park the PHY PLL on its reference clock
  (`0x30 = 0x0187000d`, `0x2c = 0x01001e00`) and poll PHY `0x00` bit 1 up to 2001 times. They
  disable VIN only if a clock appears.
- `hdmi_rx_stop` disables VIN with no check at all, sleeps 60 ms and resets the PHY with plain
  stores (SYS `0x84 = 0x2000`, then `0`). Its unplug task does the same, also after a park that
  found no clock. Neither polls VIN's busy bit or resets VIN. `vin_drv_open` skips the VIN
  sub-reset while VIN is busy (one read, no wait).
- Its VIN interrupt (`fgPSurFQ`) reads the status, votes +5V before its acknowledge, and returns
  with the status pending when +5V is gone. It never checks the clock: with +5V present and TMDS
  gone it reads, acknowledges and programs VIN as usual. On a level-sensitive controller it is
  entered again for as long as the line stays up. In the emulation only the T21 interrupt's VIN
  disable lowers that line, and only after a park that found a clock.

Board evidence that a VIN access without a clock stalls: a 720p link loss on 2026-11-20 gave
`rc=-67` with a VIN idle phase of 8490 ms (`scratchpad/hdmi-20261120/after-cold-recovery.log:210`).
That build's stop could take about 120 ms at most and ran no reset (a reset would have returned
`rc=-145` or `-5`). The likely cause is that its first VIN access stalled the CPU until TMDS
returned.

The drm1 interrupt controller (`arch/mips/hc16xx/irq.c`) cannot mask a line in hardware:

- It has no `irq_mask` and no `irq_disable`.
- It uses `handle_percpu_irq`, so `disable_irq()` only sets a flag. Only `free_irq()` clears the
  enable bit.

A handler that leaves its line up therefore hangs the uniprocessor board. The module now copes
without a kernel change:

- **Interrupt.** It reads PHY `0x00` first and touches no VIN register without a pixel clock. Each
  call ends with the status acknowledged (checked by a second read), with `IRQ_NONE`, or with the
  line's enable bit (SYS `0x3c` bit 24) cleared; the interrupt is used only where the device tree
  puts that bank there. The bit is also cleared by the 33rd call of a burst whose calls each begin
  within 250 µs of the previous return, however long a call takes, or by the 33rd call in one
  jiffy, so a storm ends after 33 calls (at most 65 across a jiffy boundary when calls are spaced).
  The capture then ends: `irq-noclock`, `irq-nolink` and `irq-stuck` as a loss (relock),
  `irq-flood` with `EPIPE` (relock). Whether real error interrupts can reach 33 is unmeasured.
- **Loop.** An input error whose link check then fails (an unplug) ends the capture as a loss; VIN
  is not read again without the clock.
- **Stop.** With the link up, VIN is disabled in the vendor's `hdmi_rx_stop` order. After a loss it
  is stopped in the vendor's interrupt order. VIN gets up to 100 polls of 1 ms to finish its frame,
  and if it stays busy it is reset (SYS `0x84` bit 2), only while the PHY reports a clock.
- **Against the vendor.** That busy wait and the reset, at the stop, at the next start and in the
  polled 1080p retry, go against the vendor, and FINDINGS A2 recommends not resetting. They are kept
  because the previous receiver found VIN still busy 100 ms after its stop in 9 sessions at 1080p on
  2026-11-20, and its reset recovered each. `tests/vin_guard.py` checks the difference step by step.
- **No clock.** Without a clock VIN is left as it is: still enabled in continuous mode, aimed at its
  last frame in the shared pool (`stop-no-clock`), or disabled but possibly busy (`stop-busy`); a
  reset that did not take (`stop-reset-failed`) ends the viewer with `hardware-error`. Its clocks
  stay ungated, and `vin_left` and `vin_writer` report the state. Every diagnostic probe that powers
  the PHY (`phy-base`, `mode-*`, `vin-*`) is refused until a capture session, which owns the pool,
  stops VIN.
- **Start.** At the next start, including after a module reload, VIN is stopped from its registers
  with the source's clock. A reloaded module recognises the case from VIN's clock left ungated and
  takes references on the open VIN and receiver gates, so that capture gates them again and later
  loads start clean.
- **Diagnostic reset.** The `vin-reset` probe re-checks the clock after its 10 ms VIN sub-reset
  and configures nothing without it (the vendor's `vin_drv_open` does not check).

The kernel-side fix (`irq_mask`/`irq_unmask`/`irq_disable` and `handle_level_irq`) is a separate
proposal, not applied. Details and tests: `clean_dev/linux_modern/hdmi-rx/README.md`, "VIN stop,
interrupt and pixel clock".


## 9. HDMI source negotiation (2026-11-18)

A physically connected NVIDIA laptop reported its HDMI-A-1 connector connected and returned exactly
the 256-byte LuxMIPS EDID through DRM (SHA256 `3dda7123ff30a358cb10a2fda9edfe497b23e7227059a339a4c7137b56acbee1`).
An independent combined transfer on its I²C bus 2, address 0x50, read the expected eight bytes at
offset 9 (`43 00 00 03 00 00 00 12`). Full VIN capture was disabled for this test. HPD changed
high → low → high, the DDC UART pads and clock masks restored, and the menu remained available.

The failing event captured before the fix had read address 0xa1, ISR 0xf0, one RX byte and SEND off.
The portable DDC handler had flushed the unread offset on STOP. The factory ISR at 0x800956a4–b0
only flushes when SEND is on. Preserve the byte on write STOP; process an already-pending read SELECT
in the same callback. A bounded fast poll covering NVIDIA's first queries (300–850 ms after HPD)
serves the first bytes in time. Exact receipt: `scratchpad/settings-hdmi-20261118/offset-host.log`.
A matching EDID proves display identification. Captured video, orientation and HDMI audio remain separate checks.


## 10. Physical 720p acquisition and VIN capture (2026-11-18)

The connected NVIDIA output read the 720p-only EDID and transmitted 1280×720 at 74.25 MHz.
With RX clocks ungated and PHY base setup alone, the receiver already indicated PLL/lane lock
but reported spurious active dimensions. Clock class 2, EQ profile 0 and calibration of all three
lanes then gave a stable 1280×720, totals 1650×750, sync 40×5, offsets 260×25. The final factory
FIFO-reset sequence at PHY 0xa0/0xac/0xb0 was unnecessary for this result. The reduced sequence
never writes these registers and restores the touched controls. PHY 0xac remained 0x1f000000
before, during and after the successful test.

In a separate test, local VIN interrupts and hwirq 56 stayed masked. The driver checked that the
8 MiB pool at 0x05800000 did not intersect Linux RAM, then bound its two 921600-byte planes
and verified the address registers. A finished one-shot DMA changed all eight sampled triplets.
The coloured bars matched the changing laptop source. A second captured image included an
unexpected ~368-pixel black section. Another attempt timed out with the VIN stopped and its
registers restored. Receipts in `scratchpad/settings-hdmi-20261118/`: `eq-min.log`,
`one-frame.log`, `two-frames.log` and `frame-a.png`.

The SDK names both pixel-window selectors. In VIN CFG0 bit 20, 0 selects VIN_ACTIVE and 1
selects EXTERN. In bit 21, 0 selects SYNC and 1 selects DE. With the measured polarity and
timings supplied to the SDK emulation, it programs CFG0 0x000e0126 (positive H/V, SYNC and
VIN_ACTIVE), horizontal active 260–1540, vertical active 25–745, sync lengths 40 and 5.


Adding the vendor CEA realignment before VIN capture resolved the horizontal blanking on the
laptop pattern. The isolated `vin-cea` command first sets CEAVID_CONFIG ignore-frame count 10
and realignment threshold 1, pulses bit 31 for 200 ms, and restores the saved register after
capture. All eight centre samples then matched the transmitted blue, black, white, yellow, cyan,
green, magenta and red. DMA finished, both gates and the writable control fields restored, and
Home stayed active. See `vin-cea.log` and `vin-cea.png` in the same receipt directory.

The subsequent Home → HDMI session kept the laptop framebuffer active throughout direct acquisition.
With the CEA realignment and continuous VIN mode it progressed from 42 to 247 completed captures
with zero dropped frames. Five independent reads across eight stripe centres matched successive
phases of the moving laptop pattern. The DE plane control read back 0x20a20500 while LuxMenu
reported the HDMI app in front. The hardware receipt is `watch-session.log`.


The moving source was visible on the projection. Its fixed upper-left arrow and TOP label
appeared in the lower-left corner, establishing vertical inversion on the direct video-plane
path. Holding Back returned to Home with `state=off`, `clocks=0`, `vin=0` and ALSA closed.
The release hook enables managed 720p60 capture through `ddc=1 stream=1`. This test used
unprotected HDMI video. HDMI audio remains open.

The foreground viewer now reflects rows in the tiled 4:2:2 source and presents alternate output
pages at vblank. The moving image and the upright upper-left label were confirmed on the panel.
All 1,863 marker samples on the active page matched the source. In the Home → HDMI test the
coprocessor prepared all 399 queued pages at 21.2 fps, averaging 37.9 ms per flip. The CPU
fallback took about 77 ms per flip. VIN reported zero dropped captures. Holding Back released
the display and receiver clocks. Receipts are `scpu-session.log` and `scpu-first-rate.log` in
`scratchpad/settings-hdmi-20261118/`.


A second, opt-in path moves the vertical reflection to the source. KDE native replication to
HDMI-A-1 with `rotation.flipped180` reversed the order of two coloured markers at VIN. In
`watch --source-vflip` the active DE luma address remained `0x05800000`, the VIN capture buffer.
The Plasma desktop mirrored at 720p60 preserved the internal 3840×2400/120 output. A native
SDL test window on that desktop changed three spatially distinct luminance patches each frame.
With 7,557 samples across four seconds, the active buffer contained 240 distinct changes.
In a separate register sample VIN completed 241 captures in 4.02 s with no new drops. The
shared buffer may be written while the panel is scanning it; these measurements certify buffer
updates. Receipts are in `scratchpad/hdmi-kde-live/{highres-rate,rotation,direct-install}.log`.


## 11. HDMI audio capture on drm1

The shipping application sets audio path 0xce (206) at `0x80045a14`. This selects the SDK's
SPDIF-input DMA group with I2SO and SPDIF output. The factory audio setup at `0x801b02a0` opens
`/dev/sndC1spin` and configures the output. The recording thread at `0x801afdb4` requests the
incoming channel count, sample width and sample rate, then transfers PCM from the receive ring
and handles compressed IEC 61937 bursts separately.

The missing Linux component is the **SPIN receiver and capture DMA**. Factory
`spin_platform_hw_params` at `0x802fb81c` writes the 29-bit DMA address at physical
0x1880a400, ring length in 16-byte units at +0x04, period at +0x10, format/source at +0x18
and receiver clock divider at +0x1c. The stereo path accepts 16-bit or 32-bit interleaved
samples. The transfer routine at `0x802fb5a4` handles wraparound and updates the read index
at +0x08. The SDK archive `libauddrv.a` includes `spin_platform_hw_params`,
`spin_platform_trigger`, `spin_platform_transfer` and `spin_platform_interrupt_isr`.
These belong to the RTOS driver.

In the drm1 release source, `clean_dev/linux_modern/artifacts/linux-mainline-drm1/repro/external-source/audio/kernel/vf320_pcm.c`
registers one playback stream and zero capture streams. The current driver under
`clean_dev/linux_modern/audio-port/kernel/` does the same. Its audio DT window starts at
0x1880a000 and spans 0x200 bytes, ending before SPIN. The existing ALSA 48 kHz S16 stereo
playback travels through I2SO/SPO to the companion and speaker. SDK direct bypass routes
to I2SO or SPDIF bypass the playback volume control and have no accepted Linux implementation.

The default video EDID has a CTA video block and HDMI vendor block, with the basic-audio flag
clear and no Audio Data Block. The minimal accepted 720p receiver sequence does not initialize
an audio sampler. Supporting two-channel LPCM needs a capture endpoint for the receiver DMA,
verified HDMI audio packet/clock and source routing, then bridging to the existing playback
endpoint with its current volume. A separate audio-capable test EDID and matching source PCM
would allow capture to be qualified independently. No receiver audio, EDID or gain settings
were changed during this inspection.

### November 18 capture diagnostics

The running playback driver pulses a shared audio reset on PCM open and prepare.
The optional `snd-vf320 spindiag=1` diagnostic uses that driver's mutex and the
14 existing audio clock references. It rejects an open playback stream. With
the parameter omitted the diagnostic creates no sysfs files and claims no SPIN
resources. A sysfs write of `capture` to the platform device's `hdmi_capture`
runs a single receive-only window of up to 200 ms. Reading it reports status,
pointer movement and stereo peaks. Sibling `hdmi_samples` returns the captured
little-endian sample bytes from the 64 KiB coherent ring.

The factory's `spin_platform_trigger` uses SND +0x004 bits 3, 11 and 19. A live
idle Linux snapshot had control 0x00000f03, IRQ0 0x00004000 and IRQ1 zero.
The trial preserves the pre-enabled bit 11, masks the SPIN-specific IRQ enables
while polling the producer at SND +0x40a and restores prior register settings.
No signal is written to the speaker by this operation. The firmware function at
0x801ad79c calculates the incoming sampling rate from the low 20 bits of CTS
at physical 0x18810390 and N at 0x18810394. The audio InfoFrame header and
first payload word are at 0x188103c4 and 0x188103c8. Read the receiver registers
only while the HDMI receiver clock is active.

Initial RAM-only 1080p trials offered either a single 48-kHz/16-bit stereo
LPCM descriptor or the two-channel factory audio descriptor, basic-audio
flag and FL/FR speaker allocation. The latter passed `edid-decode --check`.
KDE established 1080p video in both trials, but the laptop NVIDIA HDA pins
reported no ELD and receiver CTS/N remained zero. Those runs did not establish
a source audio stream. The default production EDIDs retain video-only caps.
The diagnostic targets and captured evidence are under
`scratchpad/hdmi-audio-spin/`.

### Factory input resolution and the 1080p capture candidate

The 256-byte EDID at `0x81d4ef38` in the golden firmware has MD5
`fcb11fa0d297dae8f3fe8f977e3585b5`. Its first detailed timing and native CTA VIC 16
are both 1920×1080p60. The source laptop's saved KDE profile matches the hash and records
1920×1080 at 60000 mHz. The 720p LuxMIPS profile has MD5
`324b45a053df75b72ecadffb399ee879`. Both stored KDE profiles use automatic RGB range.
[Factory EDID extraction](../../../analysis/golden_reverse/porting/hdmi/golden-default-edid.json)

The opt-in Linux candidate captures 1080p60 as 1920×1088 storage, then scans the 1080
active lines through the video plane at 1.5:1 reduction. The vendor 1080p input emulation
gives luma H/V and chroma V increment words `0x10000001`, horizontal chroma increment
`0x18000000`, and six zero phase registers. The generated 4:2:2 filter table has different
coefficients from the 1:1 table in all four scaler banks. The two tables occupy separate
pages to support atomic presentation alongside their geometry. Capture extents end at
`0x05bfc000`, below both tables. Host tests under ASan/UBSan and the MIPS build under QEMU
verified the mode gates, storage extents, scaler registers, 720p fallback and rejection of
the 1080 mode in the software-corrected viewer. Native source clock, temporal behavior,
optical appearance and cumulative errors are separate hardware checks.
