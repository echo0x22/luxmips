# Bounded HDMI PHY equalizer sweep

`libvfhdmi_phy` now implements a complete three-channel equalizer measurement
sweep in [`include/vfhdmi_eq.h`](include/vfhdmi_eq.h). It initializes the proven
measurement registers, scans 10 or 32 settings, reads the three 16-bin
histograms, evaluates the results and programs accepted per-channel settings.
Its caller supplies bounded register callbacks and an exclusive, already
prepared PHY. This is not full analog initialization, channel-lock acquisition,
capture or physical cable validation.

## Provenance

Golden `0x80174f3c` performs the sweep. `0x801749dc`, `0x80174a08` and
`0x80174b5c` initialize its measurement block. `0x80174a64` writes the current
setting to each lane, using six ordered read/modify/write operations on PHY
offsets `0x1c` and `0x18`. `0x80174ba0` triggers the measurement. After a
50,000 microsecond delay, `0x80174bd0` selects each lane through `0x100` and
reads sixteen words at `0x140..0x17c`. All offsets are relative to physical
`0x18814000`.

The trigger contains a detail lost by the decompiler: instructions
`0x80174bbc` and `0x80174bc4` issue **two separate writes** to `0xf0`, first
clearing bits 9..11 and then setting them. A single write with the same final
value loses that transition. The Linux implementation and its tests retain
both writes, including failure between them.

The raw histogram is reordered as `0,7,13,14,15,1,2,3,4,5,6,8,9,10,11,12`.
`0x80174d38` scans that circular order twice and scores the longest terminated
zero run of at least four bins. An entirely zero histogram scores zero because
no positive bin terminates the run; the port preserves this behavior rather
than declaring an unobserved all-zero measurement good. `0x80174ca4` takes the
maximum score and `0x80174ce8` chooses the first maximum setting.

Profiles 1 and 7 scan ten settings and allow at most seven missing scores per
lane. Profile 1 also allows at most five missing scores across all lanes.
Profiles 10 and 15 scan 32 settings and require at least one nonzero score per
lane. These profile numbers identify golden register configurations, not
verified cable classes. Outer analog profile setup and the integration word
are prerequisites established by the PHY owner; they are not guessed here.

## Linux behavior

`start` initializes the measurement block and triggers the first setting.
`step` waits until the 50 ms dwell is complete, reads one three-lane measurement
and starts at most one subsequent setting. It does not sleep. A delayed event
loop uses the actual poll time for the next dwell; it never catches up by
shortening the physical settling period. An absolute deadline bounds the whole
attempt. One step performs at most 58 reads and 11 writes, with no allocation.

Source-generation change, clock/source loss, deadline expiry or callback error
stops further register work. A write is recorded as a mutation before invoking
the backend, since a failed write can still reach hardware. Failed or canceled
work after mutation remains marked as requiring actual owner reset/quiescence.
No blind analog-register restoration or automatic retry is attempted.
`owner_reset` is an external assertion, not an operation that resets hardware.
A new attempt after successful programming also requires a fresh owner reset;
reinitializing the structure over an active PHY is not a substitute.

Two deliberate changes from golden are explicit:

- Signed-negative/overflowed histogram counters are rejected. Golden's signed
  comparison would treat them as zero-like bins.
- Acceptance is checked before programming the final per-channel choice.
  Golden writes that choice first, then discovers whether the sweep is valid.

`READY` means accepted settings were programmed, not that clock/channel/PLL/CEA
lock, video timings or frame delivery have been established. The external owner
must coordinate generation and clock changes throughout the measurement.

## Verification

Native, ASan/UBSan and static MIPS/QEMU tests cover all 65,536 zero/nonzero
16-bin patterns, circular boundary windows, all four profile decisions,
setting ties, per-lane register masks, the two-write trigger, delayed polling,
cancellation, generation/clock/deadline changes and errors injected at every
read/write position of a complete sweep. Failure never performs unbounded
retry or erases a reset obligation.

[`trace_eq.py`](../../../analysis/golden_reverse/porting/hdmi/trace_eq.py)
executes only the allowlisted original golden helpers, including their actual
memory-zeroing helper, with synthetic register banks. Linux and golden match
2,352 histograms and 5,936 ordered MMIO operations across the four complete
sweep schedules. No external/OS call is stubbed successful. Full RTOS-loop
timing, analog behavior and electrical calibration are outside this comparison.

Reproduce the instruction comparison after the ordinary native build:

```sh
cmake --build build/host --target vfhdmi_phy_trace --parallel 1
python3 ../../../analysis/golden_reverse/porting/hdmi/trace_eq.py
```
