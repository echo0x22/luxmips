# Software video presentation and raw-frame inspection

`libvfvideo` converts real `vf_capture_frame` data into the checked `vf_surface`
used by the Linux framebuffer adapter. `vf320-frame` applies the same code to a
saved raw frame and writes a new PPM preview. Both build natively, with
ASan/UBSan and as static MIPS executables; tests pass under all three modes.
No video/framebuffer device was accessed by these tests.

## Renderer contract

[`include/vfvideo.h`](include/vfvideo.h) accepts progressive 8-bit YUYV, NV12,
legacy V4L2 RGB32 and BGR32. It validates dimensions, stride, complete payload,
mapping extent, destination layout and disjoint source/destination/scratch
memory before writing pixels. Input bounds are 1920x1080 and an 8 MiB payload.
The caller supplies one output-width scratch row; no full converted frame or
hidden allocation is required. The V4L2 lease stays with the caller.

Conversion uses explicit negotiated V4L2 colorspace, transfer, YCbCr encoding and
quantization. Encoding/range/transfer defaults follow V4L2 only when the
colorspace itself is known. Supported encodings are BT.601 and Rec.709, full or
limited range. Limited-range RGB is expanded too. Source alpha is ignored and
output is opaque. RGB32 memory is A,R,G,B; BGR32 is B,G,R,A, as documented by
Linux. Treating both as the same little-endian integer would swap channels.

Output retains the source's nonlinear transfer and primaries, returned in
`vf_video_result`. This is an SDR preview path, **not a calibrated or color
managed display transform**. Gamma/gamut conversion, HDR tone mapping,
deinterlacing and JPEG decoding are not implemented. Unknown colorspace,
unsupported transfer, extended-gamut encodings, interlacing and compressed inputs
return errors before changing destination pixels.

Presentation preserves aspect ratio, adds black letterboxing and uses nearest
neighbor sampling. Horizontal mapping uses quotient/remainder stepping to avoid
a division for every pixel on MIPS. Flips, byte channels, stride and offsets use
the existing checked surface writer. No target throughput has been measured.

For the HDMI bridge, call `vf_video_present` while holding a delivery, then
release with presentation `1` on success or its negative error. Release checks
generation and deadlines before allowing unmute. Tests exercise real capture
adapter operations, conversion, destination pixels, lease return and first-frame
policy together. A software copy is not physical-panel confirmation. The UI
harness is not yet wired to this path.

## Offline raw-frame tool

Example for a captured **progressive** YUYV Rec.709 limited-range frame:

```sh
build/host/vf320-frame --input frame.raw --output frame.ppm \
  --width 1280 --height 720 --stride 2560 \
  --format yuyv --colorspace 709 --encoding 709 --range limited
```

Use the actual metadata printed by `vf320-capture frame`; do not assume that
example dimensions or colorimetry apply to another capture. `--format` accepts
`yuyv`, `nv12`, `rgb32`, `bgr32`; `--colorspace` accepts `170m`, `709`, `srgb`,
`jpeg`. Encoding, range and transfer can be selected explicitly or left at their
defined colorspace defaults. `jpeg` is the colorspace name, not compressed input.
Output defaults to 1280x720; `--output-width` and `--output-height` select another
bounded preview size.

The CLI accepts only regular input files up to 8 MiB, rejects a final symlink,
detects length changes while reading, and never overwrites output. New PPM files
are mode0600. JSON reports the preview rectangle and resolved source metadata.
It does not open a capture node, display device or audio endpoint.

## Evidence

Pixel formats, matrices and defaults follow the local primary kernel's
`Documentation/userspace-api/media/v4l/pixfmt-rgb.rst`, `colorspaces-defs.rst`,
`colorspaces-details.rst` and `include/uapi/linux/videodev2.h`.

`test_video` compares integer conversion with the 601/709 equations across 2,048
range/color samples; checks NV12 padding, RGB order, range endpoints, 247
fractional-size mappings, letterbox/flip guards, aliasing and unchanged output on
failure. `test_frame.py` runs the actual CLI on exact fixtures, truncated data,
a local FIFO, symlinks and existing output. HDMI integration checks converted
pixels before acknowledging the first frame. Native, sanitizer and MIPS/QEMU
executions pass.

A generated 640x360 Rec.709 color-bar/gray-ramp fixture was rendered through the
real CLI into a 640x480 letterboxed preview and visually inspected at
`build/host/video-preview/bars-709.png`. This validates the host preview only;
physical HDMI capture, display scanout and target performance remain untested.
