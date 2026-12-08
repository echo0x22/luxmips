# HC16xx / D3100 hardware H.264 decoder — reverse-engineering notes (2026-11-16)

Static analysis on the laptop only (no device access). Sources: vendor `libviddrv_h264dec.a` and
`libviddrv.a` (DWARF present, function names obfuscated, type/member names intact), vendor GPL-side
sources in `SDK-rtos`, the golden device DTB, and a Unicorn harness that runs the vendor driver code.

Evidence tags: **[DWARF]** debug-info types / line tables · **[DISASM]** read from disassembly ·
**[EMU]** observed while running the vendor object code in the harness · **[SRC]** vendor source file ·
**[GUESS]** inference, not proven.

Nothing here has been run against the real hardware. Everything marked [EMU] is what the vendor
*driver* does; what the *hardware* does with it is only known through the driver's expectations.

Working files: `scratchpad/re-20261116/h264/` (see §10).

---

## Own driver code, any stream (2026-11-16 night)

`clean_dev/linux_modern/vfh264/` generates the queues itself (SPS/PPS/slice parsing, POC, DPB,
reference lists, vendor quirks): identical to the vendor driver on 917 traced pictures, and on the
hardware 26 of 27 test streams decode bit-exact up to 1080p High with B pyramids and MBAFF
(1080p ~9.5 ms per picture). Details: that directory's README.

## FIRST LIGHT: hardware decode from Linux, bit-exact (2026-11-16 night)

The command queues produced by the emulation harness for `base720_noscale` (IDR + 2 P pictures),
relocated into free DDR, were run on the real decoder from Linux user space
(`clean_dev/linux_modern/vdec-probe/`). Each picture: queue finished in 3.3-3.4 ms, `MB_COUNT`
3600, no error; all three output frames are 100 % identical to ffmpeg's decode (Y, Cb, Cr).
That confirms §3 (queue format and start/ack), the field mapping of the traced registers, the
bitstream hand-over of §6, reference handling for P pictures and the output format of §7.2.
No clock/reset writes were needed under Linux; the IRQ stays disabled in the intc and the queue
status bit is polled.

## Secondary scaler copy = the orientation fix for this panel (measured 2026-11-16 night)

With `CTRL.scale_en` (bit 8 of `0x2280`) set in the queue and, written directly before the kick,
`0x18802430` = copy Y, `0x18802434` = copy C, `0x18802400` = `0x500` (1280, output width),
`0x18802404` = orientation, the decoder writes a second tile-mode-1 picture of the same size:

| `0x18802404` | copy is | match with the decoded picture so transformed |
|---|---|---|
| `0x00000000` | unchanged | 96.6 % |
| `0x08000000` | rotated 180° | 96.6 % |
| `0x10000000` | mirrored left-right | 96.6 % |
| `0x18000000` | **flipped upside down** (what the loader uses; right for the VF320 panel) | 96.6 % |

The copy goes through the scaler's filter even at 1:1, hence not bit-exact (small differences only).
Cost: decode time 3.3 -> ~4 ms per 720p picture. So the upside-down panel needs no CPU work:
decode with the flipped copy and point the video plane at the copy.

## Confirmed live (2026-11-16 night, loader `dump1` dumping while its clip decodes)

- Registers at `0x18802000` are live during playback: `TOP+0x00 = 1`, `TOP+0xC4 = 0x001f0020`
  (32 records, hw position 31), `H264+0x08C` (MB count) = `0xe10` = 3600 = 80x45 macroblocks.
- The command queue in RAM (`0x04dd9000`) has exactly the record format of §3: e.g. value
  `0x03ed4f2c`, control `0x3312200f` = op 1, register `0x2200`, byte enable `0xF`; the same value
  is in `H264+0x000`.
- Frame buffers at the top of the vendor pool decode to the expected pictures with the tile-mode-1
  formula of §7.2 (2 of 7 slots held the current clip, the rest stale data). Output format confirmed.
- Secondary scaler `0x18802400`: `+0x30/+0x34` = `0x070ea000/0x071d0000` = the buffers the video
  plane was showing: the loader displays the scaler copy, not a decoder slot.

## 1. Summary

