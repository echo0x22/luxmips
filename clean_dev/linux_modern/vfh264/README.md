## Hardware result (2026-11-16 night, new unit, CPU 1188 MHz)

`vfh264-test` on the projector, all 27 streams of `scratchpad/re-20261116/vfh264/streams/ORDER.txt`,
output MD5s compared with ffmpeg's framemd5 (`scratchpad/re-20261116/vfh264/device-run/`):
**26 of 27 streams bit-exact, every frame** — Baseline/Main/High, CAVLC/CABAC, 1-8 slices,
up to 4 refs with list modification, explicit and implicit weights, 8x8 transform, default and
custom scaling matrices, B frames (spatial and temporal direct), B pyramids with MMCO, open GOP,
MBAFF and frame_mbs_only=0, 854x480 cropping, 1920x1080. Hardware time per picture: 720p
3.7-5.4 ms average, 1080p 9.1-9.9 ms average (about 100 frames/s of 1080p).
The one failure is s21 (352x288, 16 reference frames, 19 frame buffers): decode error at
picture 24 (P, MB 10,3), the corner where the buffer accounting already differed from the
vendor's in the emulation. Engine was stopped cleanly by the reset pulse.
2026-11-23: picture 24 (and 25) of s21 are the only slices of the corpus with an emulation-prevention
byte inside the slice header (`pred_weight_table` of 14 references: `... 4c 00 00 03 00 93 ...`), and
that build programmed `VLD_BIT_OFFSET` 8 bits short there (CABAC: one byte early). Fixed (vendor
behaviour 11, `test_epb.py`); very likely the cause of this failure, not yet re-run on the hardware.

# vfh264 — our own command-queue generator for the HC16xx / D3100 H.264 decoder (2026-11-16)

Replaces the software side of the vendor driver (`libviddrv_h264dec.a`): parses Annex-B access
units, computes POC, runs the DPB and the decoder's frame-buffer slots, builds the reference lists
and emits, per picture, the command queue the hardware executes (all slices of one picture, 8-byte
records `{value, op<<20 | reg16<<4 | byte_en}`). The hardware does entropy decoding, reconstruction
and deblocking. Register map, queue format and bitstream hand-over: `docs/linux/reverse/H264_DECODER.md`.
The first-light queues (`../vdec-probe/`) came from the vendor code running in an emulator; vfh264
produces them itself.

Status: **the queues are identical to the vendor driver's for 917 of 917 compared pictures in 31
emulation traces** (Baseline/Main/High, CAVLC/CABAC, 1–8 slices, 1–16 references, B frames with
spatial and temporal direct, B pyramids with MMCO, explicit weights, scaling matrices, MBAFF, 480p,
720p, 1080p). Nothing has run on the hardware yet: `vfh264-test` is ready for that.

## Files

| File | Purpose |
| --- | --- |
| `vfh264.h`, `vfh264.c` | the library: C99, libc only (`memset/memcpy/memmove`), no allocation |
| `vfh264-test.c` | device tool: decode a file on the hardware via `/dev/mem`, print frame MD5s |
| `Makefile` | `build/vfh264-test` (static mipsel), `build/libvfh264.so` + `build/vfh264-test-host` (host) |
| `test_traces.py` | queue comparison against the vendor traces (ctypes on `libvfh264.so`) |
| `test_output.py` | output order vs ffprobe, and untile + crop + MD5 vs the ffmpeg reference |
| `mk_epb_streams.py` | writes two small streams with emulation-prevention bytes inside slice headers (pure Python, bit-exact on every machine) |
| `test_epb.py` | those streams: queues and bitstream registers vs the vendor's (recorded values), vs a model, and decoded through a hardware model |

Outside this directory (scratch, not part of the build):
`scratchpad/re-20261116/vfh264/streams/` (test streams, `.framemd5` references, `ORDER.txt`),
`.../vfh264/tools/mkstreams.sh` (regenerates the streams with x264/ffmpeg),
`.../vfh264/harness/` (copy of the emulation harness: `mk_traces2.py` adds a display model and a
16-packet ring so long streams run; `mk_all_traces.sh`; `fbtrace.py`/`dpbtrace.py` log the vendor's
DPB and frame-buffer calls; traces in `harness/traces/`).

## Build and test

```sh
cd clean_dev/linux_modern/vfh264
/usr/bin/make            # build/vfh264-test (mipsel, static, stripped) + host builds
/usr/bin/make test       # test_traces.py + test_output.py + test_epb.py (needs python3, ffmpeg, ffprobe)
```

