#ifndef VFTILE_H
#define VFTILE_H
#include <stddef.h>
#include <stdint.h>

enum vf_tile_kind { VF_TILE_32X16, VF_TILE_16X32 };
struct vf_tile_plan {
    enum vf_tile_kind kind;
    unsigned width, height, padded_width, padded_height, columns;
    uint32_t plane_bytes;
};
/* One byte per logical sample; width is bytes (UV pairs occupy two samples).
 * Bounds: 1..1920 bytes/row and 1..1080 rows. No pixel-format inference. */
int vf_tile_plan_make(enum vf_tile_kind kind, unsigned width, unsigned height, struct vf_tile_plan *plan);
int vf_tile_plan_validate(const struct vf_tile_plan *plan);
/* Copies a bounded horizontal span out of a fully backed tiled plane. The
 * 16x32 layout swaps rows1/2 within each group of four as golden does.
 * Revalidates the public plan; malformed/short/overlapping buffers are rejected
 * before copying. Caller retains frame ownership and prevents concurrent DMA
 * or CPU mutation. No allocation/cache/device access occurs. */
int vf_tile_read_line(const struct vf_tile_plan *plan, const void *source, size_t source_bytes,
                       unsigned x, unsigned y, unsigned count, void *output, size_t output_bytes);
/* Validated-plan/internal-coordinate helper for per-pixel renderers. Caller
 * must first validate plan and keep x<width,y<height. No memory access. */
uint32_t vf_tile_sample_offset(const struct vf_tile_plan *plan, unsigned x, unsigned y);
#endif
