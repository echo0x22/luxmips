# HC16xx / D3100 composite video input (AV / CVBS): TV decoder, CVBS VIN, audio

2026-11-17. Static analysis of `SDK-rtos/components/prebuilts/sysroot/usr/lib/libviddrv.a`, the
golden firmware and the board documents on the laptop. The projector was not touched. Tools and
traces: `scratchpad/parity-20261117/cvbs/` (index in §12). Read `DE_VIDEO_PLANE.md` §0–§4 first for
the DE and the tile formats.

**Evidence tags**

| Tag | Meaning |
| --- | --- |
| [DWARF] | debug info of `libviddrv.a` (struct/bitfield/enum names, parameter names, line numbers) |
| [DISASM] | disassembly of the object code (`scratchpad/re-20261116/de/viddrv.tag.dis`, `fn.py`) |
| [EMU] | observed while running the vendor object code under Unicorn (`run_tvdec.py`, `run_training.py`) |
| [SRC] | vendor source in the repo (SDK drivers, uapi headers, pristine app `SDK_variants/hclinux-2024.02.y.2/.../channel/cvbs_in/`) |
| [GOLDEN addr] | golden firmware image / Ghidra output (`analysis/golden_reverse/`), runtime address |
| [DTS] | golden device tree `analysis/golden_reverse/device-golden.dts` |
| [SCH] | HiChip reference schematics `docs/hardware/boards/DB-D3100-V*/…-SCH.pdf` (not the VF320 board) |
| [DS] | `docs/hardware/datasheets/HiChip_D3100_Datasheet.pdf` |
| [PHOTO] | `docs/hardware/photos/` |
| [LIVE] | existing register dumps `scratchpad/re-20261116/live/{linux-idle-1,loader-clip-1}.vfd`, read as files |
| [GUESS] | inference not shown by any of the above |

Unlike the DE accessors, the TV decoder HAL (`src/bus/tv_dec/tvdec_hal.c`) and the VIN HAL
(`src/driver/vin/H1600/video_in_hal.c`) **do** carry register structs with bitfields in DWARF
(`_T_TVDEC_HAL_`, `_T_TVDEC_CNTR_`, `_T_VIN_HAL_`, `_T_VIN_CFG_0_`, …). Register and field names in
§3 and §6 are the vendor's own. Functions are cited `obf8@file:line` as in `DE_VIDEO_PLANE.md`.

## 0. Result in one screen

| Item | Finding | Confidence |
| --- | --- | --- |
| Silicon | D3100 has a CVBS ADC (pin 95 `CVBSADC_IN`, 10 bit, ≤ 54 MHz), a TV decoder and a dedicated VIN instance for it | high [DS][DISASM] |
| Golden firmware | contains the complete `tv_decoder` driver, but **no application code opens `/dev/tv_decoder`**; the "AV"/"CVBS training" strings are shared language-table entries | high [GOLDEN] |
| VF320 board | only candidate connector is the 3.5 mm jack **J20**; its function is not identifiable from photos or software. AV-in is **not proven** and, given the golden app, **not a shipped feature** | see §1 |
| TV decoder | byte registers at phys **`0x1884e000`**, no interrupt (status polled by a task every ~10 ticks); CVD-family register layout | high [DISASM][DWARF] |
| CVBS AFE / ADC | SYS **`0x18800180`** (bits 24–29 power-down, 15:8 DC offset/clamp), `0x18800184`, `0x1880007c` bit 2 | high for addresses [DISASM][LIVE], meaning partly [GUESS] |
| CVBS VIN | phys **`0x18864000`**, RTOS IRQ **55** = `VID_CVBS_INTR` (bank 1 bit 15), reset SYS `0x18800084` bit 3 | high [DISASM][EMU][SRC peripherals.ld] |
| Clocks | `TVDEC_CLK` = `0x18800064` bit 30 (ungated live), `VID_CVBS_CLK` = `0x1880008c` bit 10 (gated live); TV decoder reset SYS `0x18800084` bit 0 | high [DISASM][SRC][LIVE] |
| Standards | auto-detect only 525/625 lines (status3 bit 2) → NTSC or PAL; PAL-M, NTSC-4.43 programmable; PAL-60 rejected; SECAM/PAL-Nc constants present but unused | high [DISASM][EMU] |
| Frame to DE | 720(+16 pad = 736 pitch) × 480/576, **both fields woven in one buffer**, Y + interleaved CbCr **4:2:2, tile mode 0 (32×16)**, interlaced; DE shows it by **single-field bob** (top field, field fetch, vertical ×3/×2.5) | high [EMU] |
| Training | grabs the displayed Y buffer, averages a white and a black bar of a colour-bar test signal, steers SYS `0x180[15:8]` until black = 16 ± 1 and white − black ≥ 150; result kept in flash OTP by the app | high [DISASM][EMU] |
| AV audio | not through the SoC on the reference design (analog sum into the amplifier); vendor alternatives: external ADC → I2SI (GPIO_L1) → I2SO, or the JieLi BT chip's AUX input (opcodes 0xC8/0x11 = 0). Golden DTS disables I2SI | high for the options, VF320 path not determined |

## 1. Does the VF320 have an AV input?

