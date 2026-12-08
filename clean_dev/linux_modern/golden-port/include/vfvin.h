#ifndef VFVIN_H
#define VFVIN_H
#include <stdint.h>
#include "vfhdmi_measure.h"

/* Capacity descriptions, NOT declarations of a linear V4L2 pixel format. */
enum vf_vin_storage { VF_VIN_TWO_EQUAL_PLANES, VF_VIN_PACKED_REFERENCE };
struct vf_vin_plan {
    unsigned width, height, frames;
    enum vf_vin_storage storage;
    unsigned padded_width, padded_height;
    uint32_t plane_bytes, frame_bytes, total_bytes;
};
struct vf_vin_buffer {
    uint32_t first_dma, second_dma, first_bytes, second_bytes;
};
/* Two to four buffers, <=1920x1080 input, <=16 MiB pool. Two-plane capacity
 * rounds width to32 and height to16. Packed reference retains the golden fixed
 * 1920x1088x4 capacity and aliased addresses; storage order remains unproven. */
int vf_vin_memory_plan(unsigned width, unsigned height, unsigned frames, enum vf_vin_storage storage,
                        uint32_t byte_limit, struct vf_vin_plan *plan);
int vf_vin_memory_plan_validate(const struct vf_vin_plan *plan);
/* DMA addresses come from the owning kernel DMA allocator, never virtual
 * pointer masking. Region base must be256-byte aligned, all bytes below512 MiB.
 * Plan is revalidated; invalid input leaves the output unchanged. */
int vf_vin_buffer_bind(const struct vf_vin_plan *plan, uint64_t allocation_dma, uint64_t allocation_bytes,
                        unsigned frame_index, struct vf_vin_buffer *buffer);

struct vf_vin_ops {
    /* HDMI VIN 0x18862000-relative, 32-bit accesses; bounded/nonblocking. */
    int (*read)(void *context, unsigned offset, uint32_t *value);
    int (*write)(void *context, unsigned offset, uint32_t value);
};
struct vf_vin_program_result {
    struct vf_vin_buffer buffer;
    /* completed is boolean: all five writes returned success, not HW latch proof. */
    unsigned writes_attempted, writes_completed;
};
/* Prepare an idle VIN only: reject enable/busy before writing, then program
 * 50/58/54/5c and request the configuration latch. Does not enable DMA, route
 * pixels, acknowledge interrupts or prove the hardware latched these values.
 * Caller exclusively owns VIN, clocks/reset and the live DMA allocation.
 * Any attempted failed write may have reached hardware: retain old/new backing
 * allocations until the real owner resets/quiesces the engine. No rollback. */
int vf_vin_program_idle(const struct vf_vin_ops *ops, void *context, const struct vf_vin_plan *plan,
                         uint64_t allocation_dma, uint64_t allocation_bytes, unsigned frame_index,
                         struct vf_vin_program_result *result);

struct vf_vin_window_plan {
    unsigned stride_units, vertical_total;
    unsigned horizontal_sync_end, horizontal_active_start, horizontal_active_end;
    unsigned vertical_sync_end, vertical_active_start, vertical_active_end;
};
struct vf_vin_window_result {
    struct vf_vin_window_plan plan;
    unsigned writes_attempted, writes_completed; /* completed is boolean, not HW latch proof. */
};
/* Already normalized progressive timing from the current locked source; memory
 * dimensions must agree. Hardware rounds active width to8; reject an expanded
 * window beyond h_total instead of truncating to13 bits. Vertical total is12
 * bits. Output remains unchanged on error. No fixed CEA-mode table required. */
int vf_vin_window_plan_make(const struct vf_hdmi_measure_result *timing, const struct vf_vin_plan *memory,
                             struct vf_vin_window_plan *plan);
/* Idle-only geometry programming: stride/total, progressive flags, six windows,
 * clear the SD special-case bits and request latch. Preserves both sequential
 * RMW writes per window, including active-width rounding. At most21 reads and
 *19 writes. Does not set color/storage format, sync polarity, IRQs or DMA-enable.
 * The same exclusive-owner/partial-write lifetime rules as program_idle apply. */
int vf_vin_configure_windows(const struct vf_vin_ops *ops, void *context,
                              const struct vf_hdmi_measure_result *timing, const struct vf_vin_plan *memory,
                              struct vf_vin_window_result *result);
#endif
