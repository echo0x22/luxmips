# HC16xx framebuffer coefficient generators

The replacement supplies the two helpers used by the Linux framebuffer driver for graphics-layer scaling and colour conversion. Both files are new GPL-2.0-only source. The driver’s four-tap horizontal and three-tap vertical filters retain unity gain at every phase. In nine software-rendered image comparisons the largest change was two levels in an eight-bit colour component.

## Provenance

| Kernel file under `drivers/video/fbdev/hc16xx-fb/` | Origin |
|---|---|
| `hc16xx_fb_filter.h` | Newly written declarations for the existing two-function calling interface. Uses the kernel integer types and the framebuffer UAPI enhancement type. |
| `hc16xx_fb_filter.c` | Newly written integer implementation of a normalized, Lanczos-windowed sinc filter and two standard limited-range colour matrices. It calls the upstream Linux fixed-point sine helper. |

**This implementation is RE/spec-derived.** The same author inspected the driver caller, the original header and parts of the original source, consulted the project’s GMA display specification, and measured the existing Linux module object. This work has no separate clean-room authorship claim. The replacement contains independently written code. The sine table comes through the existing Linux `<linux/fixp-arith.h>` header, which carries its own GPL-2.0-or-later notice. The CSC integers are observable interface values and agree with limited-range BT.601 and BT.709 RGB-to-YCbCr weights rounded to Q9.

The two originals in the HiChip Linux driver tree for `hclinux-2024.02.y.2` have no file-level licence statement. The inspected HCRTOS and SF2000 copies likewise lacked a grant for these files. UniFrog’s SDK notice limits its MIT grant to UniFrog contributions. No licensed drop-in was established from those copies. No vendor filter source, lookup table or test object is included in these two files.

## Observable behaviour

- `generate_scale_coef` accepts nonzero input and output sample counts. It writes `taps × phases` signed Q8 weights in tap-major order, followed by one zero short. The framebuffer caller uses 16 phases, requests four horizontal or three vertical taps, and reverses tap order when packing the display descriptor. It uses the same coefficient calculation for enlargement, reduction, or an unchanged axis in a mixed-axis scale.
- The cutoff relative to the input Nyquist frequency is `min(1, output/input) × 0.9`. The helper’s optional `duplicate` flag changes 0.9 to 1.0. Both driver call sites pass false. For tap index `t`, phase `p`, tap count `T` and phase count `P`, the ideal weight at `x = t + p/P − T/2` is proportional to `sinc(cutoff × x) × sinc(2x/T)`, with `sinc(x) = sin(πx)/(πx)`. Integer quantization and correction of the largest weight give each phase a sum of 256.
- The helper supports at least two taps and one phase, with a maximum of 64 weights. It returns 0 on success and −1 for an invalid buffer, zero sample count or unsupported geometry. The caller normally canonicalizes equal dimensions to 1:1. Its scale increment is a separate unsigned 4.12 field. Helper arithmetic covers a wider range than that hardware field.
- `generate_enhance_coef` emits 13 integers. Mode 0 selects BT.601. Mode 1 and the port’s fallback select BT.709. The first twelve words are three rows of three Q9 weights and a zero offset. Word 12 encodes sharpness as a signed four-bit adjustment, −5 through +5, with input 5 neutral. The active Linux module uses fixed matrices across brightness, contrast, saturation and hue settings. The replacement preserves that behaviour.

## Numerical and visual tests

The reference was the configured Linux framebuffer filter object, SHA-256 `e8e2cc0794a42e3a55b5d45a1cfd8f9b36754483dfd55750ac6e0e33a4a9f2c8`. Recompiling the reference produced an identical object. The replacement and existing framebuffer caller compiled with the configured MIPS32r2 little-endian O32 soft-float kernel flags and GCC 14.3.0, then linked into a framebuffer module with the configured kernel’s module linker script and existing module metadata. The combined driver object has the same unresolved symbol set as the reference. Both filter objects ran as MIPS instructions under Unicorn. A double-precision sinc model provided an independent numerical comparison.

| Test population | Result |
|---|---|
| 5,144 tables from screen dimensions between 120 and 4096, including both tap counts and cutoff settings | 255,336 of 288,064 weights matched the reference exactly. Maximum difference was 5 Q8 units with the driver setting and 6 across both settings. |
| 1,020 tables from small integer ratios | Maximum difference was 2 Q8 units. |
| 1,444 tables from 16-bit boundaries and seeded random pairs, plus 20 full-width helper cases | The replacement stayed within 1.44 Q8 units of the floating-point design. Compatibility with the old object at large argument values is limited as described below. |
| All three primary populations and the full-width cases | Every replacement phase summed to 256. The returned endpoint was zero and buffer guards survived. |
| 648 additional shape checks | Covered every accepted tap/phase geometry for three ratio/flag cases. |
| 192 colour-control cases | All 13 output words matched the Linux reference in every case. |

The image test expanded a synthetic RGB565 input with text, gradients, single-pixel lines, hard edges and checkerboards. It applied the returned coefficients in descriptor tap order, with truncated 4.12 position increments, a half-phase vertical alignment, clamped image borders, and eight-bit rounding after each pass. The table gives maximum absolute difference across all output pixels and channels. This renderer models the FIR arithmetic. Panel sampling, edge enhancement and physical scanout still require hardware validation.

| Source → output | Maximum difference, levels out of 255 |
|---|---:|
| 320×180 → 1280×720 | 0 |
| 432×200 → 1280×720 | 2 |
| 688×256 → 1280×720 | 1 |
| 1280×720 → 960×540 | 1 |
| 1920×1080 → 1280×720 | 0 |
| 256×144 → 256×144, forcing the filter for comparison | 0 |
| 191×137 → 149×193 | 0 |
| 223×127 → 59×33 | 1 |
| 1920×1080 → 128×72 | 1 |

**Large ratio arguments can change the picture.** For 4→3 and 65532→49149 the replacement returns identical tables. The reference changes with the encoding of that same ratio. On the larger pair its raw coefficients differed from the replacement by up to 241 Q8 units horizontally and 308 vertically with the ordinary driver setting. Across the 16-bit stress set the largest raw difference with that setting was 9,894. These are differences before descriptor field masking. The two-level image result applies to the nine listed modes.

Useful independent checks are the packed horizontal phase-zero weights `[16, 224, 16, 0]` for 320→1280 (also observed in a previously captured framebuffer descriptor), phase sums of 256 for both axes, and the neutral BT.709 block `[93, 314, 32, 0, -52, -173, 225, 0, 225, -204, -21, 0, 0]`. The tab-separated manifest names both kernel destinations and their source filenames relative to this replacement directory.
