# Video-input DMA preparation

`libvfvin` implements checked capacity planning, physical DMA extent validation
and idle-only address programming for the golden HDMI VIN block. It is a
portable register component, not a registered V4L2 capture driver. The separate
`libvfcapture` consumes an actual Linux V4L2 device when one exists.

`vf_vin_memory_plan()` accepts 1..1920 by 1..1080 input, two to four buffers and
an explicit byte limit of at most 16 MiB. `VF_VIN_TWO_EQUAL_PLANES` rounds width
up to 32 and height up to 16 and reserves that many bytes for each plane.
`VF_VIN_PACKED_REFERENCE` preserves the golden fixed 1920x1088x4 capacity and
aliased addresses. These are capacity descriptions: neither mode currently
declares a linear V4L2 pixel layout. Four full-HD two-plane buffers occupy
16,711,680 bytes; only two packed reference buffers fit the maximum pool.

`vf_vin_buffer_bind()` revalidates every derived field of the plan. The owning
kernel DMA allocator must supply the live allocation's physical DMA address and
extent, with a 256-byte aligned base and the entire extent below 512 MiB. The
API rejects KSEG virtual aliases and overflowing or undersized regions, instead
of golden's silent address truncation. No allocation, cache operation or pointer
translation occurs in this library.

`vf_vin_program_idle()` takes exclusive register callbacks and the allocation.
It reads enable and busy, then writes first-plane addresses at 0x50/0x58 and
second-plane addresses at 0x54/0x5c. It rechecks enable and requests the config
latch through a fresh read/modify/write of bit31 at 0x00. It performs at most
three reads and five writes, never enables DMA or acknowledges an interrupt.
The caller owns clocks, reset, IRQ synchronization and allocation lifetime.

The result records writes attempted before entering each callback. A failed
write may still have reached hardware; any partial programming retains the
owner's obligation to keep both previous and new backing allocations alive
until the engine is proven quiescent or reset. `writes_completed` is a boolean
meaning all five writes returned success, not proof of hardware latch or frame
delivery. No rollback, implicit reset or automatic retry is performed.

Native, ASan/UBSan and static MIPS/QEMU checks cover all supported widths and
heights, integer/extent rejection, both capacities, running/busy rejection,
every read/write failure and an unexpected enable change before commit.
Register-order comparison uses exact golden helper instructions under synthetic
MMIO; see the evidence below. No VIN hardware has been accessed.

Source provenance and unresolved format/IRQ questions are in
[`analysis/golden_reverse/porting/hdmi/VIN.md`](../../../analysis/golden_reverse/porting/hdmi/VIN.md).
The bounded instruction comparison is
[`trace_vin.py`](../../../analysis/golden_reverse/porting/hdmi/trace_vin.py).