`test_epb.py` generates its streams itself (`mk_epb_streams.py`). Its vendor values (per picture a hash
of the queue, per slice `VLD_BIT_OFFSET`/`VLD_BIT_LENGTH`) were recorded with the vendor driver in the
emulation harness; after changing the generator, record them again as its docstring says.

`test_traces.py` prints per trace `N/M identical` and the record types (`I P B`, lower case = non
reference); with `-v` the first differing records (vendor vs ours) of each bad picture.
Traces default to `scratchpad/re-20261116/h264/traces/*` (the original five) and
`scratchpad/re-20261116/vfh264/harness/traces/s*`. To regenerate traces after changing streams:
`scratchpad/re-20261116/vfh264/harness/mk_all_traces.sh` (needs `../../h264/h264_linked.elf`).

## Device tool

```sh
vfh264-test [-x ADDR=VAL[,ADDR=VAL...]] [-y OUT.yuv] [-t MS] FILE.264 [N] > FILE.out 2> FILE.log
```

- Decodes the first `N` pictures (default all). stdout: frame MD5s in output order, same format as
  `ffmpeg -i FILE.264 -f framemd5 -pix_fmt yuv420p -` (only the `#software` header line differs).
  stderr: per picture in decoding order: type, IDR, slot, POC, slices, records, hardware time,
  `CTRL_STATE` before/after the acknowledge, `MB_COUNT`/expected; summary at the end.
- Memory: AU copied to `0x05800000` (2 MiB, 256-byte aligned, 512 zero bytes after it); vfh264
  working area `0x05A00000..0x08000000` (queue, MB neighbour, mbcol, frames). Needs root.
- Kick/poll/acknowledge exactly as `vdec-try.c` (`TOP+0x00=1`, `+0x04=0`, `+0xC0/C4/C8`, poll
  `+0xCC` bit 0, then `+0xC0=0`, `H264+0x88=7`, `+0xCC=1`); the interrupt controller is never touched.