| Item | Finding | Tag |
| --- | --- | --- |
| Register blocks | `0x18802000` VE top + command queue, `0x18802200` H.264 core, `0x18802300` aux, `0x18802400` secondary scaler (KSEG1 `0xb88022xx`). Vendor writes offsets up to `+0xE8`; treat `0x18802000–0x188024ff` as one `reg` | DISASM |
| Interrupt | `H264_INTR = 8 + 1` → bit 1 of SoC intc bank 0 (`intc@18800028`, hwirq 1). `VE_INTR` (bank 1 bit 25) exists in the linker script but is not referenced by the H.264 driver | SRC+DISASM |
| Model | Hardware does entropy decoding (CAVLC and CABAC), reconstruction, deblocking. Software parses SPS/PPS/slice header and builds lists/DPB. Confirmed stateless per slice | DWARF+EMU |
| Register access | Almost all per-slice registers are **not** written by the CPU: the driver fills a *command queue* (8-byte records) in RAM and the hardware executes it. One queue = one picture (all slices), one interrupt | DISASM+EMU |
| Bitstream | Raw Annex-B bytes in place (start codes and emulation-prevention bytes present); window in 256-byte units + bit offset of `slice_data()` + bit length | DISASM+EMU |
| Output | Two planes (Y, interleaved CbCr 4:2:0) in 16×32 **tiles** with a row swizzle ("tile mode 1"), not raster | DISASM+SRC |
| 1280×720 frame | Y `0xE6000` + C `0x78000` = `0x15E000` (1 433 600) bytes; vendor allocated 7 for a 1-reference stream | DISASM+EMU |
| Limits | Profiles 66/77/88/100 accepted (110 passes the check); decoder opened as "profile 110, level 41"; 1920×1088 High + B-frames goes through the whole driver path | DISASM+EMU |

---

## 2. Bases, interrupt, clocks, reset

### 2.1 Register bases [DISASM `viddec_h264.c:1795` hardware-init function]

Set when `hc_sys_get_chip_id()` returns `0x10000` or `0x10001` (it returns `0x10001` when
`SYS[0x00] >> 16 == 0x1600`):

| Vendor global (header line) | Value | Used for |
| --- | --- | --- |
| line 62 | `0xb8802000` | VE top: enable, command queue |
| line 65 | `0xb8802200` | H.264 registers (all `REG_WR(offset)` accessors) |
| line 63 | `0xb8802300` | aux block: `+0x10/+0x14` read in ISR; `func_type 1` registers `+0x00..+0x24` |
| line 64 | `0xb8802400` | secondary scaled output: `+0x00`, `+0x04`, `+0x30`, `+0x34` |

No DTS node carries these addresses: the vendor DT node `/hcrtos/video-engine` has only tuning
properties (below); bases and IRQ are compiled in.

### 2.2 SYS block (`0x18800000`) bits touched

Boot-time, `llav_vdec_init()` in `libviddrv.a` [DISASM `vdec/vdec.c:267`], in this order:

| # | Register | Operation | Meaning | Tag |
| --- | --- | --- | --- | --- |
| 1 | `SYS+0x60` | clear bit 13 | `hc_clk_enable(VDEC_CLK)`: gate bit 1 = clock off | DISASM + SRC `hc_clk_gate.c` |
| 2 | `SYS+0x64` | clear bit 1 | `hc_clk_enable(VE_CLK)` | DISASM + SRC |
| 3 | `SYS+0x80` | clear bit 1 | release VE reset | DISASM |
| 4 | `SYS+0x84` | clear bit 31 | second reset bit, exact target unknown | DISASM |
| 5 | `SYS+0x3A0` | `(old & 0xffff) \| ((10*pll_MHz - 24)/24 << 16) \| 0x80000000` | VE digital PLL; DT `ve-dig-pll-clk = 500` → field 207. HC16xx only | DISASM |
| 6 | `SYS+0x7C` | bits [26:24] = DT `clock` | VE clock select: 0 148M, 1 170M, 2 198M, 3 225M, 4 297M, 5 396M, 6 450M, 7 dig PLL. Device DT: **5** | DISASM + SRC dts comment |

Decoder open (H.264 plugin init) [DISASM+EMU]:

