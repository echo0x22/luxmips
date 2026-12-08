# HC16xx / D3100 GE — 2D graphics engine (static reverse, 2026-11-17)

Status: **static analysis and host emulation only; nothing ran on the device.** Evidence files are in
`scratchpad/parity-20261117/ge/` (§10). Tags: [SRC] vendor source, [DWARF] `libge.a` debug info,
[DISASM], [GOLDEN addr], [EMU] vendor library executed in Unicorn, [DTS] golden device tree,
[LIVE] existing register dumps, [GUESS].

> **Danger.** Reading `0x18806000..0x18807fff` while the GE clock is gated wedges the SoC until a
> power cycle (CHRONOLOGY §24, July 2026). The gate **is set** under both the loader and Linux today
> ([LIVE] `0x18800064 = 0x3cf9cf50`, bit 4 = 1, also read live on 2026-11-17 01:02). Nothing may touch
> the GE window before §4 steps B and C.

## 0. Result in one screen

| Item | Finding | Confidence |
|---|---|---|
| Block | `0x18806000`, 0x2000 bytes; registers `+0x000..+0x137` (`struct ge_reg_buf`, 0x138 bytes) | high [DTS][DWARF] |
| IRQ | intc hwirq 4 (golden DTS `interrupts = <4>`); enable bit 4 of `0x18800038` | high [DTS], enable bit [SRC irq convention] |
| Clock gate | `GE_CLK` = `0x18800064` bit 4 (1 = gated) | high [SRC `hc_clk_gate.c` HC16_GE_CLK = 4+32][GOLDEN `FUN_8007aab0(30)` = `hc_clk_enable(GE_CLK)`] |
| Reset | `0x18800080` bit 4, pulse 1 → 0 (RTOS 10 ms, GPL Linux 100 µs) | high [SRC `drivers/ge/ge.c` HCGE_RESET] |
| Clock select | `0x1880007c` bits 19:18: 0 = 198, 1 = 148, 2 = 225, 3 = 238 MHz | high [SRC HCGE_SET_CLOCK][DWARF enum `hcge_clock`] |
| Programming model | **command queue in DRAM**: nodes = one group-mask word + the register values of the selected groups; kicked by writing first/last word addresses and `start_type` | high [DWARF][EMU] |
| Operations | fill, blit, stretch blit with polyphase filter, **affine transform** (arbitrary rotation/scale/shear via inverse 2×3 matrix), mirror/flip, 90/180/270, Porter-Duff (12 modes), DirectFB blend functions, global alpha, colour key (src/dst), ROP, CLUT expansion, dither, colour-format conversion | high [EMU traces] |
| Formats | RGB888, ARGB8888, RGB444, ARGB4444, RGB555, ARGB1555, RGB565, CLUT2/4/8, ACLUT88, A1, A8, RGB24_888; RGB order swaps. **No YCbCr formats** | high [DWARF enum `ge_color_fmt`] |
| Coordinates | 12-bit x/y/w/h fields (≤ 4095), pitch 12 bits in pixels | high [DWARF] |
| Golden user | LVGL 2D acceleration (`liblvgl/source/hc-porting/lv_hc_2dge.c`, `fbdev.c`): rect fill, blit, stretch, rotation; 32 of 63 `libge.a` functions match the golden uniquely | high [SRC][GOLDEN map] |

## 1. Block, clocks, interrupt

| What | Register / bit | Vendor action | Evidence |
|---|---|---|---|
| GE window | `0xb8806000` (KSEG1), 0x2000 | mapped as reg 0; SYS window `0xb8800000` 0x1000 as reg 1 | [DTS `ge@18806000`] |
| Command-queue buffer | `cmdq_buf_size = 0x3c000` (245,760 bytes) | allocated by the driver, physical address handed to the library | [DTS][SRC] |
| `GE_CLK` gate | `0x18800064` bit 4 | `hc_clk_enable(GE_CLK)` at open | [SRC][GOLDEN] |
| Reset | `0x18800080` bit 4 | `HCGE_RESET`: set, wait 10 ms, clear (RTOS); GPL Linux driver waits 100 µs | [SRC] |
| Clock select | `0x1880007c` [19:18] | `HCGE_SET_CLOCK(3)` = 238 MHz after reset | [SRC][DWARF] |
| Interrupt | hwirq 4; ISR reads `+0x08` status, writes it back (W1C), advances the queue pointers, re-enables `hq_int_en` (`+0x00` bit 17) | `hc_ge_irq` | [SRC `ge.c:93-161`] |
| Under Linux today | gate set, reset 0, intc bank-0 enable `0x18800038` = 0 (IRQs not routed) | — | [LIVE] |

