#include "vfvin.h"
#include <errno.h>

#define VF_VIN_POOL_LIMIT (16U << 20)
#define VF_VIN_DMA_LIMIT (UINT64_C(1) << 29)

int vf_vin_memory_plan(unsigned width, unsigned height, unsigned frames, enum vf_vin_storage storage,
                        uint32_t byte_limit, struct vf_vin_plan *plan)
{
    if (!plan || !width || width > 1920 || !height || height > 1080 ||
        frames < 2 || frames > 4 || !byte_limit || byte_limit > VF_VIN_POOL_LIMIT ||
        (storage != VF_VIN_TWO_EQUAL_PLANES && storage != VF_VIN_PACKED_REFERENCE)) return -EINVAL;
    struct vf_vin_plan next = {.width = width, .height = height, .frames = frames, .storage = storage};
    uint64_t plane, frame, total;
    if (storage == VF_VIN_TWO_EQUAL_PLANES) {
        next.padded_width = (width + 31U) & ~31U;
        next.padded_height = (height + 15U) & ~15U;
        plane = (uint64_t)next.padded_width * next.padded_height;
        frame = 2U * plane;
    } else {
        next.padded_width = 1920;
        next.padded_height = 1088;
        plane = frame = UINT64_C(1920) * 1088 * 4;
    }
    total = frame * frames;
    if (total > byte_limit) return -ENOSPC;
    next.plane_bytes = (uint32_t)plane;
    next.frame_bytes = (uint32_t)frame;
    next.total_bytes = (uint32_t)total;
    *plan = next;
    return 0;
}

int vf_vin_memory_plan_validate(const struct vf_vin_plan *plan)
{
    struct vf_vin_plan canonical;
    if (!plan || vf_vin_memory_plan(plan->width,plan->height,plan->frames,plan->storage,
                                    VF_VIN_POOL_LIMIT,&canonical)) return -EINVAL;
    if (plan->padded_width != canonical.padded_width || plan->padded_height != canonical.padded_height ||
        plan->plane_bytes != canonical.plane_bytes || plan->frame_bytes != canonical.frame_bytes ||
        plan->total_bytes != canonical.total_bytes) return -EINVAL;
    return 0;
}

int vf_vin_buffer_bind(const struct vf_vin_plan *plan, uint64_t allocation_dma, uint64_t allocation_bytes,
                        unsigned frame_index, struct vf_vin_buffer *buffer)
{
    if (!buffer || vf_vin_memory_plan_validate(plan) || frame_index >= plan->frames || (allocation_dma & 255U)) return -EINVAL;
    if (allocation_dma >= VF_VIN_DMA_LIMIT || allocation_bytes > VF_VIN_DMA_LIMIT - allocation_dma) return -ERANGE;
    if (allocation_bytes < plan->total_bytes) return -ENOSPC;
    uint64_t first = allocation_dma + (uint64_t)frame_index * plan->frame_bytes;
    struct vf_vin_buffer next = {
        .first_dma = (uint32_t)first,
        .second_dma = (uint32_t)(first + (plan->storage == VF_VIN_TWO_EQUAL_PLANES ? plan->plane_bytes : 0)),
        .first_bytes = plan->plane_bytes,
        .second_bytes = plan->plane_bytes
    };
    *buffer = next;
    return 0;
}

static int io_status(int status)
{
    return status > 0 ? -EIO : status;
}

static int write_address(const struct vf_vin_ops *ops, void *context, unsigned offset, uint32_t value,
                         struct vf_vin_program_result *result)
{
    ++result->writes_attempted;
    return io_status(ops->write(context,offset,value));
}

int vf_vin_program_idle(const struct vf_vin_ops *ops, void *context, const struct vf_vin_plan *plan,
                         uint64_t allocation_dma, uint64_t allocation_bytes, unsigned frame_index,
                         struct vf_vin_program_result *result)
{
    struct vf_vin_buffer buffer;
    if (!ops || !ops->read || !ops->write || !result) return -EINVAL;
    int status = vf_vin_buffer_bind(plan,allocation_dma,allocation_bytes,frame_index,&buffer);
    if (status) return status;
    *result = (struct vf_vin_program_result){.buffer = buffer};
    uint32_t value;
    status = io_status(ops->read(context,0,&value));
    if (status) return status;
    if (value & 1U) return -EBUSY;
    status = io_status(ops->read(context,8,&value));
    if (status) return status;
    if (value & UINT32_C(0x80000000)) return -EBUSY;
    const unsigned offsets[] = {0x50,0x58,0x54,0x5c};
    const uint32_t addresses[] = {buffer.first_dma,buffer.first_dma,buffer.second_dma,buffer.second_dma};
    for (unsigned index = 0; index < 4; ++index) {
        status = write_address(ops,context,offsets[index],addresses[index],result);
        if (status) return status;
    }
    status = io_status(ops->read(context,0,&value));
    if (status) return status;
    if (value & 1U) return -EBUSY;
    status = write_address(ops,context,0,value | UINT32_C(0x80000000),result);
    if (!status) result->writes_completed = 1;
    return status;
}
