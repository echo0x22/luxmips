# HiChip header provenance and VF320 ABI

The 57 paths formerly grouped as unmarked have two different dispositions. The port supplies **56 source-informed ABI transcriptions** and retains **one licensed original**, `codec_id.h`. All 57 keep their SDK filenames. The 48 paths outside the framebuffer build closure keep their declarations for external source consumers. The manifest covers headers. Device drivers and RTOS libraries that implement SDK-only APIs have their own release scope.

## Sources and method

The reference is the HiChip SDK tag `tag-hclinux-2024.02.y.2`. Its `linux-drivers` commit `dd572deeed8cd813da6ad06aaabb4641bccba451` records a gitlink at `include/uapi/hcuapi` to the separate HiChip `hcuapi` repository at `8013c93f224ee5a947d75aec0e96ccb10ddb302a`. Every reference SHA-256 in the manifest matches both that git object’s contents and the port’s original-file baseline. The tagged header repository has no blanket licence file. The SDK’s Linux extension copies a driver tree into Linux during the build. That recipe supplies no licence statement for these headers.

- **Licensed original.** The first comment in the tagged `codec_id.h` identifies FFmpeg and grants LGPL version 2.1 or later. The manifest retains that exact tagged file, including its licence, names, numeric ranges and vendor naming. Its source digest is deliberately identical. The public kernel carries the licence text at `LICENSES/preferred/LGPL-2.1`. FFmpeg’s own header corroborates the upstream notice. [FFmpeg upstream header](https://github.com/FFmpeg/FFmpeg/blob/n4.4/libavcodec/codec_id.h)
- **ABI transcription.** The author inspected the tagged headers. A C declaration parser supplied public identifiers, field order and types, array dimensions, bit widths, and prototype signatures. Enum values were resolved to integers, conditional values retained, and declarations rendered from the parsed types. The transcription retains ABI-significant packing, alignment, architecture-sized fields, numeric constants, aliases, build conditions, include dependencies and ioctl direction/type/number/size. Small source macros for fixed-point conversion, pixel selection, standby slots and SPI message sizing were expressed from their behavior. SDK commentary and inactive examples were excluded. This is source-informed work with a public comparison against the reference. It does not qualify as independent clean-room development.
- The new headers use `GPL-2.0-only WITH Linux-syscall-note` for the port’s own expression. The original FFmpeg notice governs `codec_id.h`. The four separately licensed headers `input-event-codes.h`, `input.h`, `kumsgq.h` and `rc-proto.h` are outside this manifest. Both `input.h` and `kumsgq.h` reference `iocbase.h`. [Linux kernel licensing rules](https://docs.kernel.org/process/license-rules.html)

## Manifest and integration

`manifest.tsv` has one tab-separated line per header and no heading row.

| Column | Meaning |
|---|---|
| 1 | Destination relative to the public kernel root |
| 2 | Source relative to this directory |
| 3 | Provenance method |
| 4 | Release use, with multiple uses separated by a semicolon |
| 5 | SDK interface retained |
| 6 | SHA-256 of the original SDK file |

Every row has a source file. Copy the mappings into the existing driver directory alongside its four separately licensed neighbours. The existing include paths suffice for every consumer. The Linux port places these files below `drivers/video/fbdev/hc16xx-fb/hcuapi/`. The top-level `headers_install` rules export the generic and architecture UAPI include trees. Consumers of this driver-local header collection supply its parent as an include directory. The original HiChip SDK places the same names under its own `include/uapi/`.

## Dependency closure and runtime scope

| Release consumer | Observed dependency |
|---|---|
| Kernel `hcfb.c` | Direct includes of `fb.h`, `amprpc.h`, `dis.h`, `mmz.h`. The compiler also reads `iocbase.h`, `notifier.h`, `pixfmt.h`, `tvtype.h`, `vidmp.h`. |
| Kernel framebuffer coefficient filter | Direct include of `fb.h`, which includes `iocbase.h`. |
| Exported driver and module sources | A source search over the rest of the kernel, the audio, golden-port, HDMI RX, VDEC/SCPU and runtime source directories, and the RTL8733BU port found no further includes of this header family. The Linux HDMI RX port uses its own presentation ioctls, and the audio port exposes ALSA and its own HDMI PCM endpoint. |
| Userspace repro generator | `artifacts/linux-mainline-drm1/repro/gen_hwcheck.py` emits a C translation unit that includes `hcuapi/fb.h` and uses framebuffer scaling, color and enhancement types. |
| Exported LuxMIPS programs | `luxanti/la_fb.cpp`, `luxcast/luxcast-rx.c`, `luxcast/lxscreen.c`, `luxcube/lc_window.c`, `luxdoom/doomgeneric_vf320.c`, `luxmenu/disp_dev.c`, `luxplay/video_soft.h`, `luxretro/luxretro.c`, `luxspd/ls_display.c`, and `luxterm/disp_dev.c` declare their own scale payload and commands. All ten use the same two wire encodings, including the MIPS encoding of a size-zero cache request. |
| Port tests | `test_fb_user_input.py` substitutes request numbers to exercise dispatch and copying. Its numbers are local to that harness. |

The VF320 fbdev switch implements scale set/status, enhancement get/set, mmap cache mode, and top-left position. The header also defines `HCFBIOSET_ENHANCE_COEF`, which falls through the default branch of the reviewed switch. The driver has local MMZ/AVP fallbacks for static framebuffer allocation and second-core notification. Preserving those declarations supplies no allocator, companion firmware, or vblank notification service.

`sdk-only` labels external SDK declarations outside the identified release consumers. The manifest names each one, including the vendor media codecs and sinks, HDMI/CEC, SPI, pin maps, storage, watchdog, security peripherals and RTOS GPIO/I²C/PWM APIs. In particular, the vendor SPI transfer uses 32-bit buffer addresses and a private request family. Standard Linux spidev has a different ABI. The I²C master and PWM headers forward to their real NuttX providers. Their functionality requires those providers, just as in the tagged SDK. Retaining an interface does not establish device-node or driver availability on a VF320.

## Reproducing the checks

The comparison needs a copy of the tagged SDK and Python with pyelftools.
From this public checkout, use the prepared kernel for the kernel-object check.
Set `ref` to the SDK's `linux-drivers/include/uapi` and `mips` to the cross-GCC
executable. For the RTOS profile add the SDK's `--rtos-output` and `--rtos-cc`
arguments.

```sh
u=docs/kernel/replacements/uapi-check
headers=kernel/drivers/video/fbdev/hc16xx-fb
python3 "$u/verify.py" "$ref" --headers "$headers"
python3 "$u/verify.py" "$ref" --headers "$headers" --cc "$mips" --linux-uapi kernel/include/uapi
python3 "$u/verify_kernel.py" "$ref" kernel kernel --cc "$mips" --luxmips-src luxmips/src
```

The ABI check compares the macro-name set, compiled values, integer size/signedness, fixed-point initializer bytes, GCC function prototypes and DWARF type trees. The type comparison includes enum values, field offsets, bitfields, array bounds and compiler-emitted alignment. The Linux compiler probes use the SDK include prerequisites. The older MIPS sysroot needs the release kernel’s USB HID descriptor header as a fallback. The HCRTOS probe uses the SDK’s own generated configuration and NuttX headers. The two pixel format configurations and the two pin maps are compared separately.

| Compiler profile | Matching results for each profile |
|---|---|
| Linux x86-64 and MIPS o32, VAAPI 0 and 1 | 982 macros, 937 value probes, 381 types, 35 prototypes |
| Linux kernel declarations, x86-64 and MIPS o32 | 190 macros, 182 value probes, 193 types, 18 prototypes |
| HC15xx and HC16xx pin maps | 289 and 600 value probes, respectively |
| SDK HCRTOS, little-endian MIPS, HC16xx configuration | 1,618 macros, 1,571 value probes, 415 types, 66 prototypes |
| Exported kernel consumers | Both complete MIPS objects, `hcfb.o` and `hc16xx_fb_filter.o`, matched byte for byte against builds using the SDK headers. The GCC dependency files yielded the closure above. |
| Exported application sources | Both ioctl values, all four scale-field types and offsets, and total payload size matched for all ten local definitions. |

**Existing repro limitation.** With the reviewed export, `gen_hwcheck.py` emits a host program that fails to compile with either header set. Both compilations produced identical diagnostics for missing `gma_request_onoff`, `check_mul_overflow` and `EINVAL`, and for a statement-form `WARN` used as an expression. This historical repro supplies no runtime result for this change. The independent compiler comparisons above passed. No device operation was part of these tests.