## 2. Register map (`struct ge_reg_buf`, offsets from `0x18806000`)

Full bit fields: `scratchpad/parity-20261117/ge/ge_reg_buf.txt` / `.json` [DWARF].

| Offset | Name | Key fields |
|---|---|---|
| `+0x000` | `cfg_ctl` | [11:0] hq_trig_line_num, 16 hq_trig_event, **17 hq_int_en**, 18 lq_break_int_en, 19 lq_last_int_en, 20 io_int_en, 24 hq_stop_en, 25 lq_stop_en, **31 cmd_cfg_mode** (1 = command queue) |
| `+0x004` | `sw_start` | [1:0] start_type: 0 disable, 1 IO, **2 HQ**, 3 LQ |
| `+0x008` | `status` (W1C) | 0 hq_finish, 1 lq_finish, 2 io_finish, 8 lq_break, 24..30 per-unit busy (dst, rop, prim, msk, ptn, src, cmd), **31 ge_busy** |
| `+0x010/14` | `hq_fst_ptr` / `hq_lst_ptr` | high-priority queue: physical address of the first word / of the **last word (inclusive)**; `fst` advances to `lst + 4` when done |
| `+0x018/1c/20` | `lq_fst/lst/int_ptr` | low-priority queue |
| `+0x030` | `func` | [2:0] src_mode, [5:3] ptn_mode, [7:6] msk_mode, [10:8] prim_mode, 12 tile_scan_en, 18 clut_en, 19 col_cvt_en, 20 ckey_en, [23:21] rop_mode, 28 rect_clip_en, 29 bit_msk_en, 30 dither_en, 31 rgb_to_argb_en |
| `+0x034/38/3c/40` | `dst_ba`, `dst_type`, `dst_xy`, `dst_wh` | ba [27:0]; type: pitch [11:0], color_format [16:12], h/v scan order 20/21, alpha_out [31:24] |
| `+0x044/48/4c` | `src_ba`, `src_type`, `src_xy` | type adds rgb_order [18:17], expansion, alpha_pol, alpha_range |
| `+0x050..05c` | `ptn_*` (pattern/second source) | `ptn_type` adds 28 stretch_h, 29 stretch_v, **30 affine_trans_en**, font_dw/fill |
| `+0x060..06c` | `msk_*` (mask source) | — |
| `+0x070..080` | `bit_msk`, `clut_ctl`, `clut_ptr`, `clip_xy`, `clip_wh` | — |
| `+0x084` | ROP / blend union (`[org]` and `[dfb]` views) | global alpha, Porter-Duff op, DirectFB src/dst blend factors, colour-key mode, premultiply/demultiply, xor |
| `+0x088/8c` | `ckey_min/max` | colour-key range |
| `+0x090/94/98` | `bg_color`, `fg_color`, `pen_color` | fill colour = `bg_color` |
| `+0x09c..0a8` | `paint_type`, `dither_ra/gb`, `dfb_glb_color` | — |
| `+0x0ac` | `ip_id` | read first in the proposed test |
| `+0x0c0..0ec` | `ge_bitmap1..12_ba` | base-address selectors (`ba_sel` [31:28] of the `*_ba` registers) |
| `+0x0f0..0fc` | `lat_cfg`, `simulate_trig`, `test_cfg`, `ge_meco` | `hcge_hw_reset` writes `lat_cfg = 0` |
| `+0x100` | `ptn_mtx_ctl` | affine enable/mode |
| `+0x108..11c` | `mtx_inv_m00..m12` | **inverse 2×3 affine matrix** (destination → source) |
| `+0x130/134` | `ptn_flt_coeff_cfg/content` | stretch/affine filter coefficients (generated by `hcge_filtgen.c`, which uses soft-float in the library) |

