#include "vfhdmi_calibrate.h"
#include <errno.h>

static uint64_t after(uint64_t now, unsigned delay)
{
    return now > UINT64_MAX - delay ? UINT64_MAX : now + delay;
}
static int time_step(struct vf_hdmi_calibration *c, uint64_t now)
{
    if (!c || !c->ops.read || !c->ops.write || now < c->last_ms) return -EINVAL;
    c->last_ms = now;
    return 0;
}
static int read_register(struct vf_hdmi_calibration *c, unsigned offset, uint32_t *value)
{
    int result = c->ops.read(c->context, offset, value);
    return result > 0 ? -EIO : result;
}
static int write_register(struct vf_hdmi_calibration *c, unsigned offset, uint32_t value)
{
    c->modified = 1;
    int result = c->ops.write(c->context, offset, value);
    return result > 0 ? -EIO : result;
}
static int update(struct vf_hdmi_calibration *c, unsigned offset, uint32_t mask, uint32_t value)
{
    uint32_t current;
    int result = read_register(c, offset, &current);
    return result ? result : write_register(c, offset, (current & ~mask) | value);
}
static int failed(struct vf_hdmi_calibration *c, int error)
{
    if (!c->error) c->error = error;
    c->phase = VF_HDMI_CAL_FAILED;
    return c->error;
}
int vf_hdmi_calibration_init(struct vf_hdmi_calibration *c, const struct vf_hdmi_eq_ops *ops,
                              void *context, uint64_t now)
{
    if (!c || !ops || !ops->read || !ops->write) return -EINVAL;
    *c = (struct vf_hdmi_calibration){.ops = *ops, .context = context, .last_ms = now};
    return vf_hdmi_eq_init(&c->equalizer, ops, context, now);
}
int vf_hdmi_calibration_start(struct vf_hdmi_calibration *c, unsigned row, unsigned depth,
                               enum vf_hdmi_eq_profile profile, uint64_t generation, int connected,
                               uint64_t now, uint64_t deadline)
{
    if (!c || !generation || (connected != 0 && connected != 1) || deadline <= now) return -EINVAL;
    struct vf_hdmi_calibration_parameters parameters;
    int result = vf_hdmi_calibration_parameters(row, depth, profile, &parameters);
    if (result) return result;
    if (c->modified) return -EBUSY;
    if (time_step(c, now)) return -EINVAL;
    c->parameters = parameters; c->generation = generation; c->deadline_ms = deadline;
    c->phase = VF_HDMI_CAL_REFERENCE; c->error = 0; c->flush_channel = 0;
    if (!connected) return failed(c, -ENOLINK);
    result = update(c, 0x08, 0x04000000, 0x04000000);
    unsigned reference = parameters.reference_counter;
    if (!result) result = update(c, 0x0c, 0xffff, ((reference & 255) << 8) | (reference >> 8));
    if (result) return failed(c, result);
    c->due_ms = after(now, 5);
    return 0;
}
static int prepare_profile(struct vf_hdmi_calibration *c, uint64_t now)
{
    const struct vf_hdmi_calibration_parameters *p = &c->parameters;
    int result = 0;
    if (p->set_offset_bias) {
        result = update(c, 0x10, 0xf00, p->offset_enable << 11);
        if (!result) result = update(c, 0x14, 0x03030000, (p->bias << 16) | (p->bias << 24));
        if (!result) result = update(c, 0x18, 3, p->bias);
    }
    if (!result) result = update(c, 0x08, 0x00ff0f00, (p->nc << 8) | (p->nc << 16) | (p->nc << 20));
    if (!result) result = write_register(c, 0x2c, 0x01000500);
    if (!result) result = write_register(c, 0x30, p->analog_word);
    if (!result) result = vf_hdmi_eq_start(&c->equalizer, p->profile, p->integration_word,
                                          c->generation, 1, now, c->deadline_ms);
    if (result) return failed(c, result);
    c->phase = VF_HDMI_CAL_EQ;
    c->due_ms = c->equalizer.due_ms;
    return 0;
}
static int pulse_lane(struct vf_hdmi_calibration *c, uint64_t now)
{
    int result = update(c, 0x100, 3, c->flush_channel);
    uint32_t control;
    if (!result) result = read_register(c, 0x104, &control);
    /* 0x801751e4/0x801751e8 set then clear bit 31. Ghidra retains only
     * the final clear; both ordered stores are required by this port. */
    if (!result) result = write_register(c, 0x104, control | 0x80000000U);
    if (!result) result = write_register(c, 0x104, control & ~0x80000000U);
    if (result) return failed(c, result);
    ++c->flush_channel;
    c->phase = VF_HDMI_CAL_FLUSH; c->due_ms = after(now, 60);
    return 0;
}
static int channel_lock(struct vf_hdmi_calibration *c)
{
    uint32_t first, second;
    int result = read_register(c, 0xb4, &first);
    if (!result) result = read_register(c, 0xb8, &second);
    return result ? result : !!((first & (1U << 9)) && (first & (1U << 25)) && (second & (1U << 9)));
}
static int finish(struct vf_hdmi_calibration *c)
{
    /* 0x801748c4 writes intermediate A0/B0 values before final values.
     * The decompiler's simplified expression omits both intermediate stores. */
    int result = write_register(c, 0xa0, 3);
    if (!result) result = write_register(c, 0xb0, 0x80098);
    if (!result) result = write_register(c, 0xa0, 0x83);
    if (!result) result = update(c, 0xac, 0x11000000, 0x11000000);
    if (!result) result = write_register(c, 0xb0, 0x380030);
    if (result) return failed(c, result);
    c->phase = VF_HDMI_CAL_READY;
    return 1;
}
int vf_hdmi_calibration_step(struct vf_hdmi_calibration *c, uint64_t generation, int connected, uint64_t now)
{
    if ((connected != 0 && connected != 1) || time_step(c, now)) return -EINVAL;
    if (c->phase == VF_HDMI_CAL_IDLE) return -EINVAL;
    if (c->phase == VF_HDMI_CAL_FAILED) return c->error;
    if (generation != c->generation) return failed(c, -ESTALE);
    if (!connected) return failed(c, -ENOLINK);
    if (c->phase == VF_HDMI_CAL_READY) return 1;
    if (now >= c->deadline_ms) return failed(c, -ETIMEDOUT);
    if (now < c->due_ms) return 0;
    int result;
    uint32_t value;
    switch (c->phase) {
    case VF_HDMI_CAL_REFERENCE:
        c->phase = VF_HDMI_CAL_STATE;
        c->stage_deadline_ms = after(now, 100);
        /* fall through */
    case VF_HDMI_CAL_STATE:
        if (now >= c->stage_deadline_ms) return failed(c, -ETIMEDOUT);
        result = read_register(c, 0x54, &value);
        if (result) return failed(c, result);
        if ((value >> 28) == 8) return prepare_profile(c, now);
        c->due_ms = after(now, 1);
        return 0;
    case VF_HDMI_CAL_EQ:
        result = vf_hdmi_eq_step(&c->equalizer, generation, connected, now);
        if (result < 0) return failed(c, result);
        if (result == 1) return pulse_lane(c, now);
        c->due_ms = c->equalizer.due_ms;
        return 0;
    case VF_HDMI_CAL_FLUSH:
        if (c->flush_channel < 3) return pulse_lane(c, now);
        c->phase = VF_HDMI_CAL_SETTLE; c->due_ms = after(now, 10);
        return 0;
    case VF_HDMI_CAL_SETTLE:
        c->phase = VF_HDMI_CAL_LOCK; c->stage_deadline_ms = after(now, 1000);
        /* fall through */
    case VF_HDMI_CAL_LOCK:
        if (now >= c->stage_deadline_ms) return failed(c, -ETIMEDOUT);
        result = channel_lock(c);
        if (result < 0) return failed(c, result);
        if (result == 1) return finish(c);
        c->due_ms = after(now, 1);
        return 0;
    default: return failed(c, -EINVAL);
    }
}
int vf_hdmi_calibration_cancel(struct vf_hdmi_calibration *c, uint64_t now)
{
    if (time_step(c, now)) return -EINVAL;
    return c->phase == VF_HDMI_CAL_IDLE ? 0 : failed(c, -ECANCELED);
}
int vf_hdmi_calibration_needs_reset(const struct vf_hdmi_calibration *c)
{
    return c ? c->phase == VF_HDMI_CAL_FAILED && c->modified : -EINVAL;
}
int vf_hdmi_calibration_owner_reset(struct vf_hdmi_calibration *c, uint64_t now)
{
    if (time_step(c, now)) return -EINVAL;
    const struct vf_hdmi_eq_ops ops = c->ops;
    void *context = c->context;
    return vf_hdmi_calibration_init(c, &ops, context, now);
}