| Evidence | What it shows | Tag |
| --- | --- | --- |
| D3100 datasheet: §2.8.1 "CVBS IN: 1 channel 10-bit ADC, clock rate up to 54 MHz"; block diagram "TV decoder", "CVBS IN"; pin 95 `CVBSADC_IN` (AI, supply `VADC_VDDA`, shared with SAR ADC pin 93) | the SoC can digitise composite video | [DS] |
| Same datasheet: audio inputs are only I2S/PCM in (`I2S_DATAI` = pin 3 `XGPIO_L1` function 2), TDM/PDM for a microphone and SPDIF in. No audio ADC | AV audio needs an external path | [DS] |
| DB-D3100 V1.1 sheet 3 "AV IN" and V2.2 sheet 4 "AUDIO_CVBS IN": jack CN5 **PJ-327F** (3.5 mm, 5 pins); `CVBS_IN` through 47 µF (TC5), 75 Ω/1 % termination (R103), R104 1 kΩ to AVDD3V3, R105 750 Ω + C81 470 pF "close SOC"; one audio line `AUDIN_INL` → C82 33 nF + R99 27 kΩ summed into the mono speaker amplifier next to `AUDIO_L` of the CS4344/ES7144 DAC | HiChip's reference AV input; its audio never reaches the SoC | [SCH] |
| VF320 board W01D3100-VF320: right edge = DC jack J4, HDMI, USB-C, **J20 (3.5 mm 4/5-terminal jack)**, USB-A, IR receiver. Around J20: R18/R19, C129/C130, D32/D33, D35, R8/R64 (several footprints look unpopulated) | J20 is the only possible AV jack. The part pattern (two R/C pairs + ESD) fits stereo audio as well as video + audio; not decidable from the photos | [PHOTO][GUESS] |
| Golden: driver present. Strings `/hcrtos/cvbs-in`, `g_sysdts.cvbs_in.buf_circui`, `CVBS IN lock …`, `CVBS IN traning …`, `tv_decoder_power_on:0xb8800180 :0x%lx`; functions open `0x801ab07c`, ioctl `0x801ab164`, auto-detect task `0x801abf58`, training `0x801ac634`, power on/off `0x801abaf4`/`0x801abb2c`, `tvdec_hal_reset` in `0x80170288` | the golden kernel is built with `CONFIG_VIDEO_TVDECODER_SUPPORT` (a slightly newer driver than the SDK library: it prints power on/off) | [GOLDEN] |
| Golden: TVDEC ioctl numbers (`0x20001b00…`, `0x40141b08`, `0x40081b0c`) occur only in the three driver functions above; `/dev/tv_decoder` (`0x81b70a88`) has no code reference; strings of the vendor app `cvbs_rx.c` (`tv_dec start ok`, `dc offset va`, `cvbs in connect`, `training start`) are absent from the 31.6 MB image | **the shipped application never uses the TV decoder** | [GOLDEN] |
| Golden strings 116 "AV" and 291–294 "CVBS training / running / OK / failed" | entries of the 23-language table that every vendor build carries; not evidence of a feature | [GOLDEN `scratchpad/parity-20261117/golden_en_strings.txt`] |
| Golden DTS: `cvbs-in { buf-circuit = <0> }`, `video-in-support = 1`, `mm-vin-fb-size = 0xff0000`; `i2si`, `i2si0–2`, `pcmi*`, `cjc8988`, `wm8960` all `disabled`; `cs4344` okay | board-family defaults; no audio input configured | [DTS] |
| `CONFIG_APPS_PROJECTOR_CVBSIN=y`, `…CVBS_AUDIO_I2SI_I2SO=y`, `CONFIG_VIDEO_TVDECODER_SUPPORT=y` | set in most vendor HC16xx projector defconfigs (`scratchpad/boot-uart-sound-20261115/bootloader-candidate/sdk/configs/*`); SDK build options, not board facts | [SRC] |
| `CONFIG_CLOSE_CVBS=y` | a **standby** option: `drivers/standby/standby.c` writes the CVBS-ADC power-down bits of SYS `0x180` before standby | [SRC] |
| Live, loader and Linux: SYS `0x18800180 = 0x0408801c` (bits 24, 25, 27–29 = 0, bit 26 = 1, DC offset `0x80`); `TVDEC_CLK` ungated; `VID_CVBS_CLK` gated | boot state of `hc_clk_disable_all()`; nobody started the decoder | [LIVE][SRC hc_clk_gate.c] |

**Verdict.** Proven: the SoC side (ADC, decoder, VIN, driver in the golden kernel). Not proven: that
the VF320 wires anything to `CVBSADC_IN`. Likely: the product does not offer AV input (no application
code, I2SI disabled). J20 is either an unused AV-in footprint/jack or an audio jack. Two cheap ways
to settle it: (a) read the label/icon next to J20 on the enclosure; (b) experiment E1 in
§10 (decoder status with and without a composite source on J20).

## 2. Blocks, interrupts, how the driver finds them

All bases are immediates in code; the device tree supplies only `buf-circuit` and `mm-vin-fb-size`.

| Block | KSEG1 | Physical | IRQ (RTOS / SoC) | Gate(s) the vendor opens | Reset | Ev |
| --- | --- | --- | --- | --- | --- | --- |
| TV decoder (byte registers `0x00–0xb2`) | `0xb884e000` | `0x1884e000` | none used (polled) | `TVDEC_CLK` (enum 55) + `VID_CVBS_CLK` (enum 66) | SYS `0x18800084` bit 0 pulse 1 ms, then decoder reg `0x3f` = 1 for 10 ms | [DISASM `KyECEJxu@tvdec_hal:65`, `geiJgRKc@tvdec_hal:252`][EMU] |
| CVBS AFE/ADC control | `0xb8800180`, `0xb8800184`, `0xb880007c` | SYS | — | (SYS, always clocked) | — | [DISASM][LIVE] |
| VIN, CVBS instance (`src_type = VIN_SRC_CVBSIN`) | `0xb8864000` | `0x18864000` | 55 = `VID_CVBS_INTR` = 8+32+15 | only 55 and 66 are enabled before it is touched → `VID_CVBS_CLK` [GUESS: clocks this VIN] | SYS `0x18800084` bit 3, 10 ms (`jCvkzUda@video_in_hal:455`) | [DISASM `xGZsrFIZ@video_in:1030`][EMU] |
| VIN, HDMI instance | `0xb8862000` | `0x18862000` | 64 = `VID_HDMI_INTR` | (HDMI work) | SYS `0x84` bit 2 (`tAYpxTUW@video_in_hal:449`) | [DISASM] |
| VIN, DVP instance (`VIN_SRC_EXT_TVDEC`) | `0xb882a000` | `0x1882a000` | 11 = `IHB_VIN_INTR` | — | SYS `0x84` bit 19 (`AdEIxuZn@video_in_hal:461`) [GUESS: belongs to DVP] | [DISASM] |
| DE HD | `0xb8808000` | `0x18808000` | 10 = `DE_INTR` | see `DE_VIDEO_PLANE.md` §7 | | |

