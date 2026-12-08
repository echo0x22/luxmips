# HC16xx / D3100 display engine — video ("main picture") plane

2026-11-16. Static analysis of `SDK-rtos/components/prebuilts/sysroot/usr/lib/libviddrv.a` on the
laptop only; the projector was not touched for this document. Tools, traces and tables:
`scratchpad/re-20261116/de/` (index in §9).

**Evidence tags**

| Tag | Meaning |
| --- | --- |
| [DWARF] | read from debug info (types, parameter names, line numbers, inlined-function names) |
| [DISASM] | read from disassembly of the object code |
| [EMU] | observed while running the vendor object code under Unicorn (`emu.py`, `run_frame.py`) |
| [SRC] | vendor or GPL source present in the repo (`SDK-rtos/...`, `hcfb.c`) |
| [LIVE] | register dumps already on disk, recorded earlier by the `dump1` loader tooling: `scratchpad/re-20261116/live/loader-clip-1.vfd` (H.264 clip playing) and `linux-idle-1.vfd` (Linux, plane off). Read as files only |
| [GUESS] | inference, not shown by any of the above |

**Two facts about the material that shape everything below**

1. `libviddrv.a` has **no register structs or bitfields in DWARF**. The driver reaches hardware
   through ~200 small accessor functions (`hc_dis_hd_reg.c`, `hc_dis_hd_v_out_reg.c`, `hc_vc_reg.c`,
   `hc_dis_auxp_reg.c`) of the form `f(base, value…)`. The register map in §2 is therefore
   accessor-derived: offset and bits from [DISASM], meaning from the [DWARF] parameter name.
2. **Function names are obfuscated** (1998 of 2101; random 32-letter names in both symtab and
   DWARF). Parameter names, struct/field names, enum names, source line numbers and the names of
   *inlined static* functions survive. Functions are cited as `obf8@file:line`
   (e.g. `UtRXTdQl@hc_dis_hd_reg:71`); descriptive register/field names are my labels.

## Confirmed on the device (2026-11-16 night)

- Frames dumped from the vendor H.264 decoder during the loader's clip decode correctly with the
  tile-mode-1 formula (`scratchpad/re-20261116/live/frame-top*.png`).
- `de_show()` as in §6 (put into `luxmips/src/luxcast/vplane.h`) shows a 1280x720 tile-mode-1
  frame full screen; Cb before Cr, colours right, orientation right (the panel is upside down, so
  rows are written bottom-up exactly like the graphics layer). Checked by eye.
- Page flipping by rewriting `0x164..0x170` under the hold bit works at 30 fps; `0x964` (active Y)
  follows at the next vsync and can be polled to know when a buffer is free.
