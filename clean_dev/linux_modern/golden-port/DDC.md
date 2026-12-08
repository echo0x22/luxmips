# HDMI EDID/DDC candidate

There is now a bounded, portable DDC service core, a strict EDID inspector, and
an external Linux platform module. **None has been used on projector hardware.**
This is one receiver component; it does not provide HDMI capture, PHY lock,
HPD ownership, HDCP authentication or audio delivery.

## Actual implementation

`include/vfddc.h` and `kernel/hc16xx-ddc-core.c` are built unchanged into both
`libvfddc.a` and `hc16xx-ddc.ko`. Register access uses injected byte callbacks;
host tests use local fake FIFOs. The Linux wrapper uses readb/writeb, an IRQ and
a spinlock. It requires a CCF clock and owns its MMIO resource. Teardown removes
sysfs and synchronizes IRQ before releasing clock/MMIO. No SYS/pad/PHY reset is
guessed or performed by the module.

The known register flow comes from the **actual golden** init `0x80095814` and
ISR `0x80095640`, not an assumption that the newer SDK ISR is identical. A
read-address event consumes pending offset bytes, flushes the FIFO, fills TX,
then enables sending. RX drain, flush polling and TX fill each have a 64-step
maximum. Stuck RX/flush or a FIFO that never reports full disables the service
and records `-EIO`; it cannot spin indefinitely in hard IRQ context. This bound
is a code guarantee, not a measured timing guarantee for real hardware.

EDID is exactly 128 or 256 bytes. Validation checks the header, EDID1.3/1.4,
every checksum, exact extension count and known CTA data-block boundaries.
Unknown extension payloads receive checksum validation only. A successful
validation does not certify the advertised modes or all EDID semantic rules.
Replacement is allowed only while disabled and commits only after validation.
Reads use an 8-bit offset; unused bytes and unsupported nonzero segments return
`0xff` rather than reading beyond the array.

The core's `queued_bytes` is **FIFO writes**, not bytes acknowledged or consumed
by a source. Golden advances its offset on prefetch; this candidate retains that
model and does not claim EEPROM current-address semantics after a short/NACKed
read. Ordinary EDID block requests explicitly supply their offset. FIFO/shifter
accounting, E-DDC segment reset behavior and real source compatibility must be
measured before relying on more general transfer sequences.

## Kernel interface

`hc16xx-ddc.ko` compiles and passes modpost against the separate audio1 kernel.
`kernel/ddc-candidate.dtsi` is disabled and is not included in any build/release.
The SoC IRQ43 inference and T22/T23 pinctrl need validation; no pinctrl provider
or HPD route is supplied by this fragment. Its SYS60.bit27 clock gate must share
ownership with any other provider for that register before actual integration.

When explicitly bound on a correctly configured future target, the device has:

| Attribute | Meaning |
| --- | --- |
| `edid` (0600 binary) | Read the stored image; one complete 128/256-byte write at offset0 replaces it while disabled. Partial/in-flight updates fail. |
| `enabled` | Starts/stops DDC service; enabling without a valid image fails. Defaults off. |
| `counters` | IRQ, queued byte, STOP, fault and last-error counters. No key material. |

These are candidate bring-up controls, not a final userspace media ABI. The
future HDMI owner must hold HPD low, stop the service, replace EDID, enable the
service and then apply its verified HPD procedure. The sysfs layer cannot prove
HPD is low because it does not own that signal. It never pulses HPD itself.
No autoload, default EDID, active DT change or device write is installed.

## Host and MIPS use

```sh
./build.sh host
./build.sh sanitize
./build.sh mips
build/host/vf320-edid /absolute/path/to/edid.bin
```

`vf320-edid` reads at most 257 bytes from a supplied local file and emits bounded
JSON metadata. It does not configure a receiver. Tests cover bad checksums,
extension-length overflow, malformed CTA records, transactional replacement,
offset wrap, missing/unsupported segments, W1C acknowledgement isolation,
stop/restart, RX/flush stalls and a never-full TX FIFO. Native, ASan/UBSan and
static MIPS/QEMU tests pass. Kernel compile/modpost passed for release
`7.4.0-rc2-vf320-audio1` on 2026-11-16.

The public factory EDID is an optional reference fixture at
`../../../analysis/golden_reverse/porting/hdmi/golden-default-edid.bin`, with its
own exact provenance receipt. It is never automatically advertised by Linux.

## Instruction-level comparison

`analysis/golden_reverse/porting/hdmi/trace_ddc.py` runs only the real golden ISR
bytes in Unicorn against a local register/FIFO model, then runs the compiled
Linux core against that model. Nine asserted scenarios corroborate ordinary
read bytes and the deliberate bounds/W1C/completion fixes. Stuck hardware flags
keep the original ISR running at the 5000-instruction cutoff; the Linux core
returns a fault and disables interrupts. This is stronger than testing a C
rewrite against itself, but still synthetic MMIO rather than device behavior.
No private data is loaded into emulated RAM; bytes beyond the public EDID are
synthetic. The receipt records firmware/code/library/source hashes and explicit
unmodeled hardware dependencies.
