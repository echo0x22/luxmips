# HC16xx / D3100 display path — keystone, zoom, aspect, flip/rotate

2026-11-17. Static analysis and host emulation only; the projector was not touched. Builds on
[DE_VIDEO_PLANE.md](DE_VIDEO_PLANE.md) (video plane, scaler) and [DE_PQ.md](DE_PQ.md) (tags, files).
Scripts and output: `scratchpad/parity-20261117/pq/` (`emu_keystone.py` → `emu_out/keystone_zoom.json`).

## 0. Result in one screen

| Feature | Where it is done | Applies to | Confidence |
| --- | --- | --- | --- |
| Keystone | **hardware, DE output stage (VOUT)**: one register `0x188080f0` = top width / bottom width / enable, per-line horizontal resampling of the mixed picture, background colour `0x188080f4` | video + OSD + everything | high [DISASM][EMU][GOLDEN 0x8017f8d4][LIVE] |
| Keystone kind | vertical (trapezoid, symmetric, two widths) only; no horizontal or 4-corner register | | high (no other field or accessor) |
| OSD edge AA | software in LVGL (`keystone_sw_fix.c`, 3–4 px per edge) | OSD | high [SRC] |
| Zoom / "Display Size" | app: both layers scaled separately — OSD by the GMA scaler (`HCFBIOSET_SCALE` + `LEFTTOP_POS`), video by `DIS_SET_ZOOM` (main-picture window) | both | high [SRC][GOLDEN][EMU] |
| Aspect 4:3/16:9/Auto | same mechanism, rectangle 960×720 / 1280×720 / full | both | high [SRC] |
| Flip / rotate, 4 projection modes | **no DE hardware**. OSD: GE 2D blit in the LVGL flush (vendor) / CPU blit in the Linux DRM driver; video: by the source (H.264 secondary copy orientation `0x18802404`, VIN rotate/mirror, `swxf` software) | per layer | high |
| 1920×1080 canvas | a software coordinate space of the DIS API (zoom rects ×2/3 → panel pixels); the fb DT `scale` is overridden by the app at start | | high [EMU][SRC] |

## 1. Keystone registers (DE HD VOUT, `0x18808000 +`)

| Off | Bits | Field | Notes | Ev |
| --- | --- | --- | --- | --- |
| 0x0f0 | 31 | enable | set only if `info.enable` and top ≠ bottom | [DISASM `QVNqdCHj@hc_dis_hd_v_out_reg:518`][EMU] |
| 0x0f0 | 27:16 | width of the **first output line** (`width_up`) | pixels of the 1280 active line; exact field width not determined (≥ 11 bits used) | 〃 |
| 0x0f0 | 15:0 | width of the last output line (`width_down`) | | 〃 |
| 0x0f4 | 29:20 / 19:10 / 9:0 | background Y / Cb / Cr, **10-bit** | written only if `bg_enable`; the uapi passes 8-bit values unscaled (vendor bug). Reset/live value `0x04080200` = (64, 512, 512) = black | [DISASM][EMU][LIVE] |
| 0x000 | 2 | cleared before and set after the keystone write (also around clock/timing setup) | "VOUT update enable" [GUESS]; live `0x15` | [DISASM `VCzuxEgM/dppMpMYk`][LIVE] |

Emulated values [EMU]: 1280/1280 → `0x05000500`; 1272/1280 → `0x84f80500`; 1000/1280 → `0x83e80500`;
400/1280 → `0x81900500`; 1280/400 → `0x85000190`; bg (16,128,128) → `0xf4 = 0x01020080`; disable →
`0x03e80500`. **No main-picture register changes** with `height = 0`. Live: `0xf0 = 0` (off) [LIVE].

Sequence: `DIS_SET_KEYSTONE_PARAM` stores `dis_keystone_info` in `DIS_PRIV_INFO+0xbd4` and sets API
flag `0x800`; the next vsync ISR (`fvhSEZiN@hc_dis_drv:2859`) calls `QVNqdCHj(base, info,
phy_height = PRIV+0x870, &PRIV+0xbe8)`: clear `0x000` bit 2, write `0xf0` (and `0xf4`), set bit 2;
then, only for dual-channel LVDS (`g_sysdts.lvds.enable && channel_mode == 1`), wait for pending
bit 0 and set `0x18860004` bit 0 (LVDS block). VF320: `channel-mode = 0` → not done [DISASM][DWARF
`struct sysdts` +0x278][GOLDEN DTS]. DE4K base `0xb883a000` is rejected.