- Error = timeout (default 500 ms) or `CTRL_STATE` bit 1 (before or after the acknowledge) or
  `2*MB_COUNT < PicSizeInMbs` (the vendor's test): prints the state, does the reset pulse of
  `vdec-try.c` (`SYS+0x80` byte 2, 50 µs, 0; `TOP+0x00=1`) and exits 2. Exit 1: file/parse errors.
- `-x`: sets `CTRL.scale_en` in every slice and writes these registers before every queue start
  (secondary scaler). vfh264 does not interpret them. With the values measured in H264_DECODER.md
  ("Secondary scaler copy") a flipped 720p copy into the unused top of the working area would be
  `-x 0x18802430=0x07800000,0x18802434=0x078E6000,0x18802400=0x500,0x18802404=0x18000000`
  (free for ≤ 720p streams: frames end below `0x07400000`). The MD5s stay those of the decoder
  frames, not of the copy. `-y` writes the cropped yuv420p frames.

Example (on the device, stream directory copied next to the tool):

```sh
./vfh264-test s00_firstlight_t720_base.264 > s00.out 2> s00.log; echo "exit $?"
# laptop:
diff <(grep -v '^#' s00_firstlight_t720_base.framemd5) <(grep -v '^#' s00.out)
```

With `N` the output holds the first `N` pictures in decoding order, output in POC order; for streams
with B frames that is not a prefix of the reference unless `N` ends a mini-GOP.

## API (vfh264.h)

```c
struct vfh264_config cfg = { .work_phys = 0x05A00000, .work_size = 0x02600000,
                             .queue_virt = mapping_of_work_phys };     /* queue written there */
vfh264_init(&dec, &cfg);                  /* struct vfh264 dec: caller-owned (about 110 KiB) */
for each access unit (vfh264_split_au() splits a byte stream like the vendor harness):
    copy the AU to physical address au_phys (anywhere; the window is 256-byte granular)
    vfh264_decode_au(&dec, au, len, au_phys, &pic);    /* VFH264_ERR_NOPIC: SPS/PPS/SEI only */
    do pic.direct[0..n_direct) writes (scaler hook), TOP+0xC0 = (pic.queue_phys & 0x0fffff00) |
    0x10000000, TOP+0xC4 = pic.records, TOP+0xC8 = 1, wait, acknowledge
    vfh264_picture_done(&dec, error);     /* optional: the next decode_au does it */
    while (vfh264_get_output(&dec, &frame)) { show / hash frame; vfh264_release(&dec, frame.slot); }
vfh264_flush(&dec);                       /* end of stream: remaining frames to the output queue */
```

- `struct vfh264_picture`: queue address/record count, slot and Y/C addresses being written, type,
  POC, slices, `mbs` (expected `MB_COUNT`), coded size, direct writes.
- `struct vfh264_frame`: slot, Y and C physical addresses, coded size, `stride_mbs`, crop window,
  POC, decode index, type. A frame stays reserved until `vfh264_release()`; frames waiting in the
  output queue are reserved too. Too many held frames → `VFH264_ERR_NOSLOT`.
- Scaler option: `cfg.scale_en = 1` sets `CTRL.scale_en` (`0x100`) in every slice and calls
  `cfg.hook(arg, pic, writes, max)` once per picture; the writes it returns end up in
  `pic.direct[]` for the caller to perform before the start. No semantics are attached.
- Errors: `vfh264_strerror()`. `VFH264_ERR_UNSUPPORTED` for field pictures, FMO, SP/SI, 4:2:2/4:4:4,
  bit depth > 8, width or height > 2048.

### Working area and frame format

`work_phys` (4 KiB aligned): queue `0x10000` | MB neighbour `0xF000` | mbcol `n × per-frame` (4 KiB
aligned) | `n` frames (each `Y + C`, 4 KiB aligned base). Per frame (`wmb = width/16`,
`hb2 = ceil(height_mbs/2)`): Y `wmb·512·hb2`, C (interleaved CbCr) `wmb·512·ceil(hb2/2)`, C directly
after Y. mbcol per frame `(MBs + 192)·64`, or `(MBs + 384)·32` with `direct_8x8_inference` and more
than 1280×720 pixels (1904×976 excepted). Frame count `n` follows the vendor (below), reduced if
the area is too small (≥ DPB + 2), at most 19. 1080p needs about 24 MiB, 720p 12–17 MiB.

Frames are in tile mode 1 (H264_DECODER.md §7.2): 16×32 tiles of 512 bytes in raster order,
rows 0,2,1,3 swapped in each group of four; C is the same tiling of the half-height CbCr plane.
`vfh264-test.c: untile()` converts.

## What is supported

| Feature | State |
| --- | --- |
| Profiles 66/77/100 (88/110 without data partitioning, SP/SI, >8 bit), 4:2:0, CAVLC/CABAC, any number of slices | traced (4:0:0 accepted, untested) |
| SPS/PPS incl. VUI bitstream restriction, scaling matrices (SPS and PPS, fall-back rules A/B), PPS extension | PPS lists traced, SPS lists untested |
| POC types 0, 2 / type 1 | traced / untested |
| P/B reference lists, modification (short-term), B list swap rule, `num_ref_idx_active` override | traced |
| Weighted prediction: explicit P tables, implicit bi-prediction | traced |
| Explicit weighted bi-prediction (`weighted_bipred_idc` 1) | from disassembly, untested |
| Sliding window, MMCO 1 | traced |
| MMCO 2–6, `long_term_reference_flag`, long-term references in lists | spec/JM, untested (x264 cannot make them) |
| `frame_mbs_only_flag = 0` frame pictures, MBAFF | traced |
| Field pictures (PAFF) | rejected |
| frame_num gaps | non-existing frames without buffer (spec); a list entry pointing to one → `VFH264_ERR_NOREF` |
| 1–16 references, up to 19 frame buffers (slot remap) | traced (19 buffers: first 20 pictures) |

## Vendor behaviour that differs from the spec (vfh264 mirrors it)

All found by disassembly and confirmed by the traces; tags in the source: `[V]`.

1. **DPB size** = min(level limit, `max_dec_frame_buffering` if VUI restriction else
   `max_num_ref_frames`) (`lYddNH…`). The spec does not use `num_ref_frames`.
2. **Frame buffers** = DPB size + `avc-extra-fb-num` (3) + 6 (≤ 414 720 px) / + 3 (≤ 921 600 px) /
   + 0 (larger; the vendor adds 1 more under a display-rate condition, not modelled), at most 19
   (`WWrBv…`). The slot table of all buffers is written at the head of the first queue only.
3. **Frame buffer choice**: lowest free index. With 19 buffers the vendor maps buffers onto
   hardware slots 0..17: a mapping is kept while the frame is a reference or in a list, the
   current picture takes the first free slot, slot 18 is only written in the initial table.
4. **Output / removal is not C.4.5.3** (`mRTtPWR…`, `MSLAg…`, `laWlv…`, `bgcHg…`): after storing,
   if the DPB holds more frames than its size, output the smallest POC and free one unused frame
   until it fits; then output frames while the "next expected POC" (last output POC + step, step
   1 or 2 estimated from the DPB POCs) is waiting. The DPB is never bumped to make room (it may hold
   up to 19 frame stores), non-reference pictures are never output directly, and before every new
   picture all output, unreferenced frames are freed. `no_output_of_prior_pics_flag` is ignored
   (prior pictures are output). One input of this rule is an uninitialised stack slot in the
   vendor; in the traces it holds the last output POC, which is what vfh264 uses. Deviation: vfh264
   refuses the "next expected POC" output while a smaller POC still waits (would be out of order;
   never happens in the traces).
5. **Storage slot entries per slice**: the current picture, then only the frames the slice's lists
   reference (ascending buffer index); other references are not programmed. With 19 buffers: all
   references.
6. **Stale register fields** (values survive slices and pictures):
   `REF_LIST_MAP` words keep the list-1 (and list-0) fields of earlier slices when this slice's list
   is shorter, e.g. P slices carry the last B slice's list-1 slots; `SHS1.direct_spatial_mv_pred_flag`
   is the last B slice's; `SHS2` override bit is the last P/B slice's (I slices carry it); `SHS_PWT1`
   holds the denominators of the last parsed `pred_weight_table`.
7. **SHS2 counts**: with the (possibly stale) override bit set: `num_ref_idx_l0_active−1` (PPS default
   unless overridden) and `l1` only for B slices with override, else 0; with it clear: both PPS defaults.
8. **Reference lists**: JM (`init_lists`, `listXsize = num_ref_idx_active` afterwards), so
   `REF_LIST_MAP` has max(active l0, active l1) entries; B list-0 split uses `POC >= current`.
9. **Weights**: table entries `exist<<31 | waddr<<16 | offset<<8 | weight` (8-bit fields, values
   clamped to ±128), waddr list-0 luma `i`, chroma `32+2i(+1)`, list-1 luma `96+i`, chroma
   `128+2i(+1)`; written luma first (entries 0,3,6,…), then chroma. Implicit bi-prediction and
   slices without a table: a single `0`.
10. **Scaling matrices**: 8 lists always (6×4×4 as 8 writes, 2×8×8 as 32 writes), raster order
    (de-zigzagged), two entries per write; no matrices at all → one flat write `0x00800000`.
11. **Bitstream**: window = whole access unit (start rounded down, end rounded up to 256, +256 if
    fewer than 8 spare bytes); `VLD_BIT_OFFSET = (start code − window + 4)·8 + header bits` where the
    header bits are counted in the **escaped** bytes: the vendor parses the header on the NAL as it is
    and its reader adds 8 bits for every emulation-prevention byte (EPB) it skips, i.e. every EPB in
    front of the byte that holds the last header bit (`viddec_h264_vlc.c` GetBits/GetVLCSymbol;
    vfh264: RBSP count + `raw_bits()`; vendor driver in the emulation and `test_epb.py`). An EPB right
    behind that byte cannot occur (it needs 9 zero bits at the end of the header, which ends with a
    ue/se code of at most 6 trailing zeros). Real streams: x264 with 16 references and weighted P
    prediction (`--preset veryslow`) has such EPBs in many P-slice headers (`pred_weight_table`). CAVLC
    length subtracts trailing zero bytes, alignment zeros and the stop bit; CABAC offset is rounded
    up to a byte and the length runs to the end of the NAL (stop bit, alignment and trailing zero
    bytes included). A NAL ends at the next `00 00 01` (the zero of a 4-byte start code stays in the
    previous NAL). EPB removal drops a `03` after exactly two zeros.
12. **MBAFF**: `first_mb_y` in MB rows (pair row × 2); ref info `frm_struct = 2` for MBAFF frames.
13. Redundant slices are skipped; the sliding window uses a per-DPB reference count the vendor
    decrements when its DPB size is smaller than `max_num_ref_frames`.

## Still unknown / untested

- Everything on the hardware except first light: multi-slice, CABAC, B frames, MBAFF, 1080p timing,
  what `MB_COUNT` reports for multi-slice and MBAFF pictures (the tool only warns when it differs),
  `CTRL_STATE` write semantics (bit 1 is checked before and after the acknowledge).
- Long-term references, MMCO 2–6, POC type 1, explicit B weights, SPS scaling lists: implemented,
  no stream in the corpus (x264 cannot produce them).
- Slice headers with emulation-prevention bytes on the hardware: vfh264 now programs the vendor's raw
  counts (emulation) and the hardware model of `test_epb.py` decodes them; s21 (pictures 24, 25) and
  the `test_epb.py` streams have not been run on the device with this build.
- The vendor's "+1 frame buffer" condition above 1280×720 and its exact free-buffer accounting
  when all 19 buffers are in use (trace `s21_highcif_ref16`: vfh264 runs out one picture before the
  vendor does; both stall in that harness setup; on the device the tool releases every frame right
  after hashing it, so this does not arise there; the device run stopped at picture 24, the EPB case
  above).
- Field pictures; the vendor supports them (field lists, `frm_struct = 1`), vfh264 rejects them.
- Secondary scaler semantics (deliberately not interpreted).

## Test corpus (scratchpad/re-20261116/vfh264/streams, order: ORDER.txt)

| Stream | Frames | Adds | Queues |
| --- | --- | --- | --- |
| s00_firstlight_t720_base | 4 | the first-light stream | identical |
| s01_base720_1slice | 40 | Baseline CAVLC 720p, 1 ref, 2 IDRs, buffer reuse | identical |
| s02_base720_3slices | 40 | 3 slices | identical |
| s03_base720_ref4 | 40 | 4 refs | identical |
| s04_main720_cabac | 40 | Main CABAC, weighted P | identical |
| s05_main720_cabac_4sl | 40 | CABAC, 4 slices | identical |
| s24_main720_cintra | 30 | constrained intra | identical |
| s16_main720_deblock | 30 | deblocking offsets, chroma QP offset | identical |
| s06_main720_ref3_wp | 40 | 3 refs, list modification, weights | identical |
| s07_high720_8x8 | 40 | 8×8 transform | identical |
| s08_high720_cqm_jvt | 40 | default scaling matrices | identical |
| s08b_high720_cqm_custom | 20 | custom scaling matrices | identical |
| s17_main720_nodeblock | 30 | deblocking off, B | identical |
| s09_main720_b_spatial | 40 | B, spatial direct | identical |
| s10_main720_b_temporal | 40 | B, temporal direct | identical |
| s15_main480_crop | 40 | 854×480, cropping | identical |
| s23_main720_fade_wp | 40 | real explicit weights | identical |
| s11_high720_bpyr | 50 | B pyramid, MMCO 1 | identical |
| s12_high720_bpyr_strict | 50 | strict pyramid | identical |
| s20_high720_opengop | 50 | open GOP | identical |
| s19_high720_fakeint | 30 | `frame_mbs_only_flag = 0` | identical |
| s18_high720_mbaff | 30 | MBAFF | identical |
| s25_high720_mbaff_3sl | 20 | MBAFF, 3 slices | identical |
| s13_high1080 | 30 | 1080p High, B | identical |
| s14_high1080_bpyr | 40 | 1080p pyramid, 2 slices | identical |
| s22_high1080_8slices | 20 | 1080p, 8 slices | identical |
| s21_highcif_ref16 | 60 | 16 refs, 19 buffers | first 20 identical |

Plus the original traces `base720_noscale`, `base720_scale` (scaler on), `main720_cabac`,
`base720_3slices`, `high1080` and `s01_base720_1slice_scale`: all identical. `test_output.py` passes
for all 27 streams (output order = ffprobe order; untile + MD5 of ffmpeg's own frames, re-tiled,
match the references).

Crafted, `mk_epb_streams.py` (176×144, made at test time; `test_epb.py`):

| Stream | Pictures | Slices with EPBs in the header | Queues |
| --- | --- | --- | --- |
| epb_cavlc | 11 (I/IDR, P, non-reference P, 2 slices) | 9 of 12: one, two, three EPBs; EPB in front of the last header byte with the header ending on the byte boundary and one bit before it | 10 of 10 vendor pictures identical |
| epb_cabac | 10 (same, CABAC, `cabac_init_idc` 0 and 1) | 8 of 11: the same cases (the CABAC P header cannot end one bit before the boundary with that EPB) | 9 of 9 identical |