- Graphics layer off/on with the `0x350` mask bit works; the plane is visible without alpha tricks.
- The VC buffer (`0x18809000`: `+0x20` = `0x04c87000` in earlier loaders, `0x04bb8000` in OmniBoot 2611171204) holds packed 4:2:2 (UYVY, pitch 1472) and is not a reliable screenshot of the mixed output; do not use it to judge what is on screen.
- **VC writeback left enabled by OmniBoot (confirmed live 2026-11-21):** on OmniBoot 2611171204, `0x18809004` reads `0x00000009` (bit 0 = 1) with `0x18809020 = 0x04bb8000`, `0x18809030 = 0x02d00500` (1280×720 in), `0x18809038 = 0x00f002d0`, continuously DMA-writing `0x04bb8000..0x04c6ffff` (explaining both the July/October "hostile write-eaten `0x04bb0000..0x04c70000`" window and the green/magenta tile corruption when LuxMenu's 3rd plane page landed at `0x04bb5000`). Stopping VC with the vendor hold/disable/release sequence (`eLmBMgEs@hc_vc_drv:1318`: `0x18809000 |= 1<<30`, `0x18809004 &= ~1`, `0x18809000 &= ~(1<<30)`) immediately clears `0x18809004` to `0x00000008` without disturbing DE HD, and `lux-memprobe 0x04bb5000 0x04c10000 --stress --delay-ms 3000` passes with 0 word errors.

## Graphics layer over the plane: per-pixel alpha (measured 2026-11-16 night)

With the plane showing a picture and the graphics layer in the console mode (1280x720 ARGB8888,
`0x18808300` = `0x00040001`, `0x18808308` = `0x000000FF`), the layer blends per pixel, smoothly
over the full 8 bits and not premultiplied: out = a*C + (1-a)*plane (photographs of white,
black and amber alpha ramps). Alpha 0 = plane visible, 0xFF = layer opaque. Free DDR at
`0x04B00000-0x04C7FFFF` held the plane buffers for the test. Remember to switch the plane off
afterwards: the console background is transparent (alpha 0), so a stale plane shows through.

## 0. Result in one screen

| Item | Finding | Confidence |
| --- | --- | --- |
| Block | DE "HD" at phys `0x18808000`, 0x1000 bytes: VOUT timing/IRQ `+0x000`, main-picture + scaler `+0x100..0x1ff`, aux picture `+0x200`, graphics `+0x300`, latched read-only copies at `+0x800` | high [DISASM][EMU][LIVE] |
| Frame format | 2 planes, Y and interleaved CbCr (Cb first), each stored in **512-byte tiles**. No raster/NV12 mode found. Mode 1 = 16×32 tiles with rows 1↔2 swapped per 4 (H.264 decoder output); mode 0 = 32×16 tiles (HDMI-in, MPEG-2) | high [SRC][EMU][LIVE] |
| Layer enable | `0x18808190` bit 21 | high [DISASM][EMU][LIVE] |
| Update | set `0x18808190` bit 0, write registers, clear bit 0; latched at next vsync | medium (usage [EMU], semantics [GUESS]) |
| Scaler | 4 increments (`+0x110..0x11c`) = src/dst ratio, 6 initial phases, coefficient + CSC table **in DRAM**, pointed to by `0x188081e4` | high [DISASM][EMU] |
| Minimal sequence | 34 writes (§6); applied to the live "Linux idle" register image it reproduces the live "clip playing" image except buffer addresses | high for 1280×720 mode 1 |
| Shortest live test | re-set bit 21 only: all other registers, the coefficient table (`0x04d58000`) and the last frame buffers (`0x070ea000`/`0x071d0000`) are still as the loader left them [LIVE] | — |

## 1. Register blocks and how the library finds them

Bases are **immediate constants in code**, not device-tree lookups [DISASM `llav_dis_init`,
`dev/dis/dis.c:1712`]. `sysdts.c` has no code in this build (0 functions); the device tree
(`/hcrtos/de-engine`) only supplies configuration values (`de4k-output`, `tvtype`, `dual-output`,
`mm-vc-fb-size`, `VPInitInfo/rgb-cfg/timing-para/*`) [EMU: property list in `run_frame.py` log].
The base is stored in `struct DIS_FEATURE_CFG` (+0x08, +0x0c = IRQ) and copied to
`struct DIS_PRIV_INFO` +0x04; every accessor takes it as first argument [DWARF].

| Block | KSEG1 | Physical | Size used | IRQ | Selected when | Evidence |
| --- | --- | --- | --- | --- | --- | --- |
| DE HD (2K) — **this device** | `0xb8808000` | `0x18808000` | 0x1000 | `DE_INTR` = 8+2 (bank 0 bit 2) | `de4k-output = 0` (golden DT) | [DISASM][SRC `ld/hc16xx/peripherals.ld`][EMU `xPortInterruptInstallISR(10, …)`] |
| DE 4K | `0xb883a000` | `0x1883a000` | — | `DE4K_INTR` = 8+32+8 | `de4k-output = 1`, or tvtype 23/24 | [DISASM] |
| VC (HD→SD capture/writeback for dual output) | `0xb8809000` | `0x18809000` | 0x204 | — | `dual-output = 1` attaches it | [DISASM `hc_vc_reg.c:8/16`] |
| DE SD | `0xb8809800` | `0x18809800` | — | none (served from the HD ISR) | always initialised | [DISASM] |
| SYS | `0xb8800000` (`MSYSIO0`) | `0x18800000` | — | — | — | [SRC peripherals.ld] |

Sub-layout of the DE HD block:

| Offset | Content | Evidence |
| --- | --- | --- |
| `0x000–0x0ff` | VOUT: run bit, interrupt enable/pending/status, timing, line-meet positions | [DISASM `hc_dis_hd_v_out_reg.c`] |
| `0x100–0x1ff` | main picture: scaler, source addresses, windows, control (accessors add `0x100` to their offset) | [DISASM `hc_dis_hd_reg.c:14/21`] |
| `0x200–0x2ff` | aux picture (PIP) | [DISASM `hc_dis_auxp_reg.c`], not analysed |
| `0x300`, `0x380` | graphics layer 0 / 1 (`HC_GMA_*`) | [SRC hcfb.c][DISASM `fiejRPIg@hc_dis_hd_reg:738`] |
| `0x800 + n` | read-only **active (latched) copy** of register `n` | [DISASM `mIDjdZaz:80`, `frECteSp:569`: `sw_hw ? +0x800 : 0`][SRC hcfb.c `HC_GMA_CTL_HW`]; for registers other than `0x160–0x170`, `0x1f4/8`, `0x300` it is [GUESS] |

## 2. Register map (video path)

Machine-readable: `scratchpad/re-20261116/de/regmap_de_hd.json` and `.csv` (56 registers, 102
fields, each with accessor, DWARF parameter and evidence). Offsets are from `0x18808000`.

Fixed-point packing used by all scaler registers [DISASM `FOcFzvFi@hc_dis_scale_drv:953`,
`ZgvBdQYz@hc_dis_scale_drv:1809`]:

| Kind | Source value | Register bits |
| --- | --- | --- |
| H (16.16) | `v` | `[4:0] = v>>16`, `[18:8] = v[10:0]`, `[28:24] = v[15:11]` (phase 0..31) |
| V (20.12, signed) | `v` | `[5:0] = v>>12` (two's complement), `[14:8] = v[6:0]`, `[28:24] = v[11:7]` (phase 0..31) |

### 2.1 VOUT (`+0x000`)

| Off | Bits | Field | Accessor / DWARF param | Notes | Ev |
| --- | --- | --- | --- | --- | --- |
| 0x000 | 0 | run | `aKXIDHYn:169` `bplay` | `llav_dis_init` skips the DE reset when 1. Live: `0x15` | [DISASM][LIVE] |
| 0x004 | 5:0 | int enable | `yneKLiDR:399` `mask_bit` | init `0x14` | [DISASM][EMU][LIVE] |
| 0x004 | 13:8 | int pending, write 1 to clear | `ciojrymu:409`, `KiQSrBTH:414` `pend_bit` | bit 4 = line-meet 0 → per-frame ISR; bit 5 = line-meet 1; bit 2 → vblank callbacks | [DISASM][EMU] |
| 0x004 | 20:16 | status | `dyrLilGw:419` | bit 19 toggles every progressive frame (ISR compares with `bEvenFrame`), bit 18 = field | [DISASM][EMU] |
| 0x008 | 27:16 | current line | `eIqtXdPf:424` | | [DISASM] |
| 0x00c–0x02c | | timing | `adoHtPoc:358` (h/v total, active, front, sync, back) | live = emulated golden-DT values, e.g. `0x00c = 0x02f80aa0` | [DISASM][EMU][LIVE] |
| 0x030 | 11:0 / 27:16 | line-meet 0 / 1 position | `ByuiLiYE:429` `lm_position` | `0x000a0231` (561, 10) | [DISASM][EMU][LIVE] |

### 2.2 Main picture and scaler (`+0x100`)

| Off | Bits | Field | Accessor / DWARF param | Ev |
| --- | --- | --- | --- | --- |
| 0x100 | H | Y horizontal init phase | `FOcFzvFi:953` ← `DIS_SCALE_INFO.reg_y_h_init` | [DISASM][DWARF][EMU] |
| 0x104 | V | Y vertical init, frame / odd field | `reg_y_o_init` | 〃 |
| 0x108 | H | C horizontal init | `reg_c_h_init` | 〃 |
| 0x10c | V | C vertical init, frame / odd field | `reg_c_o_init` | 〃 |
| 0x110 | H | Y horizontal increment = `(src_w<<16)/dst_w` | `ZgvBdQYz:1809` | [DISASM][EMU] |
| 0x114 | V | Y vertical increment = `(src_h<<12)/dst_h` | `y_v_inc` | [DISASM][DWARF][EMU] |
| 0x118 | H | C horizontal increment = `((src_w/2)<<16)/dst_w` | 〃 | [DISASM][EMU] |
| 0x11c | V | C vertical increment (`y/2` for 4:2:0, `y` for 4:2:2) | `c_v_inc` | [DISASM][DWARF][EMU] |
| 0x134, 0x138 | 27:16 | `dst_x + dst_w − 1` (non-linear "change points"; = right edge for linear scaling) | `ZgvBdQYz:1809` | [DISASM][EMU] |
| 0x13c, 0x140 | 31:0 | constant 0 | 〃 | [EMU], meaning unknown |
| 0x144, 0x148 | 31:0 | constant 1 | 〃 | [EMU], meaning unknown |
| 0x14c | 3:0 idx, 4 strobe, 25:16 value | picture-enhance indexed port (10 entries) | `FCkTuyLW:55` `index`, `value` | [DISASM][DWARF] |
| 0x160 | 27:0 | deinterlacer flag buffer (0 when progressive) | `UtRXTdQl:71` `dwFlagAddr` | [DISASM][DWARF][EMU][LIVE] |
| 0x164 / 0x168 | 27:0 | top / bottom **Y address** (physical) | `dwTopYAddr` / `dwBotYAddr` | 〃 |
| 0x16c / 0x170 | 27:0 | top / bottom **C address** | `dwTopCAddr` / `dwBotCAddr` | 〃 |
| 0x174 | 15:0 / 31:16 | source crop origin in macroblocks: `left>>4` / `top>>4` | `KUhCLOVX:101`, `bTXxLFuf:96` `bHorOffset_mb`, `bVerOffset_mb` | [DISASM][DWARF][EMU] |
| 0x178 | 8:0 | fetch width in MBs = `(w + left%16 + 15)>>4` | `KUhCLOVX:101` | [DISASM][EMU][LIVE] |
| 0x178 | 24:16 | **stride in tiles per row** (`(w+15)>>4` mode 1, `(w+31)>>5` mode 0) | `vOAUnwNs:125` `stride` | 〃 |
| 0x178 | 15:9, 31:25 | live `0x5a502450`: 18 and 45 (= 720/16). Not written by any accessor in the library; both accessors read-modify-write around them | — | [LIVE]; origin unknown |
| 0x17c | 15:0 / 31:16 | source width / height in pixels (`+ left%16`, `+ top%16`) | `KUhCLOVX:101`, read back by `CjPbMUSZ:581` `pic_width/pic_height` | [DISASM][DWARF][EMU][LIVE] |
| 0x180 | 27:16 / 11:0 | destination start x / end x (inclusive, active-area pixels) | `qMQiiYAk:145` `start_x`, `end_x` | 〃 |
| 0x184 | 27:16 / 11:0 | destination start y / end y | `start_y`, `end_y` | 〃 |
| 0x188 | 23:16 / 15:8 / 7:0 | background Y / Cb / Cr | `IYlXFlyV:164` | [DISASM][DWARF][LIVE `0x00108080`] |
| 0x18c | 3:0 pending, 23:16 mask | DE error interrupt | `fGlOqMdU:174` `mask_bit`, `QYGEyPsF:670` | [DISASM]; live Linux `0x10` |
| **0x190** | see §2.3 | main control | | |
| 0x194 | 0 | `bBotBased` | `EVISkGgz:444` | [DISASM][DWARF][EMU] |
| 0x194 | 16 | enable (set at init) | `MBPopnNU:456` | [DISASM][EMU][LIVE] |
| 0x19c | 7:0, 15 | main-picture global alpha `mp_global_k`, enable | `YcLZqOFX:497`, `aQouQgEa:490` | [DISASM][DWARF] |
| 0x1b8 | 12:0 | mix line size = active width (`0x500`) | `dXDcDytG:300` (inl. `dis_hd_reg_set_mix_line_size`) | [DISASM][DWARF][LIVE] |
| 0x1bc | 0, 8 | enables, written 0 by the scale path | `EnYYeANf:545`, `TueDWpTo:537` | [DISASM][EMU] |
| 0x1c8 / 0x1cc | V | Y / C vertical init, even (bottom) field | `reg_y_e_init` / `reg_c_e_init` | [DISASM][DWARF][EMU] |
| 0x1e0 | 31:0 | `Display_Info.vc1_mixer_control` (0) | `NVWLPOEN:603` | [DISASM][DWARF][EMU] |
| **0x1e4** | 27:0 | **coefficient/CSC table address** (§3.3) | `XrLClHXT:658` `nMPCoefBaseAddr` | [DISASM][DWARF][EMU][LIVE] |
| 0x1e8 | 1:0 main, 5:4 gmas, 9:8 gmaf, 13:12 auxp | layer mix order | `fiTSQkJA:553` `mix_order`; composed in `jybHXGkq@dis:417` from `struct dis_layer_blend_order` | [DISASM][DWARF][SRC dis.h]; live `0x3210` |
| 0x1ec | 16 | VC buffer ready | `NYSuOMyy@hc_vc_reg:41` `buf_ready` | [DISASM]; live `0x00050000` |
| 0x1f4 / 0x1f8 | 27:0 | previous-frame top / bottom Y (motion-adaptive deinterlace) | `IFmsHEOn:563` | [DISASM][DWARF] |
| 0x1fc | 0 | read-only status; 1 while the clip plays, 0 under Linux | `dUStMzko:627` | [DISASM][LIVE] |

### 2.3 `0x18808190` main control

| Bit | Field | Accessor / DWARF param | Value for a progressive 4:2:0 frame | Ev |
| --- | --- | --- | --- | --- |
| 0 | update hold | `SDMxSMIp:184` set, `nlOjpNVo:189` clear | 1 during programming, then 0 | [DISASM][EMU]; meaning [GUESS] |
| 3:1 | tile mapping | `MyzlsOSy:194` `eMappingMode` (`T_eTileMode`); forced to 1 when `Display_Info.b_tile_mode_1` | 1 (H.264) or 0 | [DISASM][DWARF][EMU][LIVE] |
| 4 | — | `mEAlVogQ:213` `benable` (deinterlace code) | 0 | [DISASM] |
| 6 / 7 | vertical 2-tap C / Y | `RLfIHoqt:251` `v_c_2tap`, `v_y_2tap` | 0 | [DISASM][DWARF] |
| 8 | output progressive | `dXDcDytG:300` `boutput_progressive` | 1 (init) | [DISASM][DWARF][LIVE] |
| 10:9 | chroma format | `vOAUnwNs:125` `eChromMode` (`enum PicFmt`) | 0 = 4:2:0, 1 = 4:1:1, 2 = 4:2:2 | [DISASM][DWARF][EMU] |
| 14 | limited range | `BQnEGJYk:373` `is_ltd_range` | 1 | [DISASM][DWARF][EMU][LIVE] |
| 15 | gamma 2.2 | `UaPZoMrk:397` `is_gamma22` | 0 | [DISASM][DWARF] |
| 16 | duplicate | `TKuiaYzl:437` `bDuplicate` | 0 | [DISASM][DWARF] |
| 18:17 | fetch mode | `viQEQLFP:221` `eFetchMode` (`DIS_FetchMode`: 0 field, 1 frame, 2 MA) | 1 | [DISASM][DWARF][EMU][LIVE] |
| **21** | **main picture on** | `nSgLtmpe:505` `win_mode`, `XJfylbXU:517` `on_off`, `WtXGhiBm:525` | 1 | [DISASM][DWARF][EMU][LIVE] |
| 22 | gate-clock bypass | `MliryNxn:404` `gate_clock_by_pass` | 0 | [DISASM][DWARF] |
| 23 | set at init, meaning unknown | `ANRNfKGX:411` `benable` | 1 | [EMU][LIVE] |
| 24, 26 | deinterlace-related enables | `UQeezTYR:418`, `StFSmqrO:430` | 0 | [DISASM][EMU] |
| 28 | JPEG / gamma-correction CSC path | `BQnEGJYk:373` `is_jpeg` | 0 | [DISASM][DWARF] |
| 29 | use CSC matrices from the table | `YVrFxsik:390` (`Gen1HwCscConfig.enabled`) | 1 | [DISASM][DWARF][EMU][LIVE] |

Emulated and live value with the clip playing: `0x20a24102`; plane off: `0x20824102` [EMU][LIVE].

### 2.4 Relevant software structures [DWARF]

Full dumps: `dwarf_structs.txt` / `.json`, `types_priv.txt` (`DIS_PRIV_INFO`, 0x3c14 bytes).
`struct Display_Info` (0x374 bytes) is what a source hands to the display driver per frame:

| Off | Field | Vendor boot-logo callback writes (`nisMRkIA@hc_boot_logo:63`) |
| --- | --- | --- |
| 0x08 | `bProgressiveSource` | 1 |
| 0x18 / 0x1c | `top_y` / `top_c` | buffer addresses |
| 0x24 / 0x28 | `bottom_y` / `bottom_c` | same as top |
| 0x30 | `b_tile_mode_1` | 1 or 0 |
| 0x34 | `stride` | `(w+15)>>4` if tile mode 1 else `(w+31)>>5` |
| 0x38 | `pVideoInfo` → `struct Video_Info {width, height, frame_rate, eAspectRatio, …, frame_cropping_*}` | w, h, 30000 |
| 0x64 / 0x6c | `src_rect` / `dst_rect` (`struct dis_area`, normalised to 720 × 2880) | only when not full screen; flag byte 0x75 bit 1 |
| 0x94, 0xa8, 0xa9 | `colour_primaries`, `transfer_characteristics`, `matrix_cofficients` | 1/1/1 above 720×576, else 0 |
| 0xaa | `sample_format` (`enum PicFmt`) | not written by the callback; the value already in the driver's struct yields register field 0 = 4:2:0 [EMU] |
| 0xac | `eMappingMode` | used only if `b_tile_mode_1 == 0` |

## 3. Which register carries what

| Question | Answer | Ev |
| --- | --- | --- |
| Layer on/off | `0x190` bit 21. `DIS_SET_WIN_ONOFF` changes no other configuration register | [EMU][LIVE: between the two dumps `0x100–0x1ff` differs only in bit 21 and in status bits `0x18c`, `0x194[0]`, `0x1fc`] |
| Luma / chroma address | `0x164` (=`0x168`) / `0x16c` (=`0x170`), physical, 28 bits | [DISASM][EMU][LIVE] |
| Stride | `0x178[24:16]`, in **tiles per row**, not bytes | [DISASM][EMU][LIVE] |
| Pixel format | `0x190[3:1]` tile mapping, `0x190[10:9]` chroma subsampling. Formats seen: tiled 4:2:0, 4:2:2, 4:1:1. **No raster or NV12-like mode was found**; software-decoded frames are converted to tiles in software (`viddec_scaler.c`: `viddec_mux_lines_to_tile`) | [DISASM][DWARF] |
| Source size, crop | `0x17c` size, `0x174` crop origin in MBs, sub-MB remainder through init phases `0x100/0x104` | [EMU: crop 320,180,640×360 → `0x174=0x000b0014`, `0x17c=0x016c0280`, `0x104=4`] |
| Destination window | `0x180` / `0x184` (inclusive ends), plus `0x134/0x138` = right edge | [EMU: centred half size → `0x180=0x014003bf`, `0x184=0x00b4021b`] |
| Scaler ratios | `0x110/0x114/0x118/0x11c`; init phases `0x100–0x10c`, `0x1c8/0x1cc` | [DISASM][EMU] |
| Scaler coefficients | table in DRAM at `0x1e4` (§3.3) | [DISASM][EMU] |
| Colour-space conversion | mode bits `0x190[14,15,28,29]` + two 3×3 matrices and black levels in the same table. The plane is mixed in YCbCr; for HD sources the matrix is identity, for sources ≤ 720×576 a BT.601→BT.709 matrix | [DISASM][EMU] |
| Layer order | `0x1e8`; live `0x3210`. **Larger = nearer the viewer, and bits 5:4 belong to the layer at `+0x380`, bits 9:8 to the layer at `+0x300` (fb0)**: with `0x3210` the `+0x380` layer is under fb0; `0x3120` puts it above fb0 and both above the video plane. Checked by eye on the projector 2026-12-05 with five order values over an opaque fb0 (only `0x3120` and `0x3012` showed the `+0x380` layer). The field names from the disassembly (`gmas` 5:4, `gmaf` 9:8) are therefore the other way round for our register blocks | [LIVE 2026-12-05] |
| Blending with graphics | graphics per-pixel alpha, or global alpha `0x18808308` (`[7:0]` K, bit 16 enable; live `0x000000ff`); main-picture global alpha `0x19c` | [SRC hcfb.c][DISASM][LIVE] |
| Update mechanism | writes go to shadow registers; `0x190` bit 0 is set first and cleared last in every vendor sequence (init and each ISR). Graphics has its own hold bit `0x350` bit 0 | [EMU][SRC hcfb.c]; "hold" semantics [GUESS] |

### 3.3 Coefficient / CSC table (`0x1e4`)

Allocated `memalign(256, 1792)`, 1768 bytes cleared, two copies used alternately
[DISASM `pIeRnGAH@hc_dis_drv:149`, `struct T_MP_COEF` in DWARF]:

| Offset | Size | `T_MP_COEF` member | Content |
| --- | --- | --- | --- |
| 0x000 | 256 | `pSCA_Y_V_Addr` | 32 phases × 4 taps, s16, sum 256 |
| 0x100 | 256 | `pSCA_C_V_Addr` | 32 × 4 |
| 0x200 | 512 | `pSCA_Y_H_Addr` | 32 × 8 |
| 0x400 | 256 | `pSCA_C_H_Addr` | 32 × 4 |
| 0x500 | 24 | `pMP_YCC2RGB_Addr` | front-end 3×3, 10-bit, 4 u16 per row; used only with gamma correction (zero otherwise) |
| 0x518 | 24 | `pMP_RGB2YCC_M5_Addr` | back-end 3×3, 12-bit signed, 256 = 1.0 |
| 0x530 | 16 | `pMP_RGB2YCC_BG0_Addr` | 3 black levels, 20-bit |
| 0x540 | 56 | `pDIT_EPEC_Addr` | deinterlacer parameters |
| 0x578 | 8 | `pCOLOR_ENHANCE_Addr` | `0x0a100009, 0x0c100009` |
| 0x580 | 360 | `pCOTRAST_ENHANCE_Addr` | zero |

Tables generated by the vendor code in emulation [EMU] are saved as `mpcoef_*.bin`. For 1:1 and
every upscale the scaler part is identical (`mpcoef_1to1_or_upscale_bt709.bin`, phase 0 =
`[0,256,0,0]` / `[0,0,0,256,0,0,0,0]`); 1920×1080→1280×720 uses low-pass taps
(`mpcoef_1920x1080_to_1280x720.bin`). The filter designer is `liINdFXm@hc_filtgen:1136`.

## 4. Frame memory layout

Two planes, each a sequence of 512-byte tiles in raster order of tiles [SRC
`components/hc-examples/source/dis_test.c:1200–1290`, `prebuilts/sysroot/usr/include/tile.h`]
[DISASM `tile_extract_line`, `BeJxTLnR/NeBgugbB@dis_rotate:39/52`] [EMU `probe_tile.py`,
`probe_tile_uv.py`].

| | Mode 0 (`TILE_32X16`) | Mode 1 (`TILE_16X32`) |
| --- | --- | --- |
| Tile | 32 bytes wide × 16 rows | 16 bytes wide × 32 rows |
| Tiles per row `S` | `(w+31)>>5` | `(w+15)>>4` |
| Offset of byte `(x, y)` | `((y>>4)*S + (x>>5))*512 + (y&15)*32 + (x&31)` | `((y>>5)*S + (x>>4))*512 + swz(y&31)*16 + (x&15)` |
| `swz(r)` | — | `(r & ~3) + ((r&1)<<1) + ((r&2)>>1)` — stored row order 0,2,1,3,4,6,5,7… |
| Producers | HDMI-in / VIN (4:2:2), MPEG-2, boot logo | H.264 (`libviddrv_h264dec.a`: `eMappingMode = 1`), MPEG-2, boot logo |

- **Luma plane:** byte `(x, y)` = Y sample.
- **Chroma plane (4:2:0):** the CbCr-interleaved byte plane (`w` bytes × `h/2` rows) goes through
  the *same* offset function: Cb of chroma sample `(cx, cy)` at `off(2*cx, cy)`, Cr at
  `off(2*cx+1, cy)` [SRC dis_test.c `get_yuv`: `*u = c[off]; *v = c[off+1]`] [EMU].
- Sizes for 1280×720: mode 1 Y = 23×80×512 = 942 080 (`0xE6000`), C = 12×80×512 = 491 520; mode 0
  Y = 45×40×512 = 921 600, C = 23×40×512 = 471 040. The live addresses confirm mode 1:
  `C − Y = 0x071d0000 − 0x070ea000 = 0xE6000` [LIVE].
- Mode 2 (`TILE_MODE_2`) is set only by `libviddrv_imagedec.a` with `stride = 2*((w+31)>>5)`;
  its layout was **not determined**.

What the converters in the library do:

| Function | Does | Ev |
| --- | --- | --- |
| `tile_extract_line(tile, stride, src, x, y, width, out)` (`swxf/tile.c:27`) | copy one raster line out of a tiled plane | [DISASM][EMU] |
| `bilinear_tile_to_raster`, `bilinear_tile_uv_to_raster` (`swxf/swxform.c:391/699`) | tiled → raster with bilinear scaling (rotation path) | [EMU] |
| `viddec_scale_and_fill` (`viddec_scaler.c:710`; inlines `viddec_demux_tile_to_lines`, `viddec_mux_lines_to_tile`) | software scaler tile → lines → tile | [DWARF] |
| `egmMSwmp@format_transfer:143` | capture: 32×16-tiled Y + C → packed YUV or RGB | [DISASM] |
| `format_transfer_420_to_422` (`format_transfer.c:325`) | de-interleave a raster CbCr plane into U and V | [DISASM] |

A planar-I420 → tile converter for both modes is in `hcde_show_yuv.c` (`i420_to_tile`).
`test_convert.py` feeds its output to the vendor readers under emulation: luma, Cb and Cr are
reproduced exactly for both modes [EMU].

## 5. Order of operations in the vendor code

Call path, decoder to registers [DISASM][EMU]:

| Step | Function | What happens |
| --- | --- | --- |
| 1 | `BcbvXSIe@viddec_combine:630` → `AkbefWdM@viddec_output:66` | fills `struct source_callback {handler, request = AQzHEKQc@viddec_output:28, release, vblank}` |
| 2 | `dis_utils_win_mode()` → `hc_dis_win_mode()` → `oyXXLFgw@hc_dis_drv:990` → `aXkdOkXq:935` | stores callbacks, sets API flag `0x8` in `DIS_API_PARA.uAPIAct` |
| 3 | `DIS_SET_WIN_ONOFF` → `sbjvjeFS@hc_dis_drv:882` | stores on/off, sets API flag `0x10` |
| 4 | IRQ 10 → `ygkfExNS@hc_dis_drv:617` | reads/clears `VOUT+0x04` pending; bit 4 or 5 → `fvhSEZiN@hc_dis_drv:2859` (inlined `dis_drv_isr_hd`) |
| 5 | `fvhSEZiN` start | compares `VOUT+0x04` bit 19 with predicted parity; `SDMxSMIp` sets hold; processes API flags (`dis_drv_process_api`: window on → bit 21) |
| 6 | cadence machine `PJfzEfrO@hc_dis_status_drv:469` | decides whether this vsync fetches a frame (30 fps on 60 Hz: every 2nd) |
| 7 | `QZkgoNBD@hc_dis_drv:4150` | calls `request_callback(handler, &Display_Info, &Request_Info)`; detects size/rate changes |
| 8 | `UtRXTdQl`, `vOAUnwNs`, `MyzlsOSy`, `NVWLPOEN`, `viQEQLFP`, `EVISkGgz` | addresses, stride, tile mode, fetch mode |
| 9 | `weugZwHa`, `hEkhJngh@hc_dis_csc_drv:11/252` | colour-space bits and table matrices |
| 10 | `FLuUjQaz@hc_dis_scale_drv:888` (inl. `dis_drv_get_scale_para`), `ZgvBdQYz:1809`, `FOcFzvFi:953` | scale parameters, increments, init phases, coefficients (`liINdFXm@hc_filtgen`) |
| 11 | `KUhCLOVX`, `qMQiiYAk`, `EnYYeANf`, `XrLClHXT` | source size, destination window, table address |
| 12 | `nlOjpNVo` | clears hold; last write of the ISR |

Emulated trace for one 1280×720 4:2:0 frame, tile mode 1, full screen (`run_frame.py --tile 1`,
file `trace_frame_1280x720_tile1.txt`; redundant re-writes of `0x190` with unchanged value
omitted). Emulation setup: `llav_dis_init` with the golden DT, `hc_dis_win_mode`,
`hc_dis_win_onoff(1)`, then the ISR with pending = `0x10` and parity bit toggling.

| # | Physical | Value | Written by |
| --- | --- | --- | --- |
| 1 | `0x18808004` | `0x00001014` | `KiQSrBTH:414` (ack line-meet 0) |
| 2 | `0x18808190` | `0x00a00101` | `SDMxSMIp:184` (hold; bit 21 already set by the previous ISR) |
| 3 | `0x18808160` | `0x00000000` | `UtRXTdQl:71` |
| 4 | `0x18808164` | Y | 〃 |
| 5 | `0x18808168` | Y | 〃 |
| 6 | `0x1880816c` | C | 〃 |
| 7 | `0x18808170` | C | 〃 |
| 8 | `0x18808178` | `0x00500000` | `vOAUnwNs:125` (stride 80) |
| 9 | `0x18808190` | `0x00a00103` | `MyzlsOSy:194` (tile mode 1) |
| 10 | `0x188081e0` | `0x00000000` | `NVWLPOEN:603` |
| 11 | `0x18808190` | `0x00a20103` | `viQEQLFP:221` (frame fetch) |
| 12 | `0x18808194` | `0x00010000` | `EVISkGgz:444` |
| 13 | `0x18808190` | `0x00a24103` | `BQnEGJYk:373` (limited range) |
| 14 | `0x18808190` | `0x20a24103` | `YVrFxsik:390` (table CSC on) |
| 15–18 | `0x18808110/114/118/11c` | `0x00000001`, `0x00000001`, `0x10000000`, `0x10000000` | `ZgvBdQYz:1809` |
| 19–24 | `0x18808100/108/104/1c8/10c/1cc` | `0`, `0`, `0`, `0`, `0x1800003f`, `0` | `FOcFzvFi:953` |
| 25–26 | `0x18808134/138` | `0x04ff0000` | `ZgvBdQYz:1809` |
| 27–30 | `0x1880813c/140/144/148` | `0`, `0`, `1`, `1` | 〃 |
| 31 | `0x18808174` | `0x00000000` | `KUhCLOVX:101` |
| 32 | `0x1880817c` | `0x02d00500` | 〃 |
| 33 | `0x18808178` | `0x00500050` | 〃 |
| 34 | `0x18808180` | `0x000004ff` | `qMQiiYAk:145` |
| 35 | `0x18808184` | `0x000002cf` | 〃 |
| 36 | `0x188081bc` | `0x00000000` | `EnYYeANf:545` |
| 37 | `0x188081e4` | table | `XrLClHXT:658` |
| 38 | `0x18808190` | `0x20a24102` | `nlOjpNVo:189` (release) |

Later ISRs with no new frame write only `0x004`, `0x190` (hold/release) and `0x194`. Nothing has to
be rewritten per frame for a still picture [EMU].

Cross-check against hardware: of the registers `0x100–0x1ff` in the live "clip playing" dump, all
that this trace writes are identical except the three addresses and `0x178` bits 15:9/31:25 [LIVE].
Other scale cases (same emulation): 1920×1080 → `0x110=0x10000001`, `0x114=0x10000001`,
`0x118=0x18000000`, `0x11c=0x18000000`, `0x17c=0x04380780`; 640×360 → `0x10000000`,
`0x10000000`, `0x08000000`, `0x08000000`.

## 6. Proposed minimal routine

File: `scratchpad/re-20261116/de/hcde_show_yuv.c` (`de_show()`, converter, `/dev/mem` front end).
**Never run on the device.** Host checks: `test_regs.py` — final register block identical to the
emulated vendor driver for 7 size/mode cases; applied to the live Linux-idle image it yields the
live clip-playing image except addresses, `0x18c` and `0x1fc` (both status).

```c
/* de = mmap(0x18808000, 0x1000); sw,sh source size; dx,dy,dw,dh window; mode = tile mode */
ctrl = RD(0x190);
WR(0x190, ctrl | 1);                                   /* 1 */
WR(0x160, 0);                                          /* 2 */
WR(0x164, y_phys); WR(0x168, y_phys);                  /* 3 */
WR(0x16c, c_phys); WR(0x170, c_phys);
WR(0x178, (RD(0x178) & 0xfe00ffff) | (stride_tiles << 16));          /* 4 */
WR(0x1e0, 0);                                          /* 5 */
WR(0x194, RD(0x194) & ~1);                             /* 6 */
WR(0x110, pack_h((sw << 16) / dw));                    /* 7 */
WR(0x114, pack_v((sh << 12) / dh));
WR(0x118, pack_h(((sw / 2) << 16) / dw));
WR(0x11c, pack_v(((sh << 12) / dh) / 2));
WR(0x100, 0); WR(0x108, 0); WR(0x104, 0); WR(0x1c8, 0); /* 8 */
WR(0x10c, pack_v(-1024)); WR(0x1cc, 0);                /*   = 0x1800003f */
WR(0x134, (dx + dw - 1) << 16); WR(0x138, (dx + dw - 1) << 16);      /* 9 */
WR(0x13c, 0); WR(0x140, 0); WR(0x144, 1); WR(0x148, 1);
WR(0x174, 0); WR(0x17c, (sh << 16) | sw);              /* 10 */
WR(0x178, (RD(0x178) & ~0x1ff) | ((sw + 15) >> 4));
WR(0x180, (dx << 16) | (dx + dw - 1));                 /* 11 */
WR(0x184, (dy << 16) | (dy + dh - 1));
WR(0x1bc, RD(0x1bc) & ~1);                             /* 12 */
WR(0x1e4, coef_phys);                                  /* 13 */
ctrl = (ctrl & ~0x150786de) | (mode << 1) | (1 << 14) | (1 << 17) | (1 << 21) | (1 << 29);
WR(0x190, ctrl | 1);                                   /* 14 */
WR(0x190, ctrl & ~1);                                  /* 15: shown from the next vsync */
```

| Step | Justification |
| --- | --- |
| 1, 15 | first and last write of every vendor sequence [EMU]; same pattern as the GPL graphics driver's mask bit [SRC] |
| 2 | vendor writes 0 for progressive frames [EMU][LIVE]; a non-zero value is a deinterlacer buffer |
| 3 | `UtRXTdQl:71`; top = bottom as in the boot-logo callback [DISASM] |
| 4, 10 | `vOAUnwNs:125`, `KUhCLOVX:101`, read-modify-write exactly as the accessors do, so the unexplained live bits in `0x178` stay |
| 5, 6, 12 | values the vendor writes in the frame ISR [EMU] |
| 7, 8 | formulas verified against emulation for 7 sizes; `−1024` (−0.25 chroma line) is `(y_v_o_normal − 2048)/2` for a progressive frame-based 4:2:0 source, `scale_init_case = 4` [DISASM `FOcFzvFi`] |
| 9 | constants for linear scaling [EMU][LIVE] |
| 11 | `qMQiiYAk:145` [DISASM][EMU][LIVE] |
| 13 | table must exist before the plane is on; content from `mpcoef_1to1_or_upscale_bt709.bin` or the loader's own table |
| 14 | mask `0x150786de` = bits 1–4, 6–7, 9–10, 15–18, 24, 26, 28: the fields the vendor rewrites per frame (bit 14 is set explicitly); bits 8, 22, 23 from init are kept |

**Making it visible under the Linux framebuffer** [SRC hcfb.c]: either `0x18808308 = 0x00010080`
(graphics global alpha 50 %), or graphics off: `0x350 |= 1; 0x300 &= ~1; 0x350 &= ~1`.

**Suggested order of live tests** (each needs the previous one to pass):

| Test | Action | Expect |
| --- | --- | --- |
| A | dumps of the table below | values as listed |
| B | hold, set bit 21, release; graphics alpha as above | the loader's last frame (probably black: `fillblack=1`) under the console; `0x188081fc` reads 1; `0x18808990` shows bit 21 |
| C | with B active, write `0xeb` to the first `0x73000` bytes at `0x070ea000` through `/dev/mem` (11.5 tile rows of 80 × 512 bytes) | lines 0–351 white over the full width, lines 352–383 white only in the left 640 pixels → confirms 16×32 tiles and stride 80 on hardware |
| D | `hcde_show_yuv --show` with own buffers, mode 1, then mode 0 | test picture; swapped Cb/Cr would show as red/blue exchange |
| E | 1920×1080 source with `mpcoef_1920x1080_to_1280x720.bin` | hardware downscale |

**What could go wrong**

| Risk | Why | Mitigation |
| --- | --- | --- |
| Hold bit is not a hold | semantics inferred | harmless for a still frame; check `0x990` vs `0x190` timing |
| `0x1e4` / frame addresses point to memory that is no longer intact | live values are loader heap: `0x04d58000`, `0x070ea000`, `0x071d0000`. They lie above `mem=71M` today, so Linux does not own them; that changes if `mem=` grows | dump and compare the table before test B; in a driver always program own addresses before bit 21 |
| Table read while the plane is off | unknown whether the DE fetches the table every frame | keep the table valid at all times |
| `0x178` bits 15:9 / 31:25 | origin unknown; for other source sizes they keep the 720p values | start with 1280×720; then try other sizes and, if wrong, write `mb_height` to 31:25 |
| Chroma order | Cb-first is from vendor example source and capture code, not from a displayed picture | test D |
| Tile mode 0 for 4:2:0 on this DE | vendor uses it for 4:2:2 (VIN) and in the boot-logo/MPEG-2 paths | test D |
| Layer order assumption | which end of `0x1e8` is top | if the plane covers the console, swap values in `0x1e8` |
| VC block writes to stale memory | `dual-output = 1`: VC captures HD output into a loader buffer when enabled | check `0x18809004` bit 0 = 0 before enabling the plane |
| Frame memory through `/dev/mem` is cached | DE reads DRAM directly | map with `O_SYNC` (uncached above `high_memory`) or flush |
| Unhandled DE interrupt | `VOUT+0x04` enable = `0x14`, pending bits stay set (live `0x3d`) | keep `DE_INTR` masked until a handler exists; ack by writing the pending bits back |
| Source limits | max source size, max downscale not determined; `bh_half` pre-decimation exists | stay ≤ 1920×1080, ≤ 2:1 |

**Ranges to dump on the live device and expected values, state "loader finished, plane off"**

| Range (physical) | Why | Expected |
| --- | --- | --- |
| `0x18808000–0x188083ff` | shadow registers | already dumped [LIVE]: `0x190=0x20824102`, `0x164=0x168=0x070ea000`, `0x16c=0x170=0x071d0000`, `0x178=0x5a502450`, `0x17c=0x02d00500`, `0x180=0x000004ff`, `0x184=0x000002cf`, `0x110=0x114=0x00000001`, `0x118=0x11c=0x10000000`, `0x10c=0x1800003f`, `0x134=0x138=0x04ff0000`, `0x144=0x148=1`, `0x1b8=0x500`, `0x1e4=0x04d58000`, `0x1e8=0x00003210`, `0x1ec=0x00050000`, `0x1fc=0`, `0x000=0x15`, `0x004` low byte `0x14` |
| `0x18808800–0x18808bff` | active copies | same as shadow at `−0x800`, in particular `0x990 = 0x20824102`, `0x964 = 0x070ea000`, `0x9e4 = 0x04d58000`, `0xb00 = 0x00040001` (graphics on). If this range reads differently, the `+0x800` generalisation is wrong |
| `0x04d58000–0x04d586ff` | loader's coefficient table | scaler part `0x000–0x4ff` equal to `mpcoef_1to1_or_upscale_bt709.bin`; `0x518`: `0100 0000 0000 0000 0000 0100 0000 0000 0000 0000 0100` (identity) |
| `0x070ea000` + `0xE6000`, `0x071d0000` + `0x78000` | last frame | Y ≈ `0x10`, C ≈ `0x80` if the last clip ended black |
| `0x18809000–0x1880907f` | VC | `+0x04` bit 0 = 0 (capture disabled); `+0x30 = 0x02d00500` |
| `0x18800060`, `0x64`, `0x80`, `0x8c` | gates and reset | already dumped [LIVE], see §7 |

## 7. Clocks, resets, gates

`hc_clk_enable(gate)` clears a bit (1 = gated) in `0x18800060` (gates 0–31), `0x18800064`
(32–63) or `0x1880008c` [SRC `drivers/clock/hc_clk_gate.c`].

| What | Register / bit | Vendor action | Live (loader / Linux) | Ev |
| --- | --- | --- | --- | --- |
| `DE_CLK` | `0x18800064` bit 2 | enabled in `UBHlSuFf@dis:1641` | 0 / 0 (on) | [DISASM][EMU][LIVE] |
| `VOU_HD_CLK` | `0x18800064` bit 0 | enabled | 0 / 0 | 〃 |
| `VOU_HD_EXT_CLK`, `DVI_CLK`, `DE_HDMI_CLK` | `0x18800064` bits 18, 17, 7 | enabled | 0 / 0 | 〃 |
| `TVENC_HD_CLK`, `TVENC_SD_CLK` | `0x18800064` bits 5, 3 | enabled | 0 / 0 | 〃 |
| `SGDMA1/2_CLK` | `0x18800064` bits 12, 13 | enabled at the end of `llav_dis_init` | 0 / 0 | 〃 |
| VDAC1–3 | `0x18800064` bits 8–10 | **gated** (bits set, mask `0x700`) when `cvbs-output = 0` and `vga-output = 0` | 1 / 1 | 〃 |
| `LVDS_CLK`, `RGB_CLK`, `PQ_CLK` | `0x1880008c` bits 8, 13, 14 | by `lvds.c` / `rgb.c` / pq, not this library | 0 / 0 | [SRC][LIVE] |
| DE reset | `0x18800080` bits 2 and 3, pulsed 1 → 0 with a 5-tick delay | only if `VOUT+0x00` bit 0 reads 0 | 0 / 0 | [DISASM][EMU] |
| DE4K reset | `0x18800080` bit 31 | only with `de4k-output = 1` | — | [DISASM] |
| Clock selects | `0x18800078`, `0x188003c8` | `hdFhJmXw@hc_dis_hd_v_out_timing:107`, `fmABBLTX@hc_dis_hd_v_out_reg:449` | `0x00080d00`, `0` | [DISASM][LIVE] |

No separate clock, gate or reset for the video plane or its scaler was found: they are inside the
DE core, which is already clocked while the graphics layer works. `0x190` bit 22
(`gate_clock_by_pass`) is left 0 by the vendor.

## 8. Not determined

| Item | Status |
| --- | --- |
| Meaning of `0x190` bits 0 (hold) and 23; of `0x13c–0x148`; of `0x178` bits 15:9 and 31:25 | values known, meaning not |
| Whether every register has an active copy at `+0x800` | shown for 7 registers only |
| Which end of the mix order is on top | inferred |
| `TILE_MODE_2` layout | producer is `libviddrv_imagedec.a`; not analysed |
| A raster / NV12 input mode | none found in `libviddrv.a`; absence in hardware not proven |
| Maximum source size and downscale ratio; behaviour of `bh_half` | not analysed |
| Aux picture (PIP) registers `0x200–0x2ff`, PQ block, deinterlacer | accessors located, not decoded |
| State left by `VIDDEC_RLS(closevp=1, fillblack=1)` beyond what the Linux-idle dump shows | frame buffer contents unknown |
| Coefficient table contents in the loader build | to be dumped (`0x04d58000`) |

Emulator caveats: unwritten registers read 0 and status registers are modelled only where the
driver needs them (`VOUT+0x04`); the bootloader build of the library was not emulated (its
register accessors are byte-identical to the full build, its ISR differs in size).

By-product for the DRM plan: the vblank source is `DE_INTR` (interrupt controller bank 0, bit 2);
enable bits `0x18808004[5:0]`, pending `[13:8]` write-1-to-clear, line-meet lines in `0x18808030`.

## 9. Files (`scratchpad/re-20261116/de/`)

| File | Content |
| --- | --- |
| `regmap_de_hd.json`, `regmap_de_hd.csv`, `mk_regmap.py` | register map with accessor, DWARF parameter, evidence |
| `trace_init.txt` | 2667 ordered MMIO writes of `llav_dis_init` (golden DT) |
| `trace_frame_1280x720_tile1.txt`, `…_tile0.txt`, `trace_frame_1920x1080_tile0.txt` | ordered writes: window mode, window on, 6 ISRs |
| `reg_state.json` | emulated register state after init / frame / window off |
| `mpcoef_*.bin` | coefficient/CSC tables (1792 bytes) generated by the vendor code |
| `hcde_show_yuv.c` | converter + `de_show()` + `/dev/mem` front end (not run on the device) |
| `test_convert.py`, `test_regs.py` | host self tests against the emulated vendor code |
| `emu.py`, `run_frame.py`, `dbg.py`, `probe_tile.py`, `probe_tile_uv.py` | Unicorn harness, frame emulation, tile probes |
| `dwarf_index.py`, `dwarf_names.py`, `dwarf_types.py`, `fn.py` | DWARF indexers, tagged disassembly viewer |
| `full_funcs.json`, `names.json`, `symtags.json`, `dwarf_structs.txt/.json`, `types_priv.txt` | function index (obfuscated name → file:line, signature, inlined names), struct dumps |
| `viddrv.elf`, `link.ld`, `stubs.json`, `viddrv.tag.dis`, `isr_hd.dis` | library linked at `0x80200000` with stubbed externals; disassembly |
| `golden.dts` | copy of the device tree used for emulation |