## 3. Command queue format

A queue is a list of nodes; each node starts with a **group word** whose bits select which register
groups follow, then the values of those registers in fixed group order [EMU `all_ops.txt`]. Example:
the LVGL opaque fill of a 64×64 ARGB8888 rectangle is 14 words:

```
02008367  group mask
00a00003  func:  src_mode=3 (solid colour), rop_mode=5
05801000  dst_ba            00001040  dst_type: pitch 64, ARGB8888
05801000  src_ba            00001040  src_type
ff00ff00  bg_color  00000000 fg_color  00000000 pen_color  00000001 paint_type
00000000  dst_xy  00400040 dst_wh (64x64)  00000000 src_xy
00030000  rop/blend (bop=3, aout=3)
```

Kick (register sequence emitted by the library [EMU]): `+0x10 = first word PA`, `+0x14 = last word PA`,
`+0x00 |= 0x80020000` (command mode + HQ interrupt enable), `+0x04 = 2` (HQ start). Completion:
`hq_fst_ptr == last + 4` and `status.ge_busy == 0`; the ISR writes the status back to clear it. The
queue is position independent (no pointers into itself), so it can be copied to any physical address.

Traced operations (one file each, `trace_*.txt`): fills (opaque, blended, RGB565, 1280×720, 4096 wide),
blits between all formats (565↔ARGB with dither, ARGB4444, ARGB1555, LUT8, A8, RGB24, RGB32),
flips H/V, rotations 90/180/270 and 30° (LVGL affine), global alpha, src-over (straight and
premultiplied), all 12 Porter-Duff modes, 10 DirectFB blend-function pairs, colour keys, boolean ROP,
stretches up/down with smoothing and cover mode.

## 4. Safe enable sequence (vendor order) and power-down

From `drivers/ge/ge.c`, `hcge_hw_reset` and `hcge_open` [SRC][EMU]; implemented, host-tested only, as
`scratchpad/parity-20261117/ge/ge_first_fill.sh` (aborts before any GE access if a step fails):

| Step | Action | Notes |
|---|---|---|
| A | read only SYS `0x18800064`, `0x18800080`, `0x1880007c`, `0x18800038` | always-on SYS block; abort if reset bit 4 is already 1 or intc bit 4 is enabled (someone else owns the GE) |
| B | `0x18800064 &= ~(1 << 4)`, read back, check that **only** bit 4 changed | ungate |
| C | `0x18800080 |= 1 << 4`, wait ≥ 10 ms, `&= ~(1 << 4)`, read back | reset pulse **with the clock running** |
| (C2) | optional `0x1880007c` bits 19:18 = 3 (238 MHz) | the first test keeps 0 (198 MHz) |
| D | first GE accesses: read `+0xac` ip_id and `+0x08` status (busy must be 0); `+0xf0 = 0`; `+0x00 |= 1 << 17`; `+0x00 |= 1 << 31` | |
| E | queue words to DRAM (uncached), `+0x10`/`+0x14`, `+0x04 = 2` | |
| F | poll `+0x10` and `+0x08` bit 31 (≤ 200 polls) | no interrupt needed |
| G | CPU reads the destination and canaries around it | |
| Off | wait for `ge_busy == 0`, then set `0x18800064` bit 4 | after re-gating **never** touch `0x18806000..0x18807fff` again |

## 5. First live experiment (proposal, not run)

Fill 64×64 ARGB8888 with `0xff00ff00`, verify by CPU read, canaries before/after the rectangle and after
the queue. Script and words: `ge_first_fill.sh`, `ge_first_fill.words` (generated by the vendor library
under emulation, `first_fill.py`). Conditions: someone at the projector, power cycle possible.

**Memory choice needs a decision:** the suggested scratch area `0x05800000` is the H.264 bitstream
buffer of `luxplay` and `luxmiracast` (they use `0x05800000..0x07600000`); the script refuses to run while
either process is up. Prefer a range nobody else uses (free-DDR users
today: plane buffers `0x04b00000..0x04c7ffff`, DE VC capture `0x04c00000..0x04e00000`, SCPU
`0x04f40000+`, vfrt staging `0x05200000`, SCPU app buffers `0x05300000` (5 MiB), luxplay/luxmiracast
`0x057ff000..0x08000000`).