Shape: per line y the picture is resampled to `w(y) = up + (down−up)·y/(H−1)` pixels, centred, the
rest filled with the background colour [SRC `keystone_sw_fix.c calc_keystone_side_delta`: left/right
offset `(bottom−top)/2` at one end, 0 at the other; "to avoid keystone HW interp artifact, last two
pixels are set to BG"]. No vertical redistribution of lines (only two widths exist) [GUESS].

SDK-blob extension `info.height` (not in the golden): if `height < panel height`,
`GOopljbH@:498` extrapolates the widths to the full panel and the video window is shifted/squeezed
by `panel − height` lines (EMU: height 600, 1000/1280 → `0xf0 = 0x83b00500`, `0x184 = 0x007802cf`,
`0x114 = 0x06003301`). Golden passes a 0x1c-byte param (one extra trailing u32, always 0) and its
writer `0x8017f8d4` has the same `0xf0/0xf4` encoding without the height logic [GOLDEN 0x801a1de8,
0x80053ccc].

App logic [SRC keystone.c][GOLDEN 0x80053ccc, 0x8005032c, boot apply 0x80053bdc ← 0x8001e858]:
two widths stored in sysdata (params 0x24/0x25), max = `DIS_GET_SCREEN_INFO.w` = 1280 [EMU], step 8,
minimum 400 (golden; SDK `1920/4 = 480`); "up" key shrinks one width or restores the other,
never both below max. Orientation note: on this panel DE line 0 is shown at the **bottom** of the
projected picture (a comment in our DRM driver), so `width_up` (bits 27:16) is the projected bottom
edge [GUESS from that comment; verify].

## 2. Zoom, "Display Size Adjust", aspect

| Path | Coordinates | Hardware | Ev |
| --- | --- | --- | --- |
| Video `DIS_SET_ZOOM` (`0x801c0e02`, `{distype, layer, src, dst, active_mode}`) | 1920×1080 virtual canvas | main-picture window/scaler: dst (96,54,1728,972) → `0x180 = 0x004004bf`, `0x184 = 0x002402ab`, `0x110 = 0x03047101`; (480,270,960,540) → `0x014003bf/0x00b4021b`, incr. 2.0 | [EMU] |
| OSD `HCFBIOSET_SCALE {h_div,v_div,h_mul,v_mul}` + `HCFBIOSET_SET_LEFTTOP_POS` | panel pixels | GMA scaler in the DMBA header (`inc_h/inc_v` 4.12, `sx..ey`, 4-tap H/3-tap V filter coefs, edge preserve) | [SRC hc16xx_fb.c `hcfb_set_scale`, `gma_dmba_update`] |
| `DIS_SET_ASPECT_MODE` (`0x80100e03`) | — | used by the app only with `DIS_NORMAL_SCALE`/`DIS_PILLBOX`; no register change for a 16:9 source [EMU] | [SRC com_api.c] |

Display Size (sys_scale.c / golden 0x80058164): rectangle `w = W − n·W/100`, `h = H − n·H/100`,
centred; golden `n = 0..25` (UI shows `100−n` %), SDK 0..50. 4:3 → `w·3/4` (960×720), 16:9 →
1280×720, Auto/Reset → full screen, `n = 0`. Video rect = OSD rect ×1920/1280, ×1080/720 minus
`X/Y_AMENDMENT` (2/1). Both layers are always set together; there is no global output scaler.

The fb DT `scale = <1280 720 1920 1080>` makes hcfb place the OSD on a 1920-wide grid with a 1.5×
upscale; on Linux this cropped (port-kit DTS now `<1280 720 1280 720>`). The vendor app resets it at
start: `sys_scala_init → osd_zoom` issues `HCFBIOSET_SCALE {1280,720,1280,720}` in Auto mode
[SRC sys_scale.c][GOLDEN 0x80057f88 → 0x80057dec, called from 0x8001e858].

## 3. Flip / rotate and the projection modes

| UI (setup.c `flip_vec`) | `FLIP_MODE_*` | rotate, h_flip | after DTS `rotate=180, h_flip=1` (`api_transfer_rotate_mode_for_screen`) | net transform of the OSD in memory | projected image |
| --- | --- | --- | --- | --- | --- |
| Front Table (default) | 0 `REAR` | 0, 0 | 180, 1 | vertical flip | upright (panel compensation only) |
| Front Ceiling | 1 `CEILING_REAR` | 180, 0 | 0, 1 | horizontal mirror | rotated 180° |
| Back Table | 2 `FRONT` | 0, 1 | 180, 0 | 180° rotation | mirrored left-right |
| Back Ceiling | 3 `CEILING_FRONT` | 180, 1 | 0, 0 | none | mirrored top-bottom |

[SRC flip.c, com_api.c, setup.c][GOLDEN 0x80049d6c tables `80afc79f = 0,0,1,1` (h_flip), `80afc7a3 =
0,2,0,2` (rotate)]. "Projected image" column assumes line 0 appears at the bottom (our DRM
driver's comment) [GUESS for columns 6].

Who applies it: OSD — LVGL flush `lv_ge_blit()` with `angle/h_flip/v_flip` on the GE 2D engine
[SRC hc-porting/fbdev.c]; video — `hcplayer_change_rotate_mirror_type` → decoder; HDMI/CVBS in →
`hdmi_rx_set_rotate_mode/_mirror_mode`, `tv_dec` rotate [DWARF]. No DE accessor takes a flip,
mirror or rotate parameter [DWARF: full parameter scan]. `DIS_SET_ROTATE` (`0x800c0e19`) rotates the
currently shown frame in memory (CPU + SGDMA, `dis_rotate.c`, `dis_dma.c`) for stills.

## 4. Proposed Linux (LuxMIPS) mapping

| Feature | DRM interface | Implementation | Effort | Risk |
| --- | --- | --- | --- | --- |
| Keystone | CRTC range props `keystone_top`, `keystone_bottom` (400..1280, default 1280) or one signed `keystone` | write `0xf0` (+ `0xf4 = 0x04080200`) in atomic flush/vblank, bit 2 of `0x000` around it | S | low: single DE register, DE clocked |
| Keystone OSD AA | — | optional: soften 3–4 edge px in the CPU blit (port of KAF) | M | none |
| Projection modes | plane `rotation` with `ROTATE_0/180`, `REFLECT_X/Y` on primary and overlay | primary: extend the existing CPU blit (already does `flip_y`); video: H.264 secondary-copy orientation `0x18802404` bits 28:27 (0 none, 1 = 180°, 2 = mirror, 3 = vertical flip; H264_DECODER.md), CPU for other sources | S (OSD) / M (video) | low |
| Display Size | connector TV margins (`drm_mode_create_tv_margin_properties`) applied to all planes | needs GMA hardware scaling in the DRM driver (currently rejects scaled layers) + video window | M | medium: GMA scaler coefs/line buffer (`0x3b8`) untested on Linux |
| Aspect | connector `scaling mode` for the video plane; 4:3 OSD via margins | src/dst rects | S | low |
| Zoom (video) | overlay plane SRC/CRTC rects | `0x110..0x184` per DE_VIDEO_PLANE §6 | S | low |

Safest first experiment (not run): under the DRM console, `0x18808000 &= ~4;
0x188080f0 = 0x84e00500; 0x18808000 |= 4` (top line 1248, bottom 1280 → 16-px black wedges at one
end), observe which projected edge narrows, then write `0x188080f0 = 0` to revert. Read-only first
if wanted: `0x188080f0/f4` and `0x18808000` (already known: `0`, `0x04080200`, `0x15`).

## 5. Not determined

| Item | Status |
| --- | --- |
| Exact width of the `0xf0` fields, maximum legal width | ≤ 1280 used |
| Meaning of VOUT `0x000` bit 2 | toggled around writes; hold/enable [GUESS] |
| Which projected edge `width_up` is | inferred from the panel orientation note |
| Filter used for the keystone resampling, vertical behaviour | not visible in registers |
| GMA scaler on Linux (coefs, `0x3b8` line-buffer combination) | vendor code only |
| Golden extra keystone field (param size 0x1c) | always 0 |