| # | Access | Meaning |
| --- | --- | --- |
| 1 | `SYS+0x28 \|= 0x2` | interrupt **polarity** for line 1 (H.264); the enables are `SYS+0x38/0x3c` (Linux: the irqchip). Corrected 2026-11-23 from the Ghidra pass (`docs/soc/video-decode.md`, `clean_dev/re-ghidra/FINDINGS.md` #21); earlier text said "unmask" |
| 2 | register ISR on IRQ 9 (vendor numbering = 8 + bank0 bit 1) | |
| 3 | `TOP+0x00 = 1` | **decoder select** (1 = H.264), not a "VE enable"; written again after every reset pulse. All decoders reset through one bit (`SYS+0x80` bit 1), so both video engines reset together (corrected 2026-11-23, FINDINGS #21) |

No reset pulse at open [EMU]. Reset pulse, used in the ISR error path [DISASM `viddec_h264.c:123`]:
`SYS+0x80` byte write `0x02`, delay 50 µs, byte write `0x00`, `SYS+0x28 |= 2`, assert
`(CTRL_STATE & 0x0017ff00) == 0`, `TOP+0x00 = 1`. A second helper [DISASM `viddec_h264_reg.c:752`]
holds reset for 1000 µs using 32-bit accesses.

### 2.3 Device DT values (golden DTB `/hcrtos/video-engine`)

`clock=5`, `ve-dig-pll-clk=500`, `avc-extra-fb-num=3`, `avc-mb-nei-size=0xf000`,
`avc-cmd-queue-size=0x10000`, `avc-vbv-size=0x80000`, `avc-mem-size=0x31fc000` (52.4 MiB),
`mm-fb-size=0x10cf200`, `mm-vbv-size=0x12c000`, `mm-mf-size=0x198c00`.

---

## 3. Command queue [DISASM `viddec_h264_reg.c:23`, `viddec_h264.c:166/179`; EMU]

Record = 8 bytes, little endian:

| Bytes | Content |
| --- | --- |
| 0–3 | `value` |
| 4–7 | `(op << 20) \| ((addr & 0xffff) << 4) \| byte_en` — `addr` = low 16 bits of the KSEG1 register address (`0x2244` for `0xb8802244`); byte 7 is not written by the driver |

| `op` | `byte_en` | Use by the vendor | Meaning |
| --- | --- | --- | --- |
| 1 | `0xF` | all register writes | write `value` to register [DISASM] |
| 4 | 1 | `addr = CTRL_STATE`, `value = 1` | wait until `(reg & value) != 0` (decode_finish) [GUESS] |
| 4 | 0 | `addr = CTRL_STATE`, `value = 0x836fff00` | wait until `(reg & value) == 0` (busy bits idle) [GUESS] |

Every slice block ends with: `START_TYPE = 0xF`, op4/be1, op4/be0, `CTRL_STATE = 5` [DISASM lines 1161–1171].

Start (CPU writes, in this order) [DISASM+EMU]:

| Write | Value |
| --- | --- |
| `TOP+0xC0` | `(queue_addr & 0x0fffff00) \| 0x10000000` (bit 28 `cmd_queue_int_en`; bit 29 `cmd_queue_en` left 0) |
| `TOP+0xC4` | number of records (bits [15:0]) |
| `TOP+0xC8` | `1` |

The queue buffer is addressed through KSEG1 by the driver (uncached), 256-byte aligned, vendor size
`0x10000` (8192 records). The driver asserts `bytes_written <= size`.

Completion [DISASM ISR `viddec_h264.c:359`]:

| Step | Access |
| --- | --- |
| 1 | read `TOP+0xCC`, bit 0 = queue finished |
| 2 | `TOP+0xC0 = 0` |
| 3 | `H264+0x88 = 7` |
| 4 | `TOP+0xCC = 1` |
| 5 | read `H264+0x88` → bit 1 `decode_error` |
| 6 | read `H264+0x8C` [15:0] = decoded MB count; with the error bit clear the picture is still treated as failed when `2*count < PicSizeInMbs` (combined with an `mb_y` check that was not fully read) |
| 7 | on error: read `H264+0x90` (mb_y) and do the reset pulse of §2.2 |

All interrupt-enable bits of `CTRL` [6:0] are 0 in every trace: the only interrupt source used is the
queue-finished one. Polling is not used by the vendor. A direct (non-queue) register write helper
exists, restricted to offsets `< 0xFC`, but no traced path uses it for per-slice registers.

Unknown: exact write semantics of `CTRL_STATE` (the ISR writes 7 and then still expects to read the
error bit), meaning of byte 7 / `file_idx` argument (always 0), whether `TOP+0xC4[31:16]` (hw position)
is usable for progress.

---

## 4. Register map

Machine-readable: `scratchpad/re-20261116/h264/regmap.json`, `regmap.csv` (38 registers, all bitfields).
Bitfields are [DWARF] (`T_H264_REG` and member types); offsets are [DISASM] (accessor functions in
`viddec_h264_reg.c`). Path: Q = via command queue, D = direct CPU access.

### 4.1 VE top `0x18802000`

| Off | Name | Path | Fields / use |
| --- | --- | --- | --- |
| 0x00 | VE_TOP_00 | D | write 1 = enable |
| 0x04 | VE_TOP_04 | D | written 0 whenever `CTRL` is prepared; purpose unknown |
| 0xC0 | CMDQ_CTRL | D | [27:8] `cmd_queue_start_addr`, 28 `cmd_queue_int_en`, 29 `cmd_queue_en` |
| 0xC4 | CMDQ_LENGTH | D | [15:0] `cmd_queue_len`, [31:16] `cmd_queue_pos_hw` |
| 0xC8 | CMDQ_START | D | write 1 |
| 0xCC | CMDQ_INT_STATUS | D | bit 0, write 1 to acknowledge |

### 4.2 H.264 core `0x18802200`

| Off | Name | Path | Bitfields (msb:lsb) |
| --- | --- | --- | --- |
| 0x00 | SPS_RBSP | Q | 7:0 `pic_height_in_map_units_minus1`, 15:8 `pic_width_in_mbs_minus1`, 16 `direct_8x8_inference_flag`, 17 `mb_adaptive_frame_field_flag`, 18 `frame_mbs_only_flag`, 20:19 `chroma_format_idc`, 28:21 `level_idc` |
| 0x04 | PPS_RBSP | Q | 0 `transform_8x8_mode_flag`, 1 `constrained_intra_pred_flag`, 3:2 `weighted_bipred_idc`, 4 `weighted_pred_flag`, 9:5 `num_ref_idx_l1_active_minus1`, 14:10 `num_ref_idx_l0_active_minus1` (PPS defaults), 15 `entropy_coding_mode_flag`, 31 `redundant_pic_cnt_present_flag` |
| 0x08 | SHS1 | Q | 1:0 `cabac_init_idc`, 2 `direct_spatial_mv_pred_flag`, 3 `bottom_field_flag`, 4 `field_pic_flag`, 5 `first_slice_in_pic`, 11:8 `slice_type` (0 P, 1 B, 2 I), 12 `nal_ref_flag`, 23:16 `first_mb_y`, 31:24 `first_mb_x` |
| 0x0C | SHS2 | Q | 3:0 `slice_beta_offset_div2`, 7:4 `slice_alpha_c0_offset_div2`, 9:8 `disable_deblocking_filter_idc`, 12 *(obfuscated)* = num_ref_idx_active_override_flag, 20:16 *(obf.)* = num_ref_idx_l1_active_minus1, 28:24 *(obf.)* = num_ref_idx_l0_active_minus1 — the three names are [GUESS], consistent with all traces |
| 0x10 | SHS_PWT1 | Q | 26:24 `chroma_log2_weight_denom`, 30:28 `luma_log2_weight_denom` |
| 0x14 | SHS_PWT2 | Q | write port: 15:0 `weight_pred_SRAM_wdata`, 23:16 `weight_pred_SRAM_waddr`, 31 `weight_exist_flag`. One write `0` when weights are not applied |
| 0x18 | SCALE_NEW | Q | write port: 15:0 two 8-bit list entries, 18:16 `ycbcr_scale` (list index; <6 = 4×4, ≥6 = 8×8), 20 `first_scaling_value_in_mat`, 23 `scaling_matrix_flat_flag`. Flat = single write `0x00800000` |
| 0x1C | SHS_QP | Q | 5:0 `slice_qpy`, 13:8 `chroma_qp_index_offset`, 21:16 `second_chroma_qp_index_offset` (6-bit two's complement) |
| 0x30 | VLD_BADDR | Q | 27:8 `vld_byte_start_address`, 28 `vbv_buf_data_valid`, 29 `vbv_buf_data_last`, 30 `vbv_buf_data_first` |
| 0x34 | VLD_BIT_OFFSET | Q | 32-bit |
| 0x38 | VLD_BIT_LENGTH | Q | 32-bit |
| 0x3C | VBV_ENDADDR | Q | 27:8 `vld_byte_end_address`, 31:28 `vbv_base_address` |
| 0x40 | REF_LIST_MAP | Q | 0 `storage_buf_fld_sel_list0`, 5:1 `storage_buf_idx_list0`, 8 `storage_buf_fld_sel_list1`, 13:9 `storage_buf_idx_list1`, 20:16 `ref_idx`, 31 `ref_idx_rw` |
| 0x44 | STORAGE_BUF_INFO_CFG | Q | 2:0 `sub_idx`, 12:8 `storage_buf_idx`, 31 `storage_buf_info_cfg_rw` |
| 0x48 | STORAGE_BUF_INFO_DATA | Q | data for 0x44. `sub_idx`: 0 top POC, 1 bottom POC, 2 ref info, 3 Y address, 4 C address |
| 0x4C | CUR_STORAGE_BUF_IDX | Q | slot of the picture being decoded |
| 0x50 | MBCOL_ADDR | Q | physical address |
| 0x54 | MBNEIGH_ADDR | Q | physical address |
| 0x80 | CTRL | Q | 0 `ve_finish_int_en`, 1 `ve_error_int_en`, 2 `vld_mem_req_int_en`, 3 `pa_err_int_en`, 4 `mb_int_en`, 5 `over_int_en`, 6 `Err_concealment_int_enable`, 7 `watch_en`, 8 `scale_en`, 9 `pull_down_detech_en`, 10 `lf_en`, 11 `err_concealment_en`, 12 `not_wr_rec_pic_flag`, 13 `eptb_detector_en`, 14 `stcd_detector_en`, 23:16 `pic_stride` (MBs), 25:24 `avc_class_select`, 27:26 `avc_mccf_mode` (always cleared before write), 29 `avc_decode_mode` |
| 0x84 | START_TYPE | Q | `0xF` |
| 0x88 | CTRL_STATE | D+Q | 0 `decode_finish`, 1 `decode_error`, 2 `vld_mem_req`, 3 `avc_error_concealment`, 4 `wd_mb_slow_int`, 5 `wd_mb_hang_int`, 6 `avc_pa_err_int`, 8 `vld_rdma_busy`, 9 `vld_busy`, 10 `iq_busy`, 11 `mvp_busy`, 12 `idct_busy`, 13 `intrap_busy`, 14 `mcr_busy`, 15 `imgrec_busy`, 16 `dblk_busy`, 17 `lf_busy`, 18 `scale_busy`, 19 `intram_busy`, 20 `pd_busy`, 23 `intrap4inter_wb_busy`, 24–28 fifo-not-empty flags |
| 0x8C | MB_COUNT | D rd / Q wr | [15:0]; driver writes 0 before the first slice of a picture |
| 0x90 | MBA | D rd | 6:0 `mb_y`, 22:16 `mb_x` |
| 0xB0, 0xB4 | — | D | setter exists (`regb0`, `regb4`), unused in traced paths |
| 0xE8 | MB_OTHRD | Q | [6:0] MB overtime threshold, vendor writes 20 |

Ref info word (`sub_idx 2`, [DWARF] `H264_REG_FRAME_STRUCT_REF_INFO`): 1:0 `top_ref_type`,
5:4 `bot_ref_type`, 9:8 `frm_struct`. Encoding [DISASM lines 973–1058]:
ref_type 0 = short-term reference, 1 = long-term, 2 = not used for reference, 3 = field absent;
frm_struct 0 = frame, 1 = field picture, 2 = MBAFF frame.

### 4.3 Secondary scaler `0x18802400` and aux `0x18802300` [DISASM+EMU]

Only used when the driver decides it needs a down-scaled copy (`CTRL.scale_en = 1`). Direct writes
before the queue starts: `+0x30` scaled Y address, `+0x34` scaled C address, `+0x00 = 0x140`,
`+0x04 = 0x6666` (values from one run with a fake display description; fields not decoded).
`0x18802310/14` are read in the ISR as Y/C addresses for a picture histogram. Not needed for decoding.

---

## 5. Per-slice programming sequence [DISASM `h264_drv_decode_slice`, `viddec_h264.c:609–1180`; EMU]

Queue contents for one slice, in vendor order. `S` = slot number (0..18).

| # | Register | Value |
| --- | --- | --- |
| 0 | 0x44/0x48 pairs | *once per sequence, at the head of the first picture's queue:* for every allocated frame `S`: `0x80000003 \| S<<8` → Y phys, `0x80000004 \| S<<8` → C phys |
| 1 | 0x00 SPS | from SPS: `level_idc`, `chroma_format_idc`, `frame_mbs_only_flag`, `mb_adaptive_frame_field_flag`, `direct_8x8_inference_flag`, `pic_width_in_mbs_minus1`, `pic_height_in_map_units_minus1` |
| 2 | 0x04 PPS | `entropy_coding_mode_flag`, `num_ref_idx_l0/l1_default_active_minus1`, `weighted_pred_flag`, `weighted_bipred_idc`, `constrained_intra_pred_flag`, `redundant_pic_cnt_present_flag`, `transform_8x8_mode_flag` |
| 3 | 0x08 SHS1 | `first_mb` as (x, y), `is_first_slice`, `nal_ref_idc != 0`, `slice_type % 5`, `field_pic_flag`, `bottom_field_flag`, `direct_spatial_mv_pred_flag`, `cabac_init_idc` |
| 4 | 0x0C SHS2 | override flag + active ref counts (see §4.2), `disable_deblocking_filter_idc`, `slice_alpha_c0_offset_div2`, `slice_beta_offset_div2` |
| 5 | 0x10, 0x14… | weight denominators; then explicit weight table (entries 0,3,6,… first, then the rest) or a single `0` |
| 6 | 0x18… | scaling lists (8 or 32 writes per list) or `0x00800000` |
| 7 | 0x1C | `SliceQPY`, PPS chroma QP offsets |
| 8 | 0xE8 | 20 |
| 9 | 0x80 CTRL | `((width+15)>>4) << 16 \| 0x6000` (+ `0x100` when scaling) |
| 10 | 0x8C | 0 — first slice of the picture only |
| 11 | 0x50, 0x54 | mbcol, mbneigh physical addresses |
| 12 | 0x40 × n | P/B only: for `i < max(len(list0), len(list1))`: `0x80000000 \| i<<16 \| slot(list1[i])<<9 \| bottom(list1[i])<<8 \| slot(list0[i])<<1 \| bottom(list0[i])` |
| 13 | 0x44/0x48 × 5 | current picture slot: Y, C, top POC, bottom POC, ref info |
| 14 | 0x44/0x48 × 5 each | every other slot still in use (references): same five entries |
| 15 | 0x4C | current slot |
| 16 | 0x34, 0x38, 0x3C, 0x30 | bitstream (§6) — `VLD_BADDR` last |
| 17 | 0x84 | `0xF` |
| 18 | op4, op4, 0x88 = 5 | wait finish, wait idle, clear |

Multi-slice [EMU `base720_3slices`]: the whole block 1–18 is repeated per slice in the same queue
(only step 10 is skipped); `first_slice_in_pic` is set only in the first; one kick and one interrupt
per picture. The vendor starts a picture only when it sees the beginning of the next one (or an AUD).

MBAFF: only list0/list1 are programmed; the per-field lists are not sent [DISASM].

Explicit weighted prediction: table layout partly known only (`waddr` 0x00+ luma, 0x20+ chroma in the
High trace); the builder was not read. Not needed for Baseline.

---

## 6. Bitstream hand-over [DISASM `viddec_h264_vbv.c:55–100`, `viddec_h264.c:1111–1161`; EMU]

The vendor does **not** copy the access unit: in the KSHM work mode the "VBV" is laid over the input
packet.

| Quantity | Rule |
| --- | --- |
| Window start | packet address rounded down to 256 bytes → `VLD_BADDR[27:8]`; flags `0x70000000` (valid, first, last) |
| Window end | packet end rounded up to 256; if the window is then smaller than `packet_size + 8`, add 256; end = start + size − 1 → `VBV_ENDADDR[27:8]`; bit 28 of `VBV_ENDADDR` = address bit 28 of the window start |
| `VLD_BIT_OFFSET` | `(addr_of_00_00_01 − window_start + 4) * 8 + slice_header_bits`; for AVCC input `+ nal_length_size + 1` instead of `+4`. CABAC: rounded up to a byte boundary. Wraps at window size (ring) |
| `VLD_BIT_LENGTH` | `nal_len*8 − slice_header_bits − rbsp_trailing_bits − cabac_alignment_bits` |
| Stream form | raw NAL bytes; `CTRL.eptb_detector_en` and `stcd_detector_en` are always set, so the hardware removes emulation-prevention bytes and sees start codes itself |

Check [EMU]: 720p IDR, slice start code at byte 671 → offset `0x1532` = (671+4)·8 + 26;
offset + length = packet bits − 1 (one trailing stop bit).

The vendor finds NAL boundaries with the SoC DMA block (`dma_copy` with `src == dst`, flag 32, then
`dma_get_start_code`) — a hardware start-code scanner; a Linux driver gets offsets from user space.

Unknown: whether `slice_header_bits` must count emulation-prevention bytes that fall inside the
slice header (rare). Alignment requirement of the buffer beyond the 256-byte window granularity.
Addresses are physical below 256 MiB (KSEG bits are masked off).

---

## 7. Buffers

### 7.1 Vendor allocation [DISASM+EMU]

One `mmz_memalign(align 0x100)` of `0x329b000` bytes, carved as: VBV `0x80000` (unused in KSHM mode),
command queue `0x10000`, MB neighbour `0xF000`, "avc mem" `0x31fc000`. Frame buffers are taken from
the top of avc mem, mbcol directly below.

| Buffer | Size | Tag |
| --- | --- | --- |
| Frame Y | `wmb * 512 * ceil(hmb/2)`, `wmb=(w+15)>>4`, `hmb=(h+15)>>4` | DISASM `viddec_h264.c:2562` |
| Frame C | `wmb * 512 * ceil(ceil(hmb/2)/2)`; C directly follows Y | DISASM |
| mbcol, per frame | `(PicSizeInMbs + 192) * 64`; if `direct_8x8_inference_flag` and `w*h > 921600`: `(PicSizeInMbs + 384) * 32` (special case 1904×976 uses the first form). One base register for all frames | DISASM `viddec_h264.c:2802` |
| MB neighbour | `0xF000` fixed (DT) | EMU |
| Command queue | `0x10000` fixed (DT) | EMU |

| Stream | Y | C | Frame | Frames | mbcol total |
| --- | --- | --- | --- | --- | --- |
| 1280×720 | `0xE6000` (1280×736) | `0x78000` (1280×384) | `0x15E000` | 7 (num_ref_frames = 1) | `0x19EC00` |
| 1920×1080 | `0x1FE000` (1920×1088) | `0xFF000` (1920×544) | `0x2FD000` | 5 (num_ref_frames = 2) | `0x14DC00` |

Frame count = DPB need + extra buffers as far as avc mem allows, capped at 19 slots; the exact rule was
not reduced to a formula. How the hardware locates one frame's data inside the mbcol area (presumably
slot × per-frame size) is [GUESS] — relevant once B-frames/direct prediction are used.

### 7.2 Output frame format

`Display_Info.eMappingMode = 1`, `stride = (width+15)>>4` (in MBs) is what the plugin tells the display
engine [DISASM `viddec_h264_es_player.c:1642/1673`]. Tile mode 1 is defined in vendor source
[SRC `components/prebuilts/sysroot/usr/include/tile.h`, `hc-examples/source/dis_test.c:1200–1290`]:

```
swz(dy) = (dy & ~3) | ((dy & 1) << 1) | ((dy & 2) >> 1)        /* rows 0,2,1,3 within each 4 */
off(x, y) = (wmb * (y >> 5) + (x >> 4)) * 512 + swz(y & 31) * 16 + (x & 15)
Y  = y_buf[off(x, y)]
Cb = c_buf[off(x & ~1, y >> 1)],  Cr = c_buf[off(x & ~1, y >> 1) + 1]
```

Luma: 16×32 tiles (one MB pair), 512 bytes each, tiles in raster order. Chroma: the CbCr-interleaved
half-height plane in the same tiling. That the decoder hardware writes exactly this layout is inferred
from the display path consuming decoder buffers directly; not verified on the device.

---

## 8. First milestone: one 1280×720 IDR frame

User space supplies: SPS (level, chroma format, the three frame/field flags, direct_8x8, size in MBs),
PPS (entropy mode, default ref counts, weighted flags, constrained intra, transform 8×8, both chroma QP
offsets, scaling lists if any), slice header (first_mb, type, QP, deblocking fields, cabac_init_idc,
override/active ref counts), POC, `nal_ref_idc`, byte offset of the slice NAL, slice-header bit count,
NAL length and trailing-bit count.

Setup (once): steps of §2.2; allocate queue (uncached mapping, 256-aligned), neighbour `0xF000`,
mbcol `0x3B400` per frame, one frame `0x15E000`; `TOP+0x00 = 1`.

Queue for the picture (symbolic; values of the Baseline trace in brackets):

| # | Record | Value |
| --- | --- | --- |
| 1 | 0x2244 / 0x2248 | `0x80000003` / Y phys |
| 2 | 0x2244 / 0x2248 | `0x80000004` / C phys |
| 3 | 0x2200 | SPS word [`0x03ed4f2c`] |
| 4 | 0x2204 | PPS word [`0x00000000` CAVLC; `0x00008010` x264 Main CABAC] |
| 5 | 0x2208 | SHS1 [`0x00001220`: I, first slice, reference] |
| 6 | 0x220c | SHS2 [`0`] |
| 7 | 0x2210, 0x2214 | `0`, `0` |
| 8 | 0x2218 | `0x00800000` |
| 9 | 0x221c | QP word [`0x003e3e1e`] |
| 10 | 0x22e8 | `0x14` |
| 11 | 0x2280 | `0x00506000` |
| 12 | 0x228c | `0` |
| 13 | 0x2250, 0x2254 | mbcol phys, neighbour phys |
| 14 | 0x2244/0x2248 ×5 | slot 0: `…03` Y, `…04` C, `…00` top POC, `…01` bottom POC, `…02` ref info (0) |
| 15 | 0x224c | `0` |
| 16 | 0x2234, 0x2238, 0x223c, 0x2230 | bit offset, bit length, window end, `window_start \| 0x70000000` |
| 17 | 0x2284 | `0xF` |
| 18 | op4 be1 0x2288 `1`; op4 be0 0x2288 `0x836fff00`; op1 0x2288 `5` | |

Then `TOP+0x04 = 0`, `TOP+0xC0`, `TOP+0xC4 = 36` (4 address records + 32 for the slice; the vendor queue
is 60 = 7 frames × 4 + 32), `TOP+0xC8 = 1`; wait for IRQ; §3 completion steps;
success = `CTRL_STATE.decode_error == 0` and `MB_COUNT == 3600`. Convert the tiled output with §7.2.

Delta for P-frames (Baseline, one reference) [EMU]:

| Change | Detail |
| --- | --- |
| SHS1 | `slice_type = 0` [`0x00001020`] |
| REF_LIST_MAP | one record per ref_idx before the storage entries [`0x2240 = 0x80000000` → list0[0] in slot 0] |
| Storage | current picture in a new slot (five entries, its POC); five entries for every reference slot again |
| 0x224c | new slot |
| SHS2 | override flag and active count when the slice overrides them |
| Buffers | second frame; mbcol sized for all slots |
| PWT | only when the PPS enables weighted prediction (x264 Main/High default) |

Full ordered traces: `traces/base720_noscale.writes.csv` (pictures 0 = I, 1–2 = P).

---

## 9. Limits visible in the code

| Topic | Evidence | Tag |
| --- | --- | --- |
| Profiles | SPS parser accepts `profile_idc` 66, 77, 88, 100, 110; anything else prints "hw not support %d" and drops the SPS (for 122/144/244 an event is additionally signalled to the application) | DISASM `viddec_h264_header.c:363–372` |
| Bit depth / chroma | parsed, but registers carry only `chroma_format_idc` (2 bits) and no bit-depth field → 8-bit; 4:2:0 is the only layout the buffer-size code handles | DWARF+DISASM |
| Level | plugin is opened with (profile 110, level 41); `level_idc` is passed to the hardware | DISASM `viddec_h264_es_player.c:2223` |
| Resolution | `pic_width/height_in_mbs_minus1` 8 bits, `MBA.mb_x/mb_y` 7 bits, `pic_stride` 8 bits → ≤ 2048 per axis by register width. 1920×1088 High with B-frames, CABAC, 8×8 transform ran through the complete driver path, 5 frame buffers fit in the device's 52.4 MiB pool | DWARF+EMU |
| CABAC, 8×8, scaling lists, weighted prediction | register fields exist and are programmed | DWARF+EMU |
| Interlace | field pictures and MBAFF have register fields and driver paths | DWARF+DISASM (not traced) |
| Multiple slices | supported, one queue per picture | EMU |
| FMO/ASO | no register fields for slice groups; not supported by this interface | DWARF, GUESS |
| Slots | 19 storage slots, ref list up to 33 entries | DWARF |

Whether the silicon decodes 1080p in real time at the 396 MHz clock setting is not something the code
shows.

---

## 10. Harness and files

Directory `scratchpad/re-20261116/h264/` (`build.sh` regenerates everything):

| File | Purpose |
| --- | --- |
| `regmap.json`, `regmap.csv` | register map with bitfields (from `mk_regmap.py`) |
| `traces/*.writes.csv` | ordered writes `seq, picture, path, phys_addr, value, byte_en, reg` (path `mmioN` = CPU write, `cmdq.opN` = queue record) |
| `traces/*.trace.txt`, `*.events.json` | full event log incl. reads, DMA calls, decoded queues |
| `emu.py`, `run_h264.py`, `mk_traces.py`, `show_events.py` | Unicorn harness |
| `h264_linked.elf`, `link.ld`, `stubs.S` | both vendor objects linked at `0x80100000`, externals as stubs |
| `dwarf_dump.py`, `ann.py`, `off.py`, `xref.py`, `names.tsv` | DWARF dump, annotated disassembly, offset lookup, symbol aliases for obfuscated names |
| `decode_slice.annotated.txt` | annotated listing of the slice-programming function |
| `streams/` | ffmpeg test streams (720p Baseline 1 and 3 slices, 720p Main CABAC, 1080p High with B) |

Traces: `base720_noscale` (I+P), `base720_scale` (same with secondary scaler on), `main720_cabac`,
`base720_3slices`, `high1080` (I, P, P, P, B).

What the harness does: calls the plugin's decore entry (command 0 = init, 3 = decode) exactly as the
vendor task would, one access unit per packet as `showlogo.c` feeds them; SPS/PPS/slice parsing, DPB,
list construction and register programming are all vendor code. Modelled by the harness, not by vendor
code: libc/RTOS stubs, display queries (return zeros; `--noscale` forces "no scaled output"), the DMA
start-code scanner, and the hardware itself — on a queue start it records the queue, sets
`CMDQ_INT_STATUS`, `decode_finish`, `MB_COUNT = PicSizeInMbs`, `MBA` = last MB, and calls the vendor ISR.
`CTRL_STATE` is modelled as write-1-to-clear. No pixel is decoded.

Harness limitation worth knowing: Unicorn 2.1.4 corrupts MIPS branch state when a memory hook fires in
a delay slot; `emu.py` rewrites every such branch in the loaded image through thunks (2729 sites).

---

## 11. Not determined

| Open point | Why it matters |
| --- | --- |
| Hardware semantics of op 4 records and of `CTRL_STATE` writes | error handling, timeouts |
| `TOP+0x04`, `SYS+0x84` bit 31, `H264+0xB0/0xB4`, `0x188023xx` function registers | unknown side effects |
| Whether registers can be written directly instead of through the queue | simpler bring-up path |
| Slice-header bit count with emulation-prevention bytes inside the header | rare corrupt-decode case |
| mbcol indexing per slot; frame-count rule | B-frames, memory budget |
| Explicit weight table and scaling-list entry order (zig-zag vs raster) | Main/High streams |
| "LF" buffers (`lf_rw/rd1/rd2`, `lf_flag_buf`, `CTRL.lf_en`) and the secondary scaler fields | not used in traced paths |
| Timeout / watchdog path (`watch_en`, MB overtime) | hang recovery |
| Tiled layout as written by the decoder, real-time capability at 1080p | needs the device |