## 6. Expected benefit

Not measured. The CPU writes the uncached plane/fb at ~45–100 MB/s (a 1280×720×4 frame = 3.7 MB costs
~37–80 ms; LuxMenu needs dirty rectangles and `pref 30` tricks to stay at 60 Hz). The GE reads/writes
DRAM itself at 198–238 MHz; even at a conservative 300 MB/s a full-screen fill or blend is ~12 ms of
engine time and **zero CPU time**. Biggest wins: full-screen fades and morphs in LuxMenu, scaled game
blits (ClassiCube/Doom/emulators: render small, GE stretches with filtering into the 720p ARGB layer),
photo viewer zoom/rotate, UI rotation for ceiling/rear projection, LVGL apps.

Limits: no YCbCr in or out (the video plane's soft layer stays CPU or decoder-scaler work); 12-bit
coordinates; the affine path is 2×3, so a true trapezoid (keystone) is only an approximation by strips;
the vendor filter generator uses soft-float (precompute the coefficient tables on the host).

## 7. Linux driver shape

1. **Kernel**: small platform driver `hc16xx-ge` (char device), owning: clock gate (via the clk driver,
   gate 36), reset, clock select, a `dma_alloc_coherent` command ring, completion by polling `status`
   (or IRQ 4 once the intc routing is known; under Linux `0x18800038` is 0 today). One ioctl submits a
   user-built queue after **validating** every node (whitelisted groups; every `*_ba` + extent inside
   dma-bufs/fb memory the caller owns), one ioctl waits for a fence/serial number.
2. **User space**: `libvfge` with fill/blit/stretch/blend/rotate builders (formats/opcodes from §2–3);
   LuxMenu's compositor and the games' present path call it; an LVGL draw unit for later LVGL apps.
3. **DRM** later: use the GE for `drm_fb_helper` damage blits and for rotating the primary plane
   (180° + flip for ceiling mounts) instead of the current CPU bottom-up copy.

Effort: M (kernel ~600 lines + library ~1000 lines). Risk: low after §5 succeeds; the only hazard is
the gated-read wedge, which the driver eliminates by never mapping the window before step C.

## 8. Not determined

| Item | Status |
|---|---|
| Real throughput (MB/s) and the effect of the 238 MHz clock | needs §5 + timing |
| Whether intc hwirq 4 reaches the 74Kc under Linux | untested (IRQ 19/IR never fired either) |
| Cache/coherency rules (does the GE snoop? no: assume uncached or explicit flush) | [GUESS] flush needed |
| LQ queue and `lq_break` semantics | not traced |
| `tile_scan_en` (tiled sources, e.g. decoder output) | field known, use unknown |

## 9. Golden firmware

`golden_libge_map.json`: 63 `libge.a` functions compared by relocation-normalised instructions; 32 match
the golden uniquely (all core API, node context and state functions); the filter generator does not
(compiled differently). The golden uses the GE only through LVGL's port (`lv_hc_2dge.c`).

## 10. Files (`scratchpad/parity-20261117/ge/`)

| File | Content |
|---|---|
| `ge_reg_buf.txt/.json`, `dw_structs.txt`, `dw_enums.txt`, `dw_funcs.txt`, `dw_globals.txt`, `hcge_state.json`, `ge_dwarf.py` | DWARF extraction from `libge.a` |
| `hcge_*.dis`, `ge.elf`, `ge.elf.dis`, `build_ge_elf.py`, `link_ge.ld`, `stubs_ge.json` | the library linked for emulation and its disassembly |
| `ge_emu.py`, `run_ops.py`, `all_ops.txt`, `batch2.txt`, `trace_*.txt` | Unicorn harness with a fake `/dev/ge`; captured command queues per operation |
| `golden_libge_map.json` | instruction match against the golden |
| `first_fill.py`, `ge_first_fill.words`, `ge_first_fill.sh` | the first live experiment (proposal; host-tested with a fake devmem only) |
| `sys_live.py` | decodes gate/reset/clock-select from the existing live SYS dumps |
