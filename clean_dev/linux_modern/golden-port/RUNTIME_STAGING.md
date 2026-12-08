# Runtime inspection bundle

The package is a host-prepared copy tree, **not an installer**. It contains four
static MIPS32r2/o32 hard-float executables, a public EDID reference and these
instructions. `installation.json` records exact original/stripped SHA256 hashes,
byte counts and target paths. `SHA256SUMS` verifies every payload file. No private
identity, credentials, kernel, DT, autoload or startup configuration is included.

| Executable path | Manual inspection purpose |
| --- | --- |
| `/usr/local/bin/vf320-ui` | LVGL test harness: headless smoke, then explicit framebuffer/input inspection when an operator is ready. Saved settings do not operate hardware volume or unsupported source backends. |
| `/usr/local/bin/vf320-net` | Explicit wpa_supplicant control-path status/scan/watch; status is association state, not DHCP/internet proof. Connect/disconnect are separate deliberate commands. |
| `/usr/local/bin/vf320-capture` | Explicit V4L2 capability/timing probe, or one bounded frame capture to a new file. An absent HC16xx video driver is reported as an error. |
| `/usr/local/bin/vf320-edid` | Validate a supplied local 128/256-byte EDID and print bounded JSON metadata. Never advertises it to HDMI. |

The helpers are not run by a login profile, init script or module hook. `--help`
works without opening hardware. Actual device commands remain the operator's
responsibility through the existing `scripts/vf320sh.py` transport.

Suggested read-only/manual target inspection after files have been staged:

```sh
/usr/local/bin/vf320-ui --help
/usr/local/bin/vf320-net --help
/usr/local/bin/vf320-capture --help
/usr/local/bin/vf320-edid /usr/local/share/vf320-port/reference/golden-default-edid.bin
```

The factory EDID declares 1920x1080 at 148.5 MHz as its first detailed timing;
that is a reference advertisement, **not evidence of Linux capture support**.
Do not install it as a default configuration. The DDC service starts without
an EDID and disabled; its separately built module needs a reviewed board route.

Native/sanitizer/MIPS tests cover settings, bounded file/image handling, input,
supplicant transactions, V4L2 buffer ownership, IR timing and DDC FIFO faults.
The packager additionally validates static MIPS ELF headers and executes each
stripped binary's help plus EDID inspection under QEMU. These checks do not
replace projector display, radio, input, timing or acoustic verification.

Recreate a new bundle after the userspace build:

```sh
python3 tools/package_runtime.py --version 20261116.1
```

Existing bundle versions are never overwritten. IR modules belong to the
audio1-r3 matching module tree prepared by `audio-port/`; do not replace them
with unrelated kernel versions. The DDC module is kept outside this compact
inspection package until board/HPD integration is ready.
