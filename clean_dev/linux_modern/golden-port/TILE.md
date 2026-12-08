# Tiled video planes and direct rendering

`src/tile.c`, included in `libvfvideo`, implements both public tile layouts
found in the true golden:32x16 bytes and16x32 bytes, with rows1/2 swapped within
every group of four in the latter. `vf_tile_plan_make()` bounds an8-bit plane
to1920 bytes by1080 rows and computes padded dimensions/extent. The checked
`vf_tile_read_line()` revalidates that public plan, rejects short/overlapping
buffers transactionally and copies only the requested horizontal span.
`vf_tile_sample_offset()` is the no-memory-access helper for a renderer that
has already validated the plan and coordinates.

`vf_video_present_tiled422()` accepts explicit progressive8-bit Y plus
interleaved Cb/Cr planes. Both use the declared layout, with one chroma pair per
two horizontal pixels and every vertical row. It reads those planes directly,
shares the existing601/709/range/aspect/surface renderer, and needs only one
output-width RGB scratch row. It adds no full RGB frame allocation. The caller
continues to own capture and display leases; output success is a memory-copy
result, not physical scanout.

Layout selection is a producer contract. These APIs do not claim that every
VIN, decoder or JPEG input uses the same layout, do not invent a V4L2 fourcc,
and do not derive pixel format or colorimetry from capacity alone. Interlacing,
odd-width422, HDR/unsupported colorimetry and insufficient backing are rejected
before destination writes.

The generic reader passes native, ASan/UBSan and static MIPS/QEMU tests across
tile boundaries, full rows, subspans and malformed extents. Forty direct-render
combinations agree byte-for-byte with the linear YUYV path across both layouts,
both matrices/ranges and scaled/letterboxed sizes. The existing capture bridge
and linear CLI checks still pass after sharing the renderer. Exact original
instruction comparison and the new offline tiled CLI forms are pending the
shared build slot; no physical frame was captured or displayed.

The golden functions are `tile_obj`0x8019b5dc and
`tile_extract_line`0x8019b610, with descriptors at0x81d4a668/0x81d4a66c.
`sdk-all-video-map.json` records their unique relocation-normalized SDK matches.
The SDK `tile.h` gives the same addressing equations. Its HDMI test consumer
`get_yuv()` explicitly consumes32x16 YUV422 from `HDMI_RX_VIDEO_TO_DE`.
The evidence script executes the actual golden extractor and memcpy, without
OS success stubs or device access:

```sh
cmake --build build/host --target vftile_trace --parallel 1
python3 ../../../analysis/golden_reverse/porting/hdmi/trace_tile.py
```
