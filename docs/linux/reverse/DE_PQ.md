# HC16xx / D3100 display path — picture quality (PQ, CSC, enhance)

2026-11-17. Static analysis and host emulation only; the projector was not touched. Builds on
[DE_VIDEO_PLANE.md](DE_VIDEO_PLANE.md) (register map of the DE at `0x18808000`, coefficient table
`0x1e4`, `0x190` control bits); nothing from there is repeated. Scripts, data and emulator output:
`scratchpad/parity-20261117/pq/` (§9).

**Evidence tags** as in DE_VIDEO_PLANE.md, plus:

| Tag | Meaning |
| --- | --- |
| [SRC] | vendor source in the repo: `SDK-rtos/components/cmds/source/pq/*`, `hc-examples/source/pq_tool/*`, `kernel/source/drivers/video/hc16xx_fb*.c`, `liblvgl/source/hc-porting/keystone_sw_fix.c`, pristine app `SDK_variants/hclinux-2024.02.y.2/hclinux/SOURCE/applications/hcprojectorapp/hcprojector_app/` |
| [DWARF] [DISASM] [EMU] | `libviddrv.a` (linked as `scratchpad/re-20261116/de/viddrv.elf`), units `dev/pq/pq.c`, `src/driver/pq/hc_pq_{api,drv,reg}.c`, `hc_dis_drv.c`, `hcsc_gen1.c`, `scaler_detail_enhance.c`, `hc_dyn_enh.c` |
| [GOLDEN addr] | golden firmware, Ghidra output in `analysis/golden_reverse/decompiled/main/functions/<addr>.c`, data read from `extracted/partitions/firmware_projector.bin` (base `0x80001000`) |
| [LIVE] | existing dumps `scratchpad/re-20261116/live/{linux-idle-1,loader-clip-1}.vfd` (DE `0x18808000+0x400`, SYS `0x18800000+0x400` only; **no PQ block, no SYS `0x444..0x44c`**) |

## 0. Result in one screen

| Item | Finding | Confidence |
| --- | --- | --- |
| Three independent PQ stages | (1) **PQ block** `0x18836000`: post-mixer RGB colour management (degamma LUT → 3×3 → gain/offset → soft limiter → gamma LUT); (2) **video plane**: brightness/contrast/RGB gain/black level in the CSC words of the coefficient table (`0x1e4` → `+0x518/+0x530`), saturation/hue/sharpness through the indexed port `0x1880814c`; (3) **graphics layer (GMA)**: its own RGB→YCbCr matrix with brightness/contrast/saturation/hue folded in, 13 words in the DRAM block header (dword 144), sharpness nibble | high [SRC][DISASM][EMU] |
| What applies to everything | **only the PQ block**: it sits between the DE output and the panel interfaces, selected by the SYS video-source mux `0x18800444/448/44c`. Vendor brightness/contrast/saturation are applied twice, once per layer (fb ioctl + DIS ioctl) | high [SRC pq_tool.c][EMU] |
| Vendor use of the PQ block | colour temperature only (Cold / Standard / Warm), three device-tuned tables in the golden | high [GOLDEN 0x8004feac] |
| Clock | `PQ_CLK` = `0x1880008c` bit 14 (gate enum 70); ungated in both live dumps | high [SRC][DISASM `hc_clk_enable(70)`][LIVE] |
| Update semantics | PQ registers are written from the DE vblank callback (one-shot), stages disabled first, LUTs re-sent only if changed, mux switched last | high [DISASM][EMU]; whether the block has shadow registers: not determined |
| Noise reduction, CTI/LTI, skin tone | none found. Dynamic contrast exists in software (`hc_dyn_enh.c`, CPU histogram, video plane only, off) | medium |

## 1. Blocks and data path

| Block | KSEG1 | Physical | Role | Ev |
| --- | --- | --- | --- | --- |
| PQ | `0xb8836000` | `0x18836000` | RGB post-processing of the DE output | [SRC `hc_pq_reg.h` `PQ_REG_BASE_ADDR`][DISASM `nHqgvAfZ@hc_pq_reg:25`: `lui 0xb883; +0x6000`] |
| SYS video source mux | `0xb8800444/448/44c` | `0x18800444/448/44c` | selects the source of the PQ input and of each panel interface | [SRC pq_tool.c `__pq_start`, `lvds_hal.c`][DISASM `ipurigJL@pq:334`] |
| DE HD main picture | `0x18808100..` | | video-plane CSC + enhance port | DE_VIDEO_PLANE.md |
| DE GMA | `0x18808300` | | graphics layer, CSC in DMBA block | [SRC `hc16xx_fb.c`] |