`hc_clk_disable_all()` writes `0x18800064 = 0x3fffffff`, i.e. it leaves `TVDEC_CLK` (bit 30) and
`CPU1` (bit 31) running; that is why `TVDEC_CLK` reads ungated under every firmware [SRC][LIVE].

## 3. TV decoder register map (`0x1884e000`, byte wide)

Names from `struct _T_TVDEC_HAL_` (pointer table filled by `KyECEJxu@tvdec_hal:65` from
`0x8025e054…0x8025e0b0`) and the bitfield structs [DWARF][DISASM]. The bit layout and names
(`yc_src`, `colour_mode`, `vline_625`, `hpixel`, `hv_delay`, `ped`, `cdto`, `hsync_dto`, status 1/2/3)
match the widely licensed CVD-family composite decoder core [GUESS: vendor of the IP].

| Off | DWARF name | Bits / meaning | NTSC | PAL | Ev |
| --- | --- | --- | --- | --- | --- |
| `0x00` | `reg_tvdec_reg_cntr` (`T_TVDEC_CNTR`) | 0 `yc_src` (0 CVBS, 1 S-video), 3:1 `colour_mode` (0 NTSC, 1 PAL, 2 PAL-M, 3 PAL-CN, 4 "PAL_SECADM"), 4 `vline_625`, 6:5 `hpixel` (0 NTSC, 1 PAL, 2/3 square-pixel), 7 `hv_delay` | `0x00` | `0x32` | [DWARF][EMU] |
| `0x01` | `reg_tvdec_reg_cntr1` | 0 `ped` (7.5 IRE setup), 1 `chroma_burst5or1`, 3:2 `chroma_bw_lo`, 5:4 `luma_notcha_bw`, 6 `cv_src`, 7 `cv_inv` (only `ped` written) | `0x01` | `0x00` | [DWARF][EMU] |
| `0x02` | `reg_tvdec_reg_cntr2` | written 0 | 0 | 0 | [EMU] |
| `0x03` | `reg_tvdec_reg_cntr3` | written 0; PAL sets bit 1 | `0x00` | `0x02` | [EMU] |
| `0x08` | `reg_luma_contrast` | | `0x80` | `0x77` | [EMU] |
| `0x09` | `reg_luma_brightness` | | `0x20` | `0x1b` | [EMU] |
| `0x0a` | `reg_chroma_saturation` | | `0x70` | `0x60` | [EMU] |
| `0x18–0x1b` | `chroma_dto_inc3..0` | 32-bit **big-endian** subcarrier DTO = f_sc / 27 MHz × 2³² | `21 f0 7c 1f` | `2a 09 8a cb` | [DISASM `OrERhrDg@tvdec_hal:127`][EMU] |
| `0x1c–0x1f` | `hsyc_dto_inc3..0` | horizontal DTO, same format; accessor exists (`WFiPqedc:135`), **never called** | — | — | [DISASM] |
| `0x2e` | `active_h_start` | | `0x82` | `0x84` | [EMU] |
| `0x2f` | `active_h_width` | `0x50` (= 720 − 640 [GUESS encoding]) | `0x50` | `0x50` | [EMU] |
| `0x30` | `active_v_start` | | `0x22` | `0x2c` | [EMU] |
| `0x31` | `active_v_width` | `0x61` / `0xc1` (= lines + 1 − 384 [GUESS encoding]) | `0x61` | `0xc1` | [EMU] |
| `0x3a` | `reg_tvdec_reg_status1` | bit 0 no signal; bits 3:1 locks (H, V, chroma [GUESS order]); `0x0e` = fully locked | read | | [DISASM `YzouIUQS:182`] |
| `0x3b` | `reg_tvdec_reg_status2` | must read 0 after a standard change (polled 60 × 30 ms); non-zero while locked is treated as signal loss. Meaning [GUESS: non-standard/unstable flags] | read | | [DISASM `UoGzoOnr:230`, `UjWnVdJo:217`] |
| `0x3c` | `reg_tvdec_reg_status3` | bit 2 = 625 lines detected (→ PAL, else NTSC) | read | | [DISASM `rXnEAZJn:212`] |
| `0x3f` | `reg_tvdec_reg_reset` | write 1, 10 ms, write 0 | | | [DISASM `geiJgRKc`] |
| `0xb2` | `reg_tvdec_reg_B2` | bit 6 set by both standard setters | `|= 0x40` | `|= 0x40` | [EMU] |

Chroma DTO constants in `.data` (`0x8025e03c–0x8025e050`) [DISASM], frequency = value × 27 MHz / 2³²:

| Value | f_sc | Used for |
| --- | --- | --- |
| `0x21f07c1f` | 3.579545 MHz | NTSC (`ZluUSjTo@tvdec_lld:27`) |
| `0x2a098acb` | 4.433619 MHz | PAL (`XBfxtyIt:70`) and NTSC-4.43 (`JmsEkMjZ:51`) |
| `0x21e6efa4` | 3.575611 MHz | PAL-M (`wLhsgzJp:94`) |
| `0x21f69446` | 3.582056 MHz | PAL-Nc — no setter |
| `0x28a33bb2` | 4.286000 MHz | SECAM centre — no setter |

The 27 MHz reference fits exactly for all five; the decoder therefore runs on a 27 MHz sample clock
(the datasheet's 54 MHz ADC rate = 2× oversampling [GUESS]).

## 4. Order of operations (vendor driver, `buf-circuit = 0`, golden DT)

`tv_decoder_init` registers `/dev/tv_decoder` (fops open `lxMEqVVB@tv_dec_dev:232`, close
`HUKtMyfa:178`, ioctl `PDmHMPio:44`). `struct tvdec_chrdev` (0x84 bytes) is in DWARF; defaults
`dc_offset_val = 0x80`, `brightness_val = 50`. Trace: `run_tvdec.py --std ntsc|pal`
(`trace_ntsc.txt`, `trace_pal_de.txt`, `trace_ntsc_de.txt`).

| Step | Function | Register effect | Ev |
| --- | --- | --- | --- |
| open | `lxMEqVVB:232` | reads `/hcrtos/cvbs-in` `buf-circuit` into `g_sysdts+0x2b0`; no MMIO | [DISASM][EMU] |
| `TVDEC_START` 1 | `PDmHMPio:44` | `hc_clk_enable(TVDEC_CLK)`, `hc_clk_enable(VID_CVBS_CLK)` | [EMU] |
| 2 | `RNrrQQye@tv_dec_interface:304` | SYS `0x180 &= ~0x3f000000` (AFE power up) | [EMU] |
| 3 | (buf-circuit 1 only) | SYS `0x180 = 0xff000000`; word write `0x1884e03c = 0x01000005` (reg `0x3f` = 1), 50 ms, `= 5`; SYS `0x180 = dc<<8 | 0x0025008c`, `0x184 = 0x11000008`, `0x7c |= 4` | [DISASM] |
| 4 | clocks off, `jBtUQsfJ:309` (`0x180 |= 0x3f000000`), clocks on, step 2 again | power cycle of the AFE | [EMU] |
| 5 | `fOTMfYfk:424` → `AOtavXrV@tvdec_lld:17` → `geiJgRKc` `tvdec_hal_reset` | SYS `0x84 |= 1`, 1 ms, `&= ~1`; TVD `0x3f = 1`, 10 ms, `= 0`; buf-circuit 0: SYS `0x180 = (x & 0xffe000ff) | 0x6880`, `0x184 |= 0x18`, `0x7c |= 4` (buf-circuit 2: `0x180 = 0x1f08c`, `0x184 = 0x10`) | [EMU] |
| 6 | `ZvKDegmQ@vin_tv_dec_paramer:33` | VIN attach: `mmz_memalign(256, mm-vin-fb-size)`, `vin_attach_s` = {CVBSIN, `VIN_MODE_SYNC`, `E_CAP_MORE_MODE`, YCbCr 4:2:2, line format TWO, Y_CB, high 8 bit, MEM_FORMAT_MB, keep, sync H/V/active polarity 1, timing table `0x80265e20`} | [DISASM][DWARF] |
| 7 | `dis_utils_win_onoff(type, layer, 0)` (or backup last picture if stop_mode) | main picture off | [DISASM] |
| 8 | task "TVD" = `xKXvgtDr@tv_dec_interface:317` | see §5 | [EMU] |

Monitor task, one loop ≈ 10 ticks (`wait_for_completion_timeout(stop, 10)`):

1. `YzouIUQS`: status1 bit 0 → no signal; `(status1 & 0x0e) == 0x0e` → LOCK; partial lock → print
   "status2 = …", one decoder reset (`tvdec_hal_reset`) + 80 ms, then UNLOCK until it settles.
2. Lock and not yet connected: wait 200 ms, `rYjLMprd` reads status3 bit 2 → `TV_PAL` (0) or
   `TV_NTSC` (1). `tuuGyqJb:292` → `PHJHGbTO@tvdec_lld:111` writes the standard (§3), polls status2
   until 0 (≤ 60 × 30 ms), then `qnIBXFaU:139` sets 720 × 480/576 and configures/starts the VIN (§6),
   hands the VIN callbacks to the DE (`dis_utils_win_mode`), signals `TVDEC_NOTIFY_CONNECT`
   (`0x20001b06`) and re-applies brightness (`dGnPYnkf:521`).
3. Lock and connected: status2 ≠ 0 → treated as loss.
4. Loss: stop VIN (`sinEyfNj:207`), window off, 40 ms, `tvdec_hal_reset`, 80 ms,
   `TVDEC_NOTIFY_DISCONNECT` (`0x20001b07`).
5. Signal present but no lock for 51 loops → `tvdec_hal_reset`, 80 ms.

`TVDEC_START`'s `tv_sys` argument is ignored by the start path (`fOTMfYfk` never reads `a1`)
[DISASM]. Standard table `PHJHGbTO`: 0 PAL, 1 NTSC, 2 PAL-M, 3 PAL-N → PAL settings, 4 PAL-60 →
"not support tv sys", 5 NTSC-4.43 [DISASM jump table `0x8025a448`].

"Brightness" (`TVDEC_SET_BRIGHTNESS` 0..100, the app's `P_CVBS_GAIN`), `dGnPYnkf:521`:
`s = (v − 50)/3`; DC offset `dc − 2s` (clamped 1..254) → SYS `0x180[15:8]`; contrast
`(PAL ? 0x77 : 0x80) + (v − 50) − s` → TVD `0x08` [DISASM][EMU].

Stop (`zbnNEsEG:453`) and close: VIN stop (§6), `dis_utils_win_mode` with empty callbacks, 60 ms;
close: SYS `0x180 |= 0x3f000000`, both clocks off [EMU].

## 5. "CVBS training" (DC-offset calibration)

Started by `TVDEC_SET_TRAINING_START`: the same start path with `b_traning = 1` and DC `0x80`; after
lock the task creates the training task (`wvbeZcnE:192` → `xahJdizZ:180` → `Mkrbfvzm:112`, inlines
`tv_dec_traning_check`, `tv_dec_clip_dc_offset_val`) [DWARF][DISASM]:

| Step | Detail |
| --- | --- |
| Input | a colour-bar test signal (white bar at the left, black bar at the right), NTSC; the app calls it with `TV_NTSC` |
| Sample | `open("/dev/dis")`, `DIS_GET_DISPLAY_INFO` (`0xc0380e0a`, distype HD) → `y_buf` of the main picture (KSEG1). 16 bytes in tile-mode-0 tile 370 (`0x2e400 + {0,4,8,12} + 32·{0..3}` = x 64–76, y 256–259 at 23 tiles per row) = **white** (`w_ave`), 16 bytes in tile 366 (`0x2dc00 …` = x 672–684, y 240–243) = **black** (`b_ave`) |
| Loop | up to 11 captures, 40 ms + 60 ms apart. `e = |w − b| < 40` → fail ("no signal"). `w = 254 && b = 1` → fail (clipped). `|b − 16| ≥ 2` → `dc += 2·(b − 16)` (clamp 1..254) via `SzkpjGMh` = SYS `0x180 = (0x180 & 0xffff00ff) | dc << 8`, retry. Else `w − b < 150` → fail; `b = 15` → `dc −= 2`, `b = 17` → `dc += 2`; success |
| Result | `struct tvdec_training_result {status, dc_offset_val}` (`TVDEC_GET_TRAINING_RESULT`), `TVDEC_NOTIFY_TRAINING_FINISH` (`0x20001b0b`). After 11 captures without convergence the vendor reports **success** with the last `dc` (quirk) |
| Persistence | the app stores `dc` with `cvbs_training_value_set()` + `flash_otp_data_saved()` (SPI-flash OTP) and writes it back with `TVDEC_SET_DC_OFFSET` before every start (`CVBSIN_TRAININT_SUPPORT`) [SRC cvbs_rx.c]. With `buf-circuit = 0` the stored value only takes effect through `dGnPYnkf` (brightness) and training; the start path applies `dc` directly only for buf-circuit 1 [DISASM] |

[EMU] `run_training.py 24 0.5 180` (fake AFE: black 24 at `dc = 0x80`, 2 codes per dc step):
`b_ave 0x18 → UPDATE DC OFFSET 0x90 → b_ave 0x10, test pass, ret 0x90`, status SUCCESS.

In short: the DC offset (the AFE clamp level, SYS `0x18800180[15:8]`) is adjusted until a black bar
decodes to Y = 16, and the white−black swing is checked to be at least 150 codes.

## 6. CVBS VIN (`0x18864000`) — what is CVBS-specific

The VIN block is the H1600 "video_in" IP shared with HDMI; the existing analysis is in
`analysis/golden_reverse/porting/hdmi/VIN.md` (golden addresses, buffer ownership, address order
`0x50, 0x58, 0x54, 0x5c`, `0x08 = 0x8000000f`), `trace_vin.py`, `vin-trace.json` and
`clean_dev/linux_modern/golden-port/VIN.md`. New here: the vendor's **own field names** [DWARF
`_T_VIN_HAL_`, pointer layout `RvfUofzs@video_in_hal:39`], which also apply to the HDMI instance:

| Off | Name | Fields |
| --- | --- | --- |
| `0x00` | `cntr` | 0 `vin_en`, 8 `mask_frame_start_flg`, 9 `capture_mode` (0 one, 1 continuous), 31 `hw_cfg_update` |
| `0x04` | `int_en` | 0 capture_finish, 1 frame_start, 2 fifo_overflow, 3 input_err |
| `0x08` | `int_status` | same bits 0–3, 31 `vin_busy` |
| `0x0c` | `count_status` | 12:0 `hor_pixel_cnt`, 27:16 `ver_line_cnt` |
| `0x10` | `cfg_0` | 1:0 `color_format` (0 YCbCr422, 1 444, 2 RGB888), 3:2 `bit_width`, 5:4 `line_format`, 6 `cb_cr_sel`, 11:8 `color_trx`, 16 `sav_eav_en`, 17/18/19 `sync_hplrt/vplrt/aplrt`, 20 `active_sel`, 21 `active_mode`, 24 `three_d_mode`, 25 `left_right_div`, 26 `interlace_flg`, 27 `need_field_start_flg`, 31:28 `tvdec_enc` |
| `0x14` | `cfg_1` | 11:0 `buf_picth_unit` (32-byte units), 27:16 `vcount_len`, 29 `half_clk_sample`, 30 `half_hor_mode`, 31 `mem_format` (0 LINE, 1 MB = tiled) |
| `0x20–0x34` | RGB→YUV offsets/clip and 3×3 coefficients | (HDMI only) |
| `0x50/0x54/0x58/0x5c` | `y_o / c_o / y_e / c_e_addr_l` | odd/even field, left view |
| `0x60–0x6c` | `…_addr_r` | right view (3D) |
| `0x70–0x8c` | `h_sync, ov_sync, ev_sync, h_act, ov_act, ev_act, third_vact, forth_vact` | `T_VIN_TIMING_POS`: 12:0 start, 28:16 end |

CVBS start sequence (`qnIBXFaU` → `vin.c` → `TJXpIcua@video_in:696`, inlined `vin_sub_set_tv_sys`) [EMU]:

| # | Write | NTSC | PAL | Accessor |
| --- | --- | --- | --- | --- |
| 1 | SYS `0x18800084` bit 3 pulse, 10 ms | | | `jCvkzUda:455` |
| 2 | `0x00` | `0` | `0` | `MEJsunxV:73` |
| 3 | `0x08` | `0x8000000f` | | `QKmkYRXT:439` |
| 4 | `0x10` → `0x00000004` (high 8 bit), `0x14` = `0x80000000` (MB), `0x00` = `0x200` (continuous) | | | |
| 5 | `0x10` → `0x000e0014` (line format 2, H/V/active polarity) ; `0x00 |= 1<<31` | | | |
| 6 | `0x14` pitch | `0x80000017` (23 × 32 = 736) | same | `COIiscnh:247` |
| 7 | `0x10` `interlace_flg` | `0x040e0014` | same | `dkTXFMPx:233` |
| 8 | `0x14` `vcount_len` | `0x820d0017` (525) | `0x82710017` (625) | `CsdfuMsY:252` |
| 9 | `0x70` h_sync | `0x007b0000` | `0x03520082` | |
| 10 | `0x7c` h_act | `0x03470077` (119–839) | `0x03580088` (136–856) | |
| 11 | `0x74` / `0x78` o/e v_sync | `0x00030000` / `0x01090106` | `0x00030000` / `0x013c0139` | |
| 12 | `0x80` / `0x84` o/e v_act | `0x01010011` (17–257) / `0x02080118` (280–520) | `0x01360016` (22–310) / `0x026f014f` (335–623) | |
| 13 | `0x10` bit 28 (`tvdec_enc`, `BfuMCtqM:243` `en`) | `0x140e0014` | same | input = internal TV decoder [GUESS] |
| 14 | `0x00 |= 1<<31` (latch) | | | `KJWPyQPP:87` |
| 15 | `0x50 = 0x58 = Y`, `0x54 = 0x5c = C` | | | |
| 16 | `0x04 = 0x08`, then `0x0a` | input_err + frame_start | | |
| 17 | `0x00 = 0x80000201` (enable + latch) | | | `rxkWqXdC:78` |

The windows come from the timing table at `0x80265e20` (`T_TV_TIMIING_PARAM`, entries 480i, 576i,
480p; `h_total` 3432/3456 = 4 × 858/864, `v_total` 525/625, field rate 60000/50000) [DISASM].

Buffers: 5 frames ("frame num:5") in the `mm-vin-fb-size` pool; each frame = Y plane then C plane,
**736 × lines bytes each**, 32×16 tiles (mode 0) — NTSC 2 × 353 280 B (`0xAC800`), PAL 2 × 423 936 B
(`0xCF000`). Odd and even field addresses are identical, so the VIN interleaves both fields into one
frame (`interlace_flg`) [EMU; weaving by field parity GUESS].

ISR (`fgPSurFQ@video_in:453` at `0x80234a64`, H1600; the H1512 copy shares the obfuscated name)
[DISASM][EMU]: read `0x08`, write `0x8000000f`; bit 3/2 → error counters, the frame is marked bad;
bit 1 (frame start) → program the next free buffer (`0x50,0x58,0x54,0x5c`, then latch) and move the
previous buffer to the display queue. Capture-finish (bit 0) is not enabled. Write-1-to-clear of
`0x08` is assumed in the emulation, not proven.

Stop (`rsCMVRhk` etc.) [EMU]: `0x04 = 0`; `0x80 = 0x00110011`, `0x84 = 0x01180118` (zero-height
windows); `vin_en = 0`; latch.

## 7. Frame handed to the DE, deinterlacing

`edEbSsmN@video_in_output:25` fills `struct Display_Info` for the DE [DISASM][EMU, direct call]:

| Field | CVBS value |
| --- | --- |
| first 12 requests after start | refused (`drop@288 = 12`, `vin_de_drop_frame`) — about 0.4 s settle time |
| `bProgressiveSource` | 0 |
| `top_y = bottom_y`, `top_c = bottom_c` | the woven frame |
| `bTopFieldFirst` | 1 |
| `b_tile_mode_1`, `stride` | 0 (tile mode 0, 32×16), `(w + 31) >> 5` = 23 |
| `sample_format` | 2 = 4:2:2 |
| `bDitAlgValid`, `eDeinterlacingAlg`, `eDitSingleOpt` | 1, **2 = `SINGLE_FIELD_BOB`**, 0 = `DIT_SINGLE_TOP` |
| `colour_primaries`, `transfer`, `matrix` | 0, 0, 0 (SD, BT.601) |
| `Video_Info` | 704 × 479 (NTSC) / 704 × 575 (PAL), frame rate 29970 / 25000 (fps × 1000), crop left 16, top 1 |

DE programming that follows (harness switched the main window on as `run_frame.py` does; vendor
code itself only switches it off) [EMU `trace_ntsc_de.txt`, `trace_pal_de.txt`]: `0x160 = 0`;
`0x164/0x168 = Y`, `0x16c/0x170 = C`; `0x178 = 0x0017002c` (stride 23, fetch 44 MB);
`0x174 = 1` (1 MB = 16 px crop); `0x17c = 0x01df02c0` / `0x023f02c0`; **`0x190 = 0x20a04500`**
(tile mode 0, chroma 4:2:2, **fetch mode 0 = field**, limited range, table CSC); `0x194 = 0x00010000`
(top field); `0x110 = 0x11046600`, `0x118 = 0x08063300`, `0x114 = 0x11c = 0x0a004900` (NTSC) /
`0x0c005b00` (PAL), i.e. ~240/288 field lines → 720.

So **the DE deinterlaces, by showing only the top field scaled up (bob)**; the motion-adaptive mode
(`0x190` fetch mode 2, `0x160` flag buffer, `0x1f4/0x1f8`) is not used for CVBS. The rotate path
(`TVDEC_VIDEO_TO_DE_ROTATE`, used by the vendor app for ceiling mounting) was not emulated.

## 8. Audio for AV-in

| Path | Where | Status on VF320 |
| --- | --- | --- |
| A: analog sum into the speaker amplifier (`AUDIN_INL` → 33 nF + 27 kΩ → amp) | reference boards [SCH] | VF320's amplifier is fed by the JieLi chip's DAC (`AC6955F.md` §3), so not this |
| B: external ADC → I2S in (`I2S_DATAI` on GPIO_L1) → `/dev/sndC0i2si` (`SND_PCM_SOURCE_AUDPAD`, `SND_PCM_DEST_BYPASS`, 44.1 kHz S16 stereo) → `/dev/sndC0i2so` | vendor app `cvbs_audio_open()` under `CVBS_AUDIO_I2SI_I2SO`; I2SI regs in `drivers/aplatform/i2si*_platform_reg.c` [SRC] | golden DTS disables `i2si` and every ADC codec; no ADC chip known on the board → not used |
| C: JieLi BT chip AUX (analog line-in) | `bluetooth_set_cvbs_aux_mode()` = opcode **0xC8 = 0**, `…connection_cvbs_aux_mode()` = **0x11 = 0** (`SOURCE/bluetooth/ac6955f/ac6955frt.c`); back to SPDIF with value 1 [SRC] | the only plausible VF320 path if J20 carries AV audio; the loader/golden send `C8 = 1, 0x11 = 1` (FIBER). Whether the chip's AUX pins are wired: not determined |

## 9. Clocks, resets, gates, power

| What | Register / bit | Vendor action | Live (loader / Linux) | Ev |
| --- | --- | --- | --- | --- |
| `TVDEC_CLK` (enum 55) | `0x18800064` bit 30 | enabled at START, disabled at close | 0 / 0 (running) | [SRC][DISASM][LIVE] |
| `VID_CVBS_CLK` (enum 66) | `0x1880008c` bit 10 | same | 1 / 1 (gated) | 〃 |
| `VIN_CLK` (enum 32, DVP VIN) | `0x18800064` bit 6 | not touched by the CVBS path | 1 / 1 | [EMU][LIVE] |
| TV decoder reset | `0x18800084` bit 0, 1 ms pulse; then decoder reg `0x3f` | `tvdec_hal_reset` | 0 | [DISASM][LIVE] |
| CVBS VIN reset | `0x18800084` bit 3, 10 ms pulse | VIN open | 0 | [EMU] |
| AFE power | `0x18800180` bits 24–29: start clears all six; close/`jBtUQsfJ` sets all six; standby (`CONFIG_CLOSE_CVBS`) sets 24, 25, 27–29 and clears 26; boot `hc_clk_disable_all` does the inverse of standby | `0x0408801c`: only bit 26 set | [SRC][DISASM][LIVE] |
| AFE config | `0x180` bits 20:8 ← `0x6880` (buf-circuit 0); 15:8 = DC offset; `0x184 |= 0x18`; `0x7c |= 4` | `0x180[15:8] = 0x80`, `0x184 = 0x11000000`, `0x7c = 0x05000080` | [DISASM][LIVE] |

## 10. Linux: driver shape, effort, first experiment

**Shape.** Two kernel pieces, both small and register-level:

1. `hc16xx-tvd` (platform driver, DT node `0x1884e000` + SYS syscon): clocks 55/66 (or raw gate
   bits until a clock driver exists), AFE power/config, reset, standard programming (§3), a
   100 ms delayed-work poll of status1/2/3 (no IRQ), `VIDIOC_QUERYSTD/S_STD` mapping
   NTSC/PAL(/PAL-M/NTSC-4.43 manual), V4L2 controls brightness/contrast/saturation and a
   `dc_offset` control (training in userspace from captured frames is straightforward).
2. Capture through the CVBS VIN (`0x18864000`, IRQ bank 1 bit 15): vb2 dma-contig, 3–5 buffers of
   `736 × lines × 2` bytes, interrupt on frame start, address/latch rules from `VIN.md`. Output format
   is the vendor tile mode 0, 4:2:2, woven fields; no standard fourcc exists, so either a driver-private
   fourcc + documented layout (`DE_VIDEO_PLANE.md` §4 formula) or, better for a projector, a direct
   path: export each buffer as dmabuf to the DRM video plane (`de_show()` already handles tile mode 0
   and `0x190` chroma 4:2:2; add fetch mode 0 + `0x194` field select for bob, or weave with fetch
   mode 1). `cfg_1.mem_format = 0` (LINE) exists and could give a raster format for V4L2 consumers;
   its layout for 4:2:2 is not determined.

Audio: a `luxbt` command to switch the JieLi chip to AUX (`C8 = 0`, `0x11 = 0`) and back.

**Effort / risk.** M (about two weeks) for decoder + VIN + plane path, since every register value is
known from emulation; L if a full V4L2 driver with standards, events and a raster format is wanted.
Main risks: AV-in may not be wired at all (§1); the register-file clock domain of `0x1884e000`
(vendor always opens both gates first); VIN `0x08` write-1-to-clear and latch timing are emulation
assumptions; the AFE bits of SYS `0x180/0x184/0x7c` are applied blindly (buf-circuit 0 values).

**Read-only probes (safe now).**

| Probe | Why it is safe | What it tells |
| --- | --- | --- |
| Look at the enclosure label/icon next to J20 | no device I/O | AV jack or audio jack |
| `devmem` 32-bit reads of SYS `0x18800060, 64, 7c, 80, 84, 8c, 180, 184` via `scripts/vf320sh.py --exec` | SYS block is always clocked and already read by `probe_ro.py`/`redump.py` | confirms the §9 baseline before E1 |

Not proposed as read-only: `0x1884e000` (only one of the two gates the vendor opens is running, the
register clock domain is not determined) and `0x18864000` (its gate is closed).

**First experiment E1 (writes, needs someone at the projector; no DMA, no DE change).** Through
`scripts/vf320sh.py --exec`:
1. Baseline reads above.
2. `0x1880008c &= ~(1<<10)` (open `VID_CVBS_CLK`, as the vendor's START does; `TVDEC_CLK` is already open).
3. SYS `0x180 &= ~0x3f000000`; reset: `0x84 |= 1`, 1 ms, `&= ~1`; byte `0x1884e03f = 1`, 10 ms, `= 0`;
   `0x180 = (0x180 & 0xffe000ff) | 0x6880`; `0x184 |= 0x18`; `0x7c |= 4`.
4. NTSC bytes: `00=00 01=01 02=00 18=21 19=f0 1a=7c 1b=1f 2e=82 2f=50 30=22 31=61 03=00 b2|=40 02=00 08=80 09=20 0a=70`.
5. Poll bytes `0x1884e03a/3b/3c` every 100 ms for 5 s without a cable, then with a composite source
   on J20. Expect no cable: `0x3a` bit 0 = 1; source: `0x3a & 0x0f = 0x0e`, `0x3b = 0`,
   `0x3c` bit 2 = 1 for a PAL source.
6. Undo: `0x180 = 0x0408801c`, `0x1880008c |= 1<<10` (VIN untouched; it stays in reset default).

A lock with a source proves the AV input electrically. Next: E2 = VIN start into a reserved buffer
(above `mem=`) and display with `de_show()` in tile mode 0 4:2:2, field fetch.

## 11. HDMI RX status (summary only)

From `clean_dev/linux_modern/golden-port/` (`HDMI*.md`, `DDC.md`, `VIN.md`) and
`analysis/golden_reverse/porting/hdmi/README.md`: user-space components derived from the golden
firmware exist and pass host/ASan/MIPS-QEMU tests — PHY observers and calibration-counter decoding,
EQ sweep, rate/profile calibration, timing sampler (`libvfhdmi_phy`), VIN capacity/address/window
planning (`libvfvin`), source switching (`libvfhdmi`, `libvfcapture`), EDID/DDC service with a
compiling `hc16xx-ddc.ko`; several were compared instruction-by-instruction against golden code.
Missing: any physical HDMI test, PHY reset/clock/IRQ/HPD ownership, VIN IRQ/latch/quiescence
semantics, a kernel V4L2 capture driver, HDMI audio (companion path quarantined). Work stopped on
2026-11-16 with the latest VIN-window/AVI edits not yet compiled. The DWARF VIN field names in §6
apply to the HDMI instance (`0x18862000`) as well.

## 12. Not determined

| Item | Status |
| --- | --- |
| Whether J20 (or anything) is wired to `CVBSADC_IN` | §1; E1 settles it |
| Clock domain of the TV decoder register file (`TVDEC_CLK` vs `VID_CVBS_CLK`) | vendor opens both |
| Meaning of SYS `0x180` bits 20:8 / 26, `0x184` bits 3–4, `0x7c` bit 2 | values known |
| Status1 bit order (H/V/chroma lock), status2 meaning, `0xb2` bit 6, `cntr3` bit 1 | values known |
| Encodings of `active_h_width` / `active_v_width` | arithmetic fits 640+ / 384+ |
| VIN `0x08` write-1-to-clear, latch boundary, field weaving | emulation assumptions |
| VIN `mem_format = LINE` layout for 4:2:2 | not analysed |
| JieLi AUX input wiring | not determined |
| Golden-only driver changes (power on/off prints) | not compared in detail |

Emulator caveat: Unicorn MIPS mis-continues after an MMIO write hook in a branch delay slot when the
target starts with another jump (pc → 0). `run_tvdec.py` patches every such site (branch with a store in its delay slot) with code
hooks that perform the store and the branch in Python; RAM stores are untouched.

## 13. Files (`scratchpad/parity-20261117/cvbs/`)

| File | Content |
| --- | --- |
| `run_tvdec.py` | emulation: DE + vdec init, `/dev/tv_decoder` open/ioctls, monitor task with modelled status registers, VIN ISRs, VIN → DE request, DE ISRs, stop/close (`--std ntsc|pal`, `--de`) |
| `trace_ntsc.txt`, `trace_ntsc_de.txt`, `trace_pal_de.txt` | ordered MMIO accesses with accessor attribution, clock calls, notifier events, `Display_Info`, printf |
| `run_training.py`, `training_B24_K0.5_S180.txt` | training core with a fake AFE; converges `0x80 → 0x90` |
| `trace_dbg.txt` | VIN frame bookkeeping (drop counter, queues) |

Reused: `scratchpad/re-20261116/de/` (`emu.py`, `viddrv.elf`, `fn.py`, `dwarf_types.py`,
`full_funcs.json`, `names.json`, `golden.dts`).
