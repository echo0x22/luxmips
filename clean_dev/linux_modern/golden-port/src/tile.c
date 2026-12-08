#include "vftile.h"
#include <errno.h>
#include <string.h>

int vf_tile_plan_make(enum vf_tile_kind kind, unsigned width, unsigned height, struct vf_tile_plan *plan)
{
    if (!plan || (kind != VF_TILE_32X16 && kind != VF_TILE_16X32) ||
        !width || width > 1920 || !height || height > 1080) return -EINVAL;
    unsigned tile_width = kind == VF_TILE_32X16 ? 32 : 16;
    unsigned tile_height = kind == VF_TILE_32X16 ? 16 : 32;
    struct vf_tile_plan next = {.kind = kind, .width = width, .height = height};
    next.padded_width = (width + tile_width - 1) & ~(tile_width - 1);
    next.padded_height = (height + tile_height - 1) & ~(tile_height - 1);
    next.columns = next.padded_width / tile_width;
    next.plane_bytes = next.padded_width * next.padded_height;
    *plan = next;
    return 0;
}

int vf_tile_plan_validate(const struct vf_tile_plan *plan)
{
    struct vf_tile_plan canonical;
    if (!plan || vf_tile_plan_make(plan->kind,plan->width,plan->height,&canonical)) return -EINVAL;
    return plan->padded_width != canonical.padded_width || plan->padded_height != canonical.padded_height ||
        plan->columns != canonical.columns || plan->plane_bytes != canonical.plane_bytes ? -EINVAL : 0;
}

uint32_t vf_tile_sample_offset(const struct vf_tile_plan *plan, unsigned x, unsigned y)
{
    unsigned width_shift = plan->kind == VF_TILE_32X16 ? 5 : 4;
    unsigned height_shift = 9 - width_shift;
    unsigned dx = x & ((1U << width_shift) - 1), dy = y & ((1U << height_shift) - 1);
    if (plan->kind == VF_TILE_16X32) dy = (dy & ~3U) | ((dy & 1U) << 1) | ((dy & 2U) >> 1);
    return (((y >> height_shift) * plan->columns + (x >> width_shift)) << 9) + (dy << width_shift) + dx;
}

int vf_tile_read_line(const struct vf_tile_plan *plan, const void *source, size_t source_bytes,
                       unsigned x, unsigned y, unsigned count, void *output, size_t output_bytes)
{
    if (vf_tile_plan_validate(plan) || !source || !output || source_bytes > (16U << 20) ||
        y >= plan->height || x > plan->width || count > plan->width-x) return -EINVAL;
    if (source_bytes < plan->plane_bytes) return -EMSGSIZE;
    if (output_bytes < count) return -ENOSPC;
    uintptr_t input = (uintptr_t)source, destination = (uintptr_t)output;
    if (source_bytes > UINTPTR_MAX - input || count > UINTPTR_MAX - destination ||
        (count && input < destination+count && destination < input+source_bytes)) return -EINVAL;
    unsigned width = plan->kind == VF_TILE_32X16 ? 32 : 16;
    unsigned char *out = output;
    while (count) {
        unsigned span = width - (x & (width - 1));
        if (span > count) span = count;
        memcpy(out,(const unsigned char *)source + vf_tile_sample_offset(plan,x,y),span);
        out += span;
        x += span;
        count -= span;
    }
    return 0;
}
