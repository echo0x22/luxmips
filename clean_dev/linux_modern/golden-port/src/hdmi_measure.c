#include "vfhdmi_measure.h"
#include <errno.h>
#include <string.h>

enum { HCTRL = 0x140, HSTART = 0x14c, HTOTAL = 0x14e, HDATA = 0x150,
       VCTRL = 0x158, VDATA = 0x164, VACTIVE = 0x168, VTOTAL = 0x16c, VSTATUS = 0x180 };

static int time_step(struct vf_hdmi_measure *m, uint64_t now)
{
    if (!m || !m->ops.read || !m->ops.write || now < m->last_ms) return -EINVAL;
    m->last_ms = now;
    return 0;
}
static uint64_t settle_after(uint64_t now)
{
    return now > UINT64_MAX - VF_HDMI_MEASURE_SETTLE_MS ? UINT64_MAX : now + VF_HDMI_MEASURE_SETTLE_MS;
}
static int read_register(struct vf_hdmi_measure *m, unsigned offset, unsigned width, uint32_t *value)
{
    int result = m->ops.read(m->context, offset, width, value);
    if (result) return result < 0 ? result : -EIO;
    if (width == 2) *value &= 0xffff;
    return 0;
}
static int write_register(struct vf_hdmi_measure *m, unsigned offset, uint32_t value)
{
    int result = m->ops.write(m->context, offset, value);
    return result > 0 ? -EIO : result;
}
static int baseline(struct vf_hdmi_measure *m, uint32_t *values)
{
    const unsigned offsets[] = {HTOTAL, VTOTAL, VACTIVE, VSTATUS};
    for (unsigned i = 0; i < 4; ++i) {
        int result = read_register(m, offsets[i], i == 3 ? 4 : 2, values + i);
        if (result) return result;
    }
    values[3] = (values[3] >> 3) & 1U;
    return 0;
}
static int restore_one(struct vf_hdmi_measure *m, unsigned offset, uint32_t mask,
                        uint32_t original, unsigned *owned)
{
    if (!*owned) return 0;
    uint32_t current;
    int result = read_register(m, offset, 4, &current);
    if (result) return result;
    result = write_register(m, offset, (current & ~mask) | (original & mask));
    if (!result) *owned = 0;
    return result;
}
static int restore(struct vf_hdmi_measure *m)
{
    int h = restore_one(m, HCTRL, 0x20, m->original_h, &m->owns_h);
    int v = restore_one(m, VCTRL, 0x12, m->original_v, &m->owns_v);
    int result = h ? h : v;
    if (result) m->restore_error = result;
    return result;
}
static int failed(struct vf_hdmi_measure *m, int error)
{
    if (!m->error) m->error = error;
    m->phase = VF_HDMI_MEASURE_FAILED;
    restore(m);
    return m->error;
}
static int select_measurement(struct vf_hdmi_measure *m, unsigned offset, uint32_t mask, uint32_t value, unsigned *owned)
{
    uint32_t current;
    int result = read_register(m, offset, 4, &current);
    if (result) return result;
    /* A failing write can still alter the selector, so record ownership first. */
    *owned = 1;
    return write_register(m, offset, (current & ~mask) | value);
}
int vf_hdmi_measure_init(struct vf_hdmi_measure *m, const struct vf_hdmi_measure_ops *ops,
                         void *context, uint64_t now)
{
    if (!m || !ops || !ops->read || !ops->write) return -EINVAL;
    *m = (struct vf_hdmi_measure){.ops = *ops, .context = context, .last_ms = now};
    return 0;
}
int vf_hdmi_measure_start(struct vf_hdmi_measure *m, uint64_t generation, unsigned depth,
                          int locked, uint64_t now, uint64_t deadline)
{
    if (!m || !generation || (depth != 8 && depth != 10 && depth != 12 && depth != 16) ||
        (locked != 0 && locked != 1) || deadline <= now) return -EINVAL;
    if (m->owns_h || m->owns_v) return -EBUSY;
    if (time_step(m, now)) return -EINVAL;
    m->result = (struct vf_hdmi_measure_result){.transport_depth_bits = depth};
    m->error = m->restore_error = 0;
    m->generation = generation; m->deadline_ms = deadline; m->phase = VF_HDMI_MEASURE_HSYNC;
    if (!locked) return failed(m, -ENOLINK);
    int result = read_register(m, HCTRL, 4, &m->original_h);
    if (!result) result = read_register(m, VCTRL, 4, &m->original_v);
    if (!result) result = baseline(m, m->baseline);
    if (!result) result = select_measurement(m, HCTRL, 0x20, 0x20, &m->owns_h);
    if (result) return failed(m, result);
    m->due_ms = settle_after(now);
    return 0;
}
static unsigned normalize_h(unsigned raw, unsigned depth)
{
    if (depth == 10) return raw * 4 / 5;
    if (depth == 12) return raw * 2 / 3;
    if (depth == 16) return raw / 2;
    return raw;
}
static int validate(struct vf_hdmi_measure_result *r)
{
    if (r->interlaced) return -ENOTSUP;
    if (!r->h_total || !r->h_sync || !r->h_active || r->h_sync > r->h_start ||
        r->h_start > r->h_total || r->h_active > r->h_total - r->h_start ||
        !r->v_total || !r->v_sync || !r->v_active || r->v_sync > r->v_start ||
        r->v_start > r->v_total || r->v_active > r->v_total - r->v_start) return -ERANGE;
    return 0;
}
int vf_hdmi_measure_step(struct vf_hdmi_measure *m, uint64_t generation, int locked, uint64_t now)
{
    if ((locked != 0 && locked != 1) || time_step(m, now)) return -EINVAL;
    if (m->phase == VF_HDMI_MEASURE_IDLE) return -EINVAL;
    if (m->phase == VF_HDMI_MEASURE_FAILED) return m->error;
    if (generation != m->generation) return failed(m, -ESTALE);
    if (!locked) return failed(m, -ENOLINK);
    if (m->phase == VF_HDMI_MEASURE_READY) return 1;
    if (now >= m->deadline_ms) return failed(m, -ETIMEDOUT);
    if (now < m->due_ms) return 0;
    uint32_t value, current[4];
    unsigned depth = m->result.transport_depth_bits;
    int result;
    switch (m->phase) {
    case VF_HDMI_MEASURE_HSYNC:
        result = read_register(m, HDATA, 2, &value);
        if (result) return failed(m, result);
        m->result.h_sync = normalize_h(value, depth);
        /* Golden samples HSTART under the settled sync selector. Preserve
         * that ordering rather than assume the field is selector-independent. */
        result = read_register(m, HSTART, 2, &value);
        if (result) return failed(m, result);
        m->result.h_start = normalize_h(value, depth);
        result = select_measurement(m, HCTRL, 0x20, 0, &m->owns_h);
        if (result) return failed(m, result);
        m->phase = VF_HDMI_MEASURE_HACTIVE;
        break;
    case VF_HDMI_MEASURE_HACTIVE:
        result = read_register(m, HDATA, 2, &value);
        if (result) return failed(m, result);
        m->result.h_active = normalize_h(value, depth);
        result = select_measurement(m, VCTRL, 0x12, 0x10, &m->owns_v);
        if (result) return failed(m, result);
        m->phase = VF_HDMI_MEASURE_VSYNC;
        break;
    case VF_HDMI_MEASURE_VSYNC:
        result = read_register(m, VDATA, 2, &value);
        if (result) return failed(m, result);
        m->result.v_sync = value + 1;
        result = select_measurement(m, VCTRL, 0x12, 0, &m->owns_v);
        if (result) return failed(m, result);
        m->phase = VF_HDMI_MEASURE_VSTART;
        break;
    case VF_HDMI_MEASURE_VSTART:
        result = read_register(m, VDATA, 2, &value);
        if (result) return failed(m, result);
        m->result.v_start = value + 1;
        result = baseline(m, current);
        if (result) return failed(m, result);
        if (memcmp(current, m->baseline, sizeof(current))) return failed(m, -EAGAIN);
        m->result.h_total = normalize_h(current[0], depth);
        m->result.v_total = current[1]; m->result.v_active = current[2]; m->result.interlaced = current[3];
        result = validate(&m->result);
        if (result) return failed(m, result);
        result = restore(m);
        if (result) { m->error = result; m->phase = VF_HDMI_MEASURE_FAILED; return result; }
        m->phase = VF_HDMI_MEASURE_READY;
        return 1;
    default: return failed(m, -EINVAL);
    }
    m->due_ms = settle_after(now);
    return 0;
}
int vf_hdmi_measure_cancel(struct vf_hdmi_measure *m, uint64_t now)
{
    if (time_step(m, now)) return -EINVAL;
    if (m->phase == VF_HDMI_MEASURE_IDLE || m->phase == VF_HDMI_MEASURE_READY) return 0;
    return failed(m, -ECANCELED);
}
int vf_hdmi_measure_needs_restore(const struct vf_hdmi_measure *m)
{
    return m ? !!(m->owns_h || m->owns_v) : -EINVAL;
}
int vf_hdmi_measure_owner_reset(struct vf_hdmi_measure *m, uint64_t now)
{
    if (time_step(m, now)) return -EINVAL;
    m->owns_h = m->owns_v = 0;
    m->error = m->restore_error = 0;
    m->generation = m->due_ms = m->deadline_ms = 0;
    memset(&m->result, 0, sizeof(m->result));
    m->phase = VF_HDMI_MEASURE_IDLE;
    return 0;
}
