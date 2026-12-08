# vdec-probe — first light of the hardware H.264 decoder from Linux (2026-11-16)

The SoC's H.264 decoder decodes from mainline Linux user space, bit-exact.

`mkqueue.py` takes one picture of an emulation trace of the vendor driver
(`scratchpad/re-20261116/h264/traces/*.writes.csv`, harness described in
`docs/linux/reverse/H264_DECODER.md` §10) and relocates its command queue into free DDR above
Linux's `mem=71M`: queue `0x05800000`, MB neighbour `0x05810000`, mbcol `0x05820000`, bitstream
`0x05A00000 + k MiB`, frames `0x06000000 + n * 0x15E000`. `vdec-try` (static, run as root) loads
the queues and bitstreams through `/dev/mem`, starts each queue (`TOP+0xC0/0xC4/0xC8`), polls
`TOP+0xCC` and acknowledges as the vendor ISR does. No interrupt is used: the decoder's line is
disabled in the interrupt controller under Linux (`0x18800038` = 0; `0x18800028` is polarity,
not a mask). No clock or reset had to be touched: the loader leaves the decoder clocked.

Result on the new unit (CPU 1188 MHz), stream `t720_base.264` (x264 Constrained Baseline 1280x720):

| Picture | Type | Hardware time | vs ffmpeg |
|---|---|---|---|
| 0 | IDR | 3.26 ms | Y, Cb, Cr 100 % identical |
| 1 | P | 3.43 ms | 100 % identical |
| 2 | P | 3.42 ms | 100 % identical |

So the decoder alone would do ~290 frames/s of 720p on this content, and the output is exactly
the tile-mode-1 format the video plane displays (zero copy). Not done yet: a parser that fills the
queue for any stream (today the values come from the emulated vendor parser), the vendor's
vertically flipped scaler copy (the panel is mounted upside down; the loader shows that copy:
`0x18802400 +0x30/+0x34`), CABAC/High/B-frames on hardware, interrupt-driven operation.