Data path (vendor naming: FXDE = the HD DE, 4KDE = DE4K, HDMI_PQ = PQ output):

```
video plane ─CSC(table 0x1e4)+port 0x14c─┐
GMA layer   ─CSC(DMBA block dword 144)───┴─ mixer ─ VOUT (keystone 0xF0) ─ FXDE out ─┬──────────────── LVDS/RGB (src 0)
                                                                                     └─ PQ 0x18836000 ─ LVDS/RGB (src 3)
```

SYS mux fields written by the vendor PQ start [SRC pq_tool.c][EMU `emu_pq.py`]:

| Register | Bits | Field | PQ start writes |
| --- | --- | --- | --- |
| `0x18800444` | 21:20 | PQ clock source (0 FXDE, 1 4KDE) | 0 (`de4k-output = 0`) |
| `0x18800444` | 13:12, 9:8 | LVDS clock source (lvds_hal) | untouched by PQ |
| `0x18800448` | 5:4 | PQ data source (0 FXDE, 1 4KDE) | 0 |
| `0x18800448` | 1:0 | HDMI TX source (3 = PQ) | 3 |
| `0x18800448` | 15:12 | LVDS ch0/ch1 source (2 bits each, 3 = PQ) | `0xF` |
| `0x18800448` | 17:16 / 19:18 | MIPI / RGB source (3 = PQ) | 3 / 3 |
| `0x1880044c` | 2:0, 6:4, 10:8 | RGB R/G/B data source | 7 |
| `0x1880044c` | 30:28 | per-channel "high to low" flag, set if the previous R/G/B source was ≤ 3 | 1,1,1 |

Emulated result from an all-zero mux: `0x448 = 0x000ff003`, `0x44c = 0x70000777`, `0x444` unchanged
[EMU]. The golden LVDS node has `src-sel = <0>`, i.e. LVDS fed directly by the DE until PQ is
started [GOLDEN DTS]. **Probe P1, read live 2026-11-17 01:2x under Linux (drm1, DDR 1200):**
`0x18800440 = 0x80000003`, `0x444 = 0x00000000`, `0x448 = 0x005ff003`, `0x44c = 0x70120777`, `0x8c = 0xffff9e7f`
(PQ_CLK on). `0x448[15:12] = 0xF`, `[17:16] = [19:18] = [1:0] = 3`: **LVDS and RGB are already fed through
the PQ block** (something in the loader chain ran PQ start); `0x44c` RGB sources 7, flags 7 [LIVE]. So
Linux can address the selected PQ block while retaining this route. A subsequent P2 read on drm1
confirmed control `0x3f`, matrix words `001e040e 1fff0000 000003f2 00030001 00000420`,
gain `00808080` and offset zero. The active matrix differs from the three golden images in §4.
LuxMenu records this per-boot calibration. Brightness and white balance adjust the three packed gain bytes at offset `0x34`. Saturation mixes the calibrated RGB matrix at offsets `0x20–0x30` with its luma transform, restoring the original five words at 50.
[Readback](../../../scratchpad/silent-20261117/pq-before.log)

**Why this means "everything":** the PQ input is the DE output after mixing; the vendor's own OSD
edge anti-aliaser for keystone (`keystone_sw_fix.c`, `kaf_set_pq_param`) pre-compensates OSD
edge pixels with the PQ gamma LUTs, which only makes sense if PQ processes the OSD [SRC].

## 2. PQ block register map (`0x18836000`)

Offsets and bitfields from `hc_pq_reg.h` [SRC], identical accessors in the blob [DISASM
`hc_pq_reg.c`], values from emulation with the golden tables [EMU].

