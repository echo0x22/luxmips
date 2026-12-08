# VF320 golden userspace port

This directory contains working Linux code, not decompiler stubs. The current
application is a first usable slice of the complete-firmware port; nothing here
has been validated on the device.
The UI is a test harness; the product will use its own design. Reusable Linux
backends are documented in [NETWORK.md](NETWORK.md), [CAPTURE.md](CAPTURE.md),
[HDMI.md](HDMI.md), [VIDEO.md](VIDEO.md) and [DDC.md](DDC.md). Kernel candidates are separate from the
primary release.

## Build and test

From this directory:

```sh
./build.sh host
./build.sh sanitize
./build.sh mips
```

The build reads the canonical SDK's LVGL 8.3.1 source, limits compilation to two
jobs, and never changes the SDK. The MIPS mode uses the project's Bootlin14.3
toolchain, links statically and runs the same core/surface/application tests via
`qemu-mipsel`. Use `CROSS_COMPILE=/absolute/prefix-` to override its compiler.

The sanitizer tests include malformed/truncated images, extreme legal JPEG
coefficients, invalid JPEG categories, wide/tall photos, failure to persist
settings, repeat/release keys, symlink substitution, display offsets/channels,
and multiple interactive commands delivered in one pipe write.
Font tests cover exact glyph metrics and kerning, corrupt checksums and
CRC-consistent invalid map, bitmap and offset records.

## Host use

```sh
build/host/vf320-ui --headless --media-root /path/to/media \
  --settings /path/to/private/settings --screenshot /path/to/frame.ppm
build/host/vf320-ui --headless --media-root /path/to/media \
  --settings /path/to/private/settings --script /path/to/actions.txt
```

Actions are one per line: `up`, `down`, `left`, `right`, `enter`, `back`, `home`,
`menu`, `volume-up`, `volume-down`, `mute`, `power`, `play`, `stop`, `next`,
`previous`, `snapshot /path/to/frame.ppm`, `quit`. No shell commands are executed.
The last stdout line is JSON state with explicit capabilities. Saved picture and
audio preferences currently do not operate hardware. Video/audio/casting inputs
remain unavailable in this build.

The device launch interface is `--fb /dev/fb0 --input /dev/input/eventN`, with
explicit optional `--flip-x` / `--flip-y`. It is implemented but has not been
run on the projector. No autostart, kernel, release or device settings are
installed by the build.

## Recovered resources and settings

- `../../../analysis/golden_reverse/porting/resources.py`: image/string recovery.
- `../../../analysis/golden_reverse/porting/resources/manifest.json`: 129 images
  and 23 language tables with exact addresses, hashes and SDK pixel matches.
- `../../../analysis/golden_reverse/porting/fonts.py`: eleven original fonts,
  including bitmap, cmap, glyph metrics and kerning recovery. Pass an extracted
  `.vffont` to `--font`; `81b3f530.vffont` provides broad multilingual coverage
  at a 31-pixel line height. Missing codepoints use the built-in Latin fallback.
- `../../../analysis/golden_reverse/porting/identity/README.md`: private device
  identity recovery and six-field `VF320_SETTINGS 1` import fragment.

To use a recovered settings fragment, copy it to a new private path and select
the copy via `--settings`. The parser starts with Linux defaults and
merges only the six verified scalars. The original private bundle must remain an
unchanged recovery reference. No raw credentials are part of this directory.

## Provenance and dependencies

Input mapping is checked against golden callback `0x8001cc94`. File classification
uses canonical `hcprojector_app/channel/local_mp/file_mgr.c`; classification is
not a decoder-support claim. LVGL, LodePNG and TJpgDec retain their SDK/upstream
license headers. `tools/prepare_decoder.py` creates a clearly marked Linux-only
TJpgDec correction after checking its source hash.
