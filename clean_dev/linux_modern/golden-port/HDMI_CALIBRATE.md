# One bounded PHY calibration attempt

`libvfhdmi_phy` now connects the recovered public rate table, analog profile
programming, complete EQ sweep and channel-lock observation in a single finite
operation. The API is [`include/vfhdmi_calibrate.h`](include/vfhdmi_calibrate.h).
Native, ASan/UBSan and static MIPS/QEMU tests pass with injected registers.
No physical PHY, HDMI cable or capture driver has been exercised by this work.

## Prerequisites and result

An exclusive driver owner must first reset and initialize the PHY, provide its
clocks, own the relevant GPIO/HPD and interrupt paths, and establish a usable
source clock. The caller must resolve the rate-table row and transport depth;
an ambiguous classifier result is not an instruction to try its first entry.
This component does not write SoC-wide reset registers or map `/dev/mem`.

`READY` means the selected profile passed EQ evaluation, the three channel-lock
bits were observed and the final register sequence completed. It does not mean
the controller PLL/CEA, timing measurement, audio, decoded frames or display are
ready. Those remain distinct stages. Profile 1 preserves the baseline analog
offset/bias settings, as golden does; profiles 7, 10 and 15 set them explicitly.

## Sequence and provenance

Golden `0x80175910` supplies the sequence; `0x8017585c` polls channel lock.
The Linux operation uses the same bounded register helpers through callbacks:

1. Set PHY `0x08` bit 26 (`0x8017497c`), write the byte-swapped reference counter
   into `0x0c[15:0]` (`0x80174998`) and wait at least 5 ms without blocking.
2. Poll PHY `0x54[31:28]` for state 8 with a 100 ms stage deadline.
3. Apply the explicit offset/bias/NC profile, write `0x2c` and the derived
   `0x30` analog word, then run the complete [EQ sweep](HDMI_EQ.md).
4. Select each of three lanes at `0x100`, set then clear bit 31 at `0x104`, and
   wait 60 ms per lane (`0x80175178`). Wait another 10 ms after the third lane.
5. Poll PHY `0xb4` bits 9/25 and `0xb8` bit 9 with a 1000 ms stage deadline.
6. Complete `0x801748c4`'s ordered sequence: A0=3, B0=0x80098, A0=0x83,
   AC bits 24/28 set, B0=0x380030.

All offsets above are relative to physical `0x18814000`. The stage names do
not imply additional undocumented register semantics. Instructions
`0x801751e4`/`0x801751e8` prove the per-lane set/clear pulse; Ghidra retains only
the final clear. The decompiler also omits the intermediate A0/B0 writes at
`0x801748d0`/`0x801748dc`. These stores are retained in Linux and checked in the
ordered instruction comparison, in addition to the EQ trigger correction.

The 21 public rows originate at `0x81d46888`; the programming ratios at
`0x81b6ceb8` are separately verified to equal 1, 5/4, 3/2 and 2. The reference
counter divides by that ratio; the measurement integration word multiplies by
it. Integer rational arithmetic preserves positive truncation without a
floating-point dependency. The analog word combines the original base word
with the profile's two four-bit coefficients. Of 336 syntactic row/depth/profile
combinations, 24 produce a reference counter at or below 34 and are rejected:
they cannot satisfy the proven golden reference-validity predicate. This is
not a claim that the remaining 312 combinations are physically supported modes.

## Failure and deliberate changes

One caller-supplied absolute deadline bounds the entire attempt. The event loop
can continue between all settling intervals. Late polls start the next interval
from their actual time; they cannot compress a hardware dwell. One step performs
at most 59 reads and 27 writes, without allocation. Source-generation change,
clock/source loss, deadline or I/O error stops further work and retains a real
reset/quiescence obligation after any mutation. There is no automatic retry,
profile cycling or restoration of analog control words. `owner_reset` asserts
that the external driver actually reset/quiesced the hardware; it performs no
hardware reset itself. Fresh attempts, including after success, require that
reset boundary.

Golden can continue after its state-8 polling limit, and after repeated channel
lock failures it can return the prior successful EQ result. Linux fails the
attempt on either missing prerequisite and never promotes EQ success alone to
channel-lock completion. The existing EQ core also checks acceptance before
applying final lane settings. These changes preserve known register sequences
while making the completion contract stricter.

## Verification

The native/sanitizer/MIPS suite checks all table combinations, all four profiles,
the exact minimum synthetic dwell schedule, all channel-lock bit combinations,
generation invalidation in every phase, total/stage deadlines, and errors at
every read/write position of a complete attempt. Register models require both
pulse edges and both intermediate finalization writes. No failed or canceled
attempt clears its reset obligation by waiting.

[`trace_calibration.py`](../../../analysis/golden_reverse/porting/hdmi/trace_calibration.py)
matches 6,082 ordered register operations across four profile attempts against
original golden instruction helpers and explicitly bounded straight-line
instruction slices. Slice register context is synthetic and recorded by the
harness; slices stop before logging/delay boundaries. No OS call is stubbed
successful and the complete RTOS acquisition function is not emulated.
`calibration-trace.json` records the source hash, exact slice boundaries and
limitations. These checks establish software/register ordering, not electrical
behavior, real deadlines or a measured speedup.
