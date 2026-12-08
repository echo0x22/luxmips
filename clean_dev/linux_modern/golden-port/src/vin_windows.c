#include "vfvin.h"
#include <errno.h>

int vf_vin_window_plan_make(const struct vf_hdmi_measure_result *timing, const struct vf_vin_plan *memory,
                             struct vf_vin_window_plan *plan)
{
    if (!timing || !plan || vf_vin_memory_plan_validate(memory)) return -EINVAL;
    if (timing->interlaced) return -ENOTSUP;
    unsigned depth = timing->transport_depth_bits;
    if ((depth != 8 && depth != 10 && depth != 12 && depth != 16) ||
        timing->h_active != memory->width || timing->v_active != memory->height) return -EINVAL;
    if (!timing->h_total || timing->h_total > 8191 || !timing->v_total || timing->v_total > 4095 ||
        !timing->h_sync || timing->h_sync > timing->h_start || timing->h_start > timing->h_total ||
        !timing->v_sync || timing->v_sync > timing->v_start || timing->v_start > timing->v_total ||
        timing->v_active > timing->v_total - timing->v_start) return -ERANGE;
    unsigned width = (timing->h_active + 7U) & ~7U;
    if (width > timing->h_total - timing->h_start) return -ERANGE;
    *plan = (struct vf_vin_window_plan){
        .stride_units = (memory->width * (memory->storage == VF_VIN_TWO_EQUAL_PLANES ? 1U : 4U) + 31U) / 32U,
        .vertical_total = timing->v_total,
        .horizontal_sync_end = timing->h_sync,
        .horizontal_active_start = timing->h_start,
        .horizontal_active_end = timing->h_start + width,
        .vertical_sync_end = timing->v_sync,
        .vertical_active_start = timing->v_start,
        .vertical_active_end = timing->v_start + timing->v_active
    };
    return 0;
}

static int io_status(int status)
{
    return status > 0 ? -EIO : status;
}
static int modify(const struct vf_vin_ops *ops, void *context, unsigned offset, uint32_t mask, uint32_t value,
                    struct vf_vin_window_result *result)
{
    uint32_t current;
    int status = io_status(ops->read(context,offset,&current));
    if (status) return status;
    ++result->writes_attempted;
    return io_status(ops->write(context,offset,(current & ~mask) | value));
}
static int window(const struct vf_vin_ops *ops, void *context, unsigned offset, unsigned start, unsigned end,
                    struct vf_vin_window_result *result)
{
    int status = modify(ops,context,offset,0x1fff,start,result);
    if (!status) status = modify(ops,context,offset,0x1fff0000,end << 16,result);
    return status;
}

int vf_vin_configure_windows(const struct vf_vin_ops *ops, void *context,
                              const struct vf_hdmi_measure_result *timing, const struct vf_vin_plan *memory,
                              struct vf_vin_window_result *result)
{
    struct vf_vin_window_plan plan;
    if (!ops || !ops->read || !ops->write || !result) return -EINVAL;
    int status = vf_vin_window_plan_make(timing,memory,&plan);
    if (status) return status;
    *result = (struct vf_vin_window_result){.plan = plan};
    uint32_t value;
    status = io_status(ops->read(context,0,&value));
    if (status) return status;
    if (value & 1U) return -EBUSY;
    status = io_status(ops->read(context,8,&value));
    if (status) return status;
    if (value & UINT32_C(0x80000000)) return -EBUSY;
    status = modify(ops,context,0x14,0xfff,plan.stride_units,result);
    if (!status) status = modify(ops,context,0x10,1U << 26,0,result);
    if (!status) status = modify(ops,context,0x10,1U << 27,0,result);
    if (!status) status = modify(ops,context,0x14,0x0fff0000,plan.vertical_total << 16,result);
    if (!status) status = window(ops,context,0x70,0,plan.horizontal_sync_end,result);
    if (!status) status = window(ops,context,0x7c,plan.horizontal_active_start,plan.horizontal_active_end,result);
    if (!status) status = window(ops,context,0x74,0,plan.vertical_sync_end,result);
    if (!status) status = window(ops,context,0x78,0xfff,0xfff,result);
    if (!status) status = window(ops,context,0x80,plan.vertical_active_start,plan.vertical_active_end,result);
    if (!status) status = window(ops,context,0x84,0xfff,0xfff,result);
    if (!status) status = modify(ops,context,0x14,1U << 30,0,result);
    if (!status) status = modify(ops,context,0x14,1U << 29,0,result);
    if (status) return status;
    status = io_status(ops->read(context,0,&value));
    if (status) return status;
    if (value & 1U) return -EBUSY;
    ++result->writes_attempted;
    status = io_status(ops->write(context,0,value | UINT32_C(0x80000000)));
    if (!status) result->writes_completed = 1;
    return status;
}