| Off | Bits | Field | Notes |
| --- | --- | --- | --- |
| 0x00 | 0 | `pq_en` | vendor "stop" leaves 1 with all stages off |
| 0x00 | 1 / 2 / 3 / 4 / 5 | `igam_en` / `mtx_en` / `gntf_en` / `slmt_en` / `gam_en` | stage enables; golden: `0x3f` |
| 0x10 | 7:0 / 15:8 / 31 | `linear_slope` / `linear_region` / `linear_region_enable` | linear toe of the degamma: golden 228/21/1 = `0x800015e4`. Slope Q8 (228/256 ≈ 0.89 matches the LUT's first points) [GUESS on scaling] |
| 0x20 | 12:0 / 28:16 | `mtx_c00` / `mtx_c01` | 13-bit two's complement, 1024 = 1.0; rows = output R,G,B (row sums: standard 1024/1025/1024, cold 931/1020/1353, warm 1585/908/461) |
| 0x24 | 12:0 / 28:16 | `c02` / `c10` | |
| 0x28 | 12:0 / 28:16 | `c11` / `c12` | |
| 0x2c | 12:0 / 28:16 | `c20` / `c21` | |
| 0x30 | 12:0 | `c22` | |
| 0x34 | 7:0 / 15:8 / 23:16 | gain R / G / B | 128 = 1.0; golden `0x00808080` |
| 0x38 | 7:0 / 15:8 / 23:16 | offset R / G / B | golden 0; SDK accepts signed integers, writes the low byte; hardware scale unmeasured (§2.1) |
| 0x40 | 7:0 / 14:8 / 19:16 / 30 / 31 | `slmt_delta` / `slmt_slope` / `slmt_neg_oftgn` / `slmt_max_en` / `slmt_neg_en` | soft limiter (negative and over-range values after the matrix); golden `0xc004081d` |
| 0x60 / 0x64 / 0x68 | 11:0 data0, 23:12 data1, 29:24 addr, 31 write | degamma LUT R/G/B write port | 34 writes per channel: word k = entries 2k, 2k+1; word 33 = entry 66 only |
| 0x70 / 0x74 / 0x78 | 11:0, 23:12, 30:24 addr, 31 write | gamma LUT R/G/B write port | 66 writes per channel (131 entries) |
| 0x44–0x5c, 0x6c, 0x7c– | — | — | not used by any vendor code; content not determined |

LUT format [SRC pq.h, pq_tool.c, keystone_sw_fix.c][DISASM `uvUdyyQg@pq:192`, `WATtxZwG@pq:248`]:

| LUT | Entries | Input | Output | Interpolation (as the vendor's software model does it) |
| --- | --- | --- | --- | --- |
| degamma (`invgamma`) | 67: index k ↔ input code 4(k−1); k = 0, 65, 66 are guard points | 8-bit code | 10-bit linear 0..1023, 12-bit signed storage | 4-tap, 4 phases: `{0,256,0,0} {-14,210,70,-10} {-16,144,144,-16} {-10,70,210,-14}` |
| gamma | 131: index k ↔ linear 8(k−1); k = 0, 129, 130 guard | 10-bit linear | 8-bit code | 4-tap, 8 phases (table in `keystone_sw_fix.c:gamma_lookup`) |

The driver clamps degamma entries 0..64 to ≤ 1023 and gamma entries 0..128 to ≤ 255 before packing
[DISASM]. Order of operations: degamma (or the linear toe below `linear_region`) → matrix →
gain/offset → soft limiter → gamma [SRC struct order and names]; exact arithmetic of the stages
after the matrix: [GUESS]. Host model of the grey transfer: `pq_model.py`.

### 2.1 Contrast and the live loader profile, 18 November

The booted OmniBoot v6 DDR3-1066 release contains a `struct pq_settings` named
`standard` at file offset `0x121884` in its uncompressed loader body. Its nine
matrix coefficients, gains and offsets match the complete P2 readback in §1.
The loader's inverse-gamma table maps input grey 128 to linear 266. The gamma
table maps linear 512 to output grey 181. The all-three-channel LUT SHA-256 values
are `38053e5fa003f49677d1cfcab4f42cb3f287b0452258550eaf2490985a9389b3`
and `eecfcf38d87a8667d22a7dda270b1f0b64a224e4dcb33af28d79f1dc93a43537`,
respectively. These values describe the archived firmware. The hardware LUT
contents cannot currently be read back by a verified interface.
[Release profile check](../../../scratchpad/settings-now/contrast/profile.py)

`hcuapi/pq.h` declares signed `gntf_offset_r/g/b`, and the SDK's `pq_cfg.c`
parses decimal signed offsets. The hardware accessors store eight bits per
channel. The loader, all three factory presets and P2 use zero offsets. None
of those gives the numeric weight of one offset step in linear light or proves
whether it is added before or after gain. Either choice affects a midpoint-
preserving contrast operation, especially with non-neutral brightness or
white balance. An MMIO readback verifies the byte written, but measuring its
effect requires optical samples or a verified **post-PQ** capture.

A standalone MIPS diagnostic varies only the red offset by ±4, ±8 and ±16
over a static greyscale ramp, returning to the original word between steps.
Green and blue provide unchanged references for a fixed-exposure capture.
The sequence preserved the reserved byte, other channels, gain and matrix on
x86 and QEMU. No hardware run or optical measurement is recorded. The UI does
not expose this experimental path. [Probe source](../../../scratchpad/settings-now/contrast/offset_probe.c)

### 2.2 LuxMenu mixed-output contrast

LuxMenu uses the last gamma stage of the qualified OmniBoot profile. It adjusts
each of the 131 archived output knots around code 128 with a slope from 0.5 to
1.5. Grade 50 reproduces every calibrated knot on all three channels. The neutral
knots, the pivot and all 21 grades are covered by the host and MIPS simulation.
The input matrix and gain remain available for saturation and white balance
independently of contrast.

The driver checks the loader identifier, calibrated matrix, PQ routing, stage
enables, toe and limiter before enabling this control. It leaves the LUT alone
at startup when the saved value is neutral and this process has no per-boot
ownership marker. During an adjustment it waits for a field boundary, bypasses
gamma while programming 66 packed words per channel and restores the enable
bits. The register at each LUT port acknowledges the final address. On the
live projector the 50 → 55 → 50 sequence completed with those acknowledgements
and the original gain and matrix intact. Measuring projected grey levels still
requires optical samples.

[Driver](../../../luxmips/src/luxmenu/picture.c) · [Round-trip test](../../../luxmips/src/luxmenu/sim/test_picture.c)

## 3. Vendor driver behaviour (`/dev/pq`, `dev/pq/pq.c`)

| ioctl | Code | Does | Ev |
| --- | --- | --- | --- |
| open | — | `hc_clk_enable(PQ_CLK)`, HAL init, reads `0x1880044c` to compute the high-to-low flags (`pq_get_rgb_init_cfg`) | [DISASM `AKQvgTdH@pq:518`] |
| `PQ_SET_PARAM` | `0x89a82502` | copies `struct pq_settings` (0x9a8 bytes), marks changed LUTs (`pq_check_param_change`, bits 0..5 = invgamma R/G/B, gamma R/G/B), packs LUT words; **no register writes** | [DISASM `dwfiZdla@pq:462`][EMU] |
| `PQ_START` | `0x20002500` | `hc_dis_ioctl(dev, 57, cb)` registers a one-shot DE vblank callback (`pq_reg_vblank_cb`) | [DISASM][EMU] |
| vblank callback | — | stage enables off (bit 0 kept) → `0x10` → matrix → gain → offset → limiter → changed LUTs → stage enables → `pq_en` → SYS mux (§1) → unregister callback | [DISASM `ipurigJL@pq:334`, `zpVmLQls@pq:415`][EMU: 337 writes for the first table] |
| `PQ_STOP` | `0x20002501` | immediately: all stages off, `pq_en = 1`; mux stays on PQ | [DISASM `hdDXKzLN@pq:425`][EMU] |
| `pq_init` (boot) | — | only if `/dev/mipi` exists: enables DE/DE4K/PQ clocks and starts PQ for MIPI. **Not taken on the VF320** (no MIPI) | [DISASM `pq_init`] |

Who ungates `PQ_CLK` in the loader (`0x8c = f8009e7f`) is not determined; Linux leaves it on
(`ffff9e7f`) [LIVE].

## 4. Golden picture settings

Colour temperature [GOLDEN 0x8004feac `set_color_temperature`, data `0x81d43458..`]:
enum 0 = Cold (`0x81d43e2c`), 1 = Standard (`0x81d43484`), 2 = Warm (`0x81d447d4`) (same enum as SDK
`factory_setting.h`). Header: tools `1.2.7`, data `20231023145431`, device primaries R(0.66,0.35)
G(0.30,0.62) B(0.15,0.06), white D65. **Different from the SDK app tables** (SDK data `20221102152409`).
Applied at boot from the picture-panel init [GOLDEN 0x8004fdb4 ← 0x8001e858]. Full tables:
`golden_pq_tables.json`; register images: `emu_out/pq_driver.json`.

| Table | Matrix c00..c22 | Gain | Linear | Limiter | Degamma | Gamma first points | Grey 128 → (model) |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Standard | 1000 24 0 / −10 1035 0 / 27 29 968 | 128×3 | 21, 228 | 1,1,4,8,29 | shared (−3,0,4,7,…,1023,1056) | −10,0,10,16,22 … 255 | 163/163/163 (brightened mid-tones) |
| Cold | 962 −17 −14 / −7 1033 −6 / 33 55 1265 | 128×3 | 21, 228 | same | same | −18,0,18,26,33 … 256 | 116/122/142 |
| Warm | 1199 350 36 / −28 927 9 / 18 −9 452 | 128×3 | 21, 228 | same | same | as Cold | 155/115/79 |

Picture modes [GOLDEN 0x8004f944, values are strings parsed with `strtol`, op order at `0x81d43430`]:

| Mode | Contrast | Brightness | Colour (saturation) | Sharpness | Names (SDK order, labels by string ID only) |
| --- | --- | --- | --- | --- | --- |
| 0 | 55 | 50 | 65 | 5 | Standard [GUESS] |
| 1 | 60 | 49 | 60 | 5 | Dynamic [GUESS] |
| 2 | 45 | 50 | 45 | 4 | Mild [GUESS] |
| 3 | user, defaults 50/50/50/5 (`0x81d43434`) | | | | User |

SDK app differs only in mode 0 (50/50/50/5) [SRC picture.c]. Hue is not in any golden mode. Each
value goes to both layers: `HCFBIOSET_ENHANCE` on `/dev/fb0` (contrast floored at 10 for the fb
only), then `DIS_SET_VIDEO_ENHANCE` [GOLDEN 0x8004f584, 0x8004f4cc][SRC picture.c `set_enhance1`].

## 5. Video plane enhance (`DIS_SET_VIDEO_ENHANCE` `0x800c0e06`)

`struct dis_video_enhance {distype; u16 enhance_type; u16 grade; bool enable}`; type bits in
`hcuapi/dis.h`; bit 15 selects the factory set instead of the user set. Applied in the vsync ISR
(API flags in `DIS_PRIV_INFO+0x14`, `WEBDmjif@hc_dis_drv:3720` maps grades to `ycc_adj_t`/`rgb_adj_t`,
`hcsc_gen1.c` builds the matrices) [DISASM][DWARF]. Measured by sweeping every type [EMU
`emu_enhance.py`, `emu_port14c.py`]:

| Control | Range (default) | Where | Mapping (exact for all tested grades) |
| --- | --- | --- | --- |
| Brightness | 0..100 (50) | table `+0x530` black level Y (20-bit two's complement) | `trunc((g−50)·219/50) · 1024` (±219 8-bit luma codes) |
| Contrast | 0..100 (50) | table `+0x518` back-end matrix diagonal (12-bit, 256 = 1.0), all three rows | `trunc(256·g/50)` → 0..512; also scales chroma |
| R/G/B gain | 0..100 (50) | full back-end 3×3 (RGB gain converted into YCbCr) | e.g. G = 0 → `[[73,34,84],[101,238,−46],[119,−22,202]]` |
| Black level R/G/B | 0..255 (0) | black levels Y/Cb/Cr | full-range RGB code → limited YCbCr ×1024 (R 64 → 11968, −6592, 28784) |
| Saturation | 0..100 (50) | port index 7 | `256·g/50`, clamp 511 |
| Hue | 0..100 (50) | port index 8 = sin, 9 = cos (Q8, signed 10-bit) | angle `(g−50)/50 · 180°` (`nuMxOSLK@hc_filtgen:1109`) |
| Sharpness | 0..10 (5) | port index 3 (sign-magnitude nibble) | `g≥5: g−5`; `g<5: 8 | (5−g)`. With DT `sde-en = 1` the scaler-coefficient peaking of `scaler_detail_enhance.c` is used instead (golden: `sde-en = 0`) |
| Factory + user | | | contrast, saturation multiply (`f/50·u/50`); brightness, hue, sharpness add |

Enhance port `0x1880814c` [DISASM `FCkTuyLW/ZfChXdIz@hc_dis_hd_reg:55/60`]: write
`index[3:0] | 0x10 | value[25:16]`; read back = write the index without bit 4, read bits 25:16.
Init values: i0 0, i1 256, i2 0, i3 0, i4 0, i5 256, i6 0, i7 256, i8 0, i9 256 (live `0x01000019`
= last write i9) [DISASM `rqLBYzGo@hc_dis_drv:3449`][LIVE]. Meaning of i0–i2, i4–i6: not determined.

So for the video plane the answer to "is the scaler-table CSC the place?" is: **yes for
brightness, contrast, RGB gain and black level; no for saturation, hue and sharpness** (port
registers). The table is rewritten in place in the ISR and `0x1e4` is rewritten every frame [EMU].
`0x1e4` table words `+0x578` (`0x0a100009, 0x0c100009`) and `+0x580` (360 bytes zero) were not
changed by any control: not determined.

Golden presets through this path [EMU `emu_presets.py`]: mode 0 → diagonal 281, i7 332; mode 1 →
diagonal 307, Y black −4096, i7 307; mode 2 → diagonal 230, i7 230, i3 9.

## 6. Graphics layer enhance (GMA)

`hc16xx_fb.c` keeps `hcfb_enhance_t {brightness, contrast, saturation, hue, sharpness, cscmode}`,
generates 13 ints with `generate_enhance_coef()` and copies them into the DMBA block at byte 576 of
the block buffer (= dword 144 in our DRM driver, `HC_GMA_BLOCK_ENHANCE_DWORD`); `0x300` bit
18 = enhance/sharpness on, bit 19 = CSC bypass [SRC]. Coefficients: 3×(3 weights + offset) RGB→YCbCr,
512 = 1.0 (BT.709 default `93,314,32,0, −52,−173,225,0, 225,−204,−21,0`), word 12 = sharpness
`clamp(s−5,−5,5) & 0xf`. Mapping: `Ly = (b−50)·64/50`, `Sy = c/50` (or `1+(c−50)/50`),
`Sc` likewise, `Ly += (1−Sy)·64`, hue rotation of the chroma rows. Host port with golden presets:
`gma_enhance_coef.py` → `emu_out/gma_enhance_coef.json` (mode 0 `103,346,35,−2813,…`).

## 7. Clocks, resets

| What | Register | Ev |
| --- | --- | --- |
| `PQ_CLK` | `0x1880008c` bit 14 (1 = gated); RGB_CLK bit 13, LVDS_CLK bit 8 | [SRC `hc_clk_gate.c`/`.h`: enum 70 → `14+352`][DISASM][LIVE both 0] |
| PQ reset | none found | [DISASM] |
| GMA / video-plane enhance | inside DE, `DE_CLK` (DE_VIDEO_PLANE §7) | |

## 8. Not determined

| Item | Status |
| --- | --- |
| SYS mux and PQ under Linux/loader | Linux P1 and P2 in §1. Full PQ state under the loader remains unmeasured. |
| PQ shadow/latch behaviour; read-back of LUT ports | vendor programs in vblank with stages off; hardware semantics unknown |
| PQ registers 0x44–0x5c, 0x7c+; offset sign; arithmetic of gain/limiter | unknown |
| Port indices i0–i2, i4–i6; table words `+0x578/+0x580` | values known, meaning not |
| Picture-mode label strings 0x7f–0x82 | only string IDs; names by analogy with SDK |
| PQ pass-through exactness with `pq_en = 1`, stages off | vendor relies on it (`PQ_STOP`); not verified |

**Proposed read-only probes** (via `redump.loader_dump()` or `linux_dump()`; loader preferred, it
survives a bus hang):

| # | Range | Why safe | Expect |
| --- | --- | --- | --- |
| P1 | `0x18800440`, len `0x10` | SYS block holds the clock gates themselves, always clocked; `0x000–0x3ff` already dumped; vendor `pq.c` reads `0x44c` without enabling anything | `0x448[15:12] = 0` (LVDS from DE) unless something ran PQ start |
| P2 | read `0x1880008c` first; only if bit 14 = 0: `0x18836000`, len `0x48` (skip the LUT write ports `0x60–0x78`) | `PQ_CLK` ungated in both existing dumps; GE-style wedge risk only applies to gated blocks | all zero if never programmed; else a golden-like image (`0x00 = 0x3f`, `0x34 = 0x00808080`) |

## 9. Files (`scratchpad/parity-20261117/pq/`)

| File | Content |
| --- | --- |
| `vfd.py` | read-only VFD1 dump parser (no device import) |
| `golden_pq_tables.py`, `golden_pq_tables.json` | golden colour-temperature tables, decoded |
| `emu_common.py` | wrapper around `scratchpad/re-20261116/de/{emu,run_frame}.py` (imported read-only) |
| `emu_pq.py` → `emu_out/pq_driver.json` | `/dev/pq` driver with golden tables: every PQ/SYS write |
| `emu_enhance.py`, `emu_port14c.py`, `emu_presets.py` → `emu_out/enhance_*.json`, `golden_presets_video.json` | video-plane enhance sweeps |
| `gma_enhance_coef.py` → `emu_out/gma_enhance_coef.json` | graphics-layer coefficient generator (host port) |
| `pq_model.py` | grey-ramp model of the PQ transfer [GUESS-level arithmetic] |
