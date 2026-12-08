# Nonblocking HDMI timing measurement

`libvfhdmi_phy` includes a finite timing sampler in
[`include/vfhdmi_measure.h`](include/vfhdmi_measure.h). It performs real register
operations through injected, bounded read/write callbacks. It does not open
MMIO, initialize a PHY or supply a V4L2 driver. Native, ASan/UBSan and static
MIPS/QEMU tests pass against synthetic registers; physical measurement remains
untested.

## Instruction provenance

Golden horizontal collector `0x801730cc` reads total, selects/samples sync,
reads active start while the sync selector remains set, then selects/samples
active width. Vertical collector `0x801732d4` reads total, sync, active start and
active height. The individual getters use these core-relative registers; the
core physical base is `0x18810000`.

| Field | Getter | Offset / access | Selector |
| --- | --- | --- | --- |
| H total | `0x80172804` | `0x14e`, 16 bits | none changed |
| H sync | `0x80172870` | `0x150`, 16 bits | `0x140` bit 5 set |
| H start | `0x80172814` | `0x14c`, 16 bits | sampled after settled H sync |
| H active | `0x80172824` | `0x150`, 16 bits | `0x140` bit 5 clear |
| V total | `0x801728d0` | `0x16c`, 16 bits | none changed |
| V sync | `0x80172940` | `0x164`, 16 bits, plus one | `0x158` bit 1 clear, bit 4 set |
| V start | `0x801728e0` | `0x164`, 16 bits, plus one | `0x158` bits 1 and 4 clear |
| V active | `0x80172930` | `0x168`, 16 bits | none changed |

Each of the four selector changes is followed by a 100,000 microsecond golden
delay. Linux retains these dwell intervals but yields to its caller instead of
sleeping. Horizontal scaling divides by the independently established transport
ratio 1, 5/4, 3/2 or 2 for 8/10/12/16-bit transport respectively. A YUV422 component
depth is not sufficient evidence for that ratio. Interlace is core `0x180` bit 3;
interlaced results return `ENOTSUP` until field-to-frame semantics are ported.

## Ownership and bounded progress

The caller must own both measurement selectors exclusively, coordinate relevant
interrupts and supply source-generation/lock changes. The sampler does not
mask or acknowledge interrupts, control HPD, touch calibration registers or
load HDCP material. Callback success means the bounded register operation
completed; callbacks must return a negative errno on failure.

`start` saves the two original control values, records a baseline and selects
H sync. Each `step` advances at most one stage after its deadline. A late poll
sets the next dwell from the actual poll time, so missed wakeups never shorten
a subsequent hardware settling interval. An absolute caller deadline bounds
the whole attempt. Every call performs a fixed, bounded number of operations.

Cancellation, lock loss, source-generation change, inconsistent baseline or
I/O failure restores only the owned selector bits using current control words.
Other bits changed by their owners are preserved. Ownership is recorded before
a write because a failed bus write might still have taken effect. A failed
restore retains its ownership obligation; ordinary `step` does not retry it.
The original error and restoration error remain separately observable. An
explicit `cancel` makes one more bounded restoration attempt. `owner_reset`
requires an external owner to have actually reset/quiesced the hardware; it
does not write stale control values back after a reset.

The result is valid only in `READY`. Total widths/heights, vertical active size
and interlace state must agree at the beginning and end, and sync/active/porch
geometry must fit the totals. This is a consistency check, not proof that the
source never changed between samples. Generation and lock reporting remain
mandatory. Pixel clock, polarity, colorimetry and full `QUERY_DV_TIMINGS`
construction are separate work.

## Verification

`tests/test_hdmi_measure.c` covers all four ratios, selector-dependent active
start, exact dwell boundaries, cancellation/deadlines/generation/lock changes,
baseline changes, invalid geometry, unsupported interlace, failed writes with
side effects, retained restoration ownership and explicit owner reset. It
injects an error at every read and write position in a complete acquisition and
checks bounded termination and restoration. No device or external service is
used.
