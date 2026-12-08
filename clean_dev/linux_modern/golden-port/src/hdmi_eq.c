#include "vfhdmi_eq.h"
#include <errno.h>
#include <limits.h>
#include <string.h>

static unsigned profile_count(enum vf_hdmi_eq_profile profile)
{
    if (profile == VF_HDMI_EQ_PROFILE_1 || profile == VF_HDMI_EQ_PROFILE_7) return 10;
    if (profile == VF_HDMI_EQ_PROFILE_10 || profile == VF_HDMI_EQ_PROFILE_15) return 32;
    return 0;
}
int vf_hdmi_eq_score(const uint32_t raw[3][16], uint8_t scores[3])
{
    static const unsigned order[16] = {0,7,13,14,15,1,2,3,4,5,6,8,9,10,11,12};
    if (!raw || !scores) return -EINVAL;
    uint8_t parsed[3] = {0};
    for (unsigned channel = 0; channel < 3; ++channel) {
        unsigned run = 0, best = 0;
        for (unsigned bin = 0; bin < 16; ++bin) if (raw[channel][bin] > INT32_MAX) return -ERANGE;
        for (unsigned bin = 0; bin < 32; ++bin) {
            if (!raw[channel][order[bin % 16]]) ++run;
            else {
                if (run >= 4 && run > best) best = run;
                run = 0;
            }
        }
        parsed[channel] = (uint8_t)best;
    }
    memcpy(scores, parsed, sizeof(parsed));
    return 0;
}
int vf_hdmi_eq_choose(const uint8_t scores[3][32], enum vf_hdmi_eq_profile profile,
                       struct vf_hdmi_eq_choice *choice)
{
    unsigned count = profile_count(profile);
    if (!scores || !choice || !count) return -EINVAL;
    struct vf_hdmi_eq_choice parsed = {.accepted = 1};
    unsigned missing_limit = count == 10 ? 7 : 31, total_missing = 0;
    for (unsigned channel = 0; channel < 3; ++channel) {
        for (unsigned i = 0; i < count; ++i) {
            unsigned score = scores[channel][i];
            if (score > 15 || (score && score < 4)) return -ERANGE;
            if (!score) ++parsed.missing[channel];
            if (score > parsed.score[channel]) { parsed.setting[channel] = i; parsed.score[channel] = score; }
        }
        if (parsed.missing[channel] > missing_limit) parsed.accepted = 0;
        total_missing += parsed.missing[channel];
    }
    if (profile == VF_HDMI_EQ_PROFILE_1 && total_missing > 5) parsed.accepted = 0;
    *choice = parsed;
    return 0;
}
static int time_step(struct vf_hdmi_eq *eq, uint64_t now)
{
    if (!eq || !eq->ops.read || !eq->ops.write || now < eq->last_ms) return -EINVAL;
    eq->last_ms = now;
    return 0;
}
static int read_register(struct vf_hdmi_eq *eq, unsigned offset, uint32_t *value)
{
    int result = eq->ops.read(eq->context, offset, value);
    return result > 0 ? -EIO : result;
}
static int write_register(struct vf_hdmi_eq *eq, unsigned offset, uint32_t value)
{
    eq->modified = 1; /* A failed write can still change hardware. */
    int result = eq->ops.write(eq->context, offset, value);
    return result > 0 ? -EIO : result;
}
static int update(struct vf_hdmi_eq *eq, unsigned offset, uint32_t mask, uint32_t value)
{
    uint32_t current;
    int result = read_register(eq, offset, &current);
    return result ? result : write_register(eq, offset, (current & ~mask) | value);
}
static int failed(struct vf_hdmi_eq *eq, int error)
{
    if (!eq->error) eq->error = error;
    eq->phase = VF_HDMI_EQ_FAILED;
    return eq->error;
}
static int set_settings(struct vf_hdmi_eq *eq, const unsigned settings[3])
{
    static const unsigned high[] = {20,12,4}, low[] = {16,20,8};
    /* Keep the six ordered golden RMW operations; do not collapse latch writes. */
    for (unsigned channel = 0; channel < 3; ++channel) {
        int result = update(eq, 0x1c, 1U << high[channel], (settings[channel] >> 4) << high[channel]);
        if (!result) result = update(eq, 0x18, 15U << low[channel], (settings[channel] & 15U) << low[channel]);
        if (result) return result;
    }
    return 0;
}
static int trigger(struct vf_hdmi_eq *eq, uint64_t now)
{
    const unsigned settings[3] = {eq->index,eq->index,eq->index};
    int result = set_settings(eq, settings);
    uint32_t control;
    if (!result) result = read_register(eq, 0xf0, &control);
    /* Golden 0x80174bbc/0x80174bc4 are two distinct writes. The decompiler
     * collapses them, losing the low-to-high trigger on bits 9..11. */
    if (!result) result = write_register(eq, 0xf0, control & ~0xe00U);
    if (!result) result = write_register(eq, 0xf0, control | 0xe00U);
    if (result) return failed(eq, result);
    eq->due_ms = now > UINT64_MAX - VF_HDMI_EQ_SETTLE_MS ? UINT64_MAX : now + VF_HDMI_EQ_SETTLE_MS;
    eq->phase = VF_HDMI_EQ_WAIT;
    return 0;
}
int vf_hdmi_eq_init(struct vf_hdmi_eq *eq, const struct vf_hdmi_eq_ops *ops, void *context, uint64_t now)
{
    if (!eq || !ops || !ops->read || !ops->write) return -EINVAL;
    *eq = (struct vf_hdmi_eq){.ops = *ops, .context = context, .last_ms = now};
    return 0;
}
int vf_hdmi_eq_start(struct vf_hdmi_eq *eq, enum vf_hdmi_eq_profile profile, uint32_t integration,
                      uint64_t generation, int connected, uint64_t now, uint64_t deadline)
{
    unsigned count = profile_count(profile);
    if (!eq || !count || !integration || !generation || (connected != 0 && connected != 1) || deadline <= now)
        return -EINVAL;
    if (eq->phase == VF_HDMI_EQ_WAIT || eq->modified) return -EBUSY;
    if (time_step(eq, now)) return -EINVAL;
    memset(eq->scores, 0, sizeof(eq->scores));
    eq->choice = (struct vf_hdmi_eq_choice){0};
    eq->generation = generation; eq->deadline_ms = deadline; eq->profile = profile;
    eq->index = 0; eq->count = count; eq->error = 0;
    if (!connected) return failed(eq, -ENOLINK);
    int result = update(eq, 0x34, 0xfff0, 0);
    /* Golden 0x80174a08 initializes all channels before 0x80174b5c writes
     * their integration words. Preserve that ordering. */
    for (unsigned channel = 0; !result && channel < 3; ++channel) {
        result = update(eq, 0x100, 3, channel);
        if (!result) result = update(eq, 0x130, 0xffff, 1);
    }
    for (unsigned channel = 0; !result && channel < 3; ++channel) {
        result = update(eq, 0x100, 3, channel);
        if (!result) result = write_register(eq, 0x108, integration);
    }
    return result ? failed(eq, result) : trigger(eq, now);
}
int vf_hdmi_eq_step(struct vf_hdmi_eq *eq, uint64_t generation, int connected, uint64_t now)
{
    if ((connected != 0 && connected != 1) || time_step(eq, now)) return -EINVAL;
    if (eq->phase == VF_HDMI_EQ_IDLE) return -EINVAL;
    if (eq->phase == VF_HDMI_EQ_FAILED) return eq->error;
    if (generation != eq->generation) return failed(eq, -ESTALE);
    if (!connected) return failed(eq, -ENOLINK);
    if (eq->phase == VF_HDMI_EQ_READY) return 1;
    if (now >= eq->deadline_ms) return failed(eq, -ETIMEDOUT);
    if (now < eq->due_ms) return 0;
    uint32_t raw[3][16]; uint8_t scores[3];
    for (unsigned channel = 0; channel < 3; ++channel) {
        int result = update(eq, 0x100, 3, channel);
        if (result) return failed(eq, result);
        for (unsigned bin = 0; bin < 16; ++bin) {
            result = read_register(eq, 0x140 + 4 * bin, &raw[channel][bin]);
            if (result) return failed(eq, result);
        }
    }
    int result = vf_hdmi_eq_score(raw, scores);
    if (result) return failed(eq, result);
    for (unsigned channel = 0; channel < 3; ++channel) eq->scores[channel][eq->index] = scores[channel];
    if (++eq->index < eq->count) return trigger(eq, now);
    result = vf_hdmi_eq_choose(eq->scores, eq->profile, &eq->choice);
    if (result) return failed(eq, result);
    if (!eq->choice.accepted) return failed(eq, -ENODATA);
    result = set_settings(eq, eq->choice.setting);
    if (result) return failed(eq, result);
    eq->phase = VF_HDMI_EQ_READY;
    return 1;
}
int vf_hdmi_eq_cancel(struct vf_hdmi_eq *eq, uint64_t now)
{
    if (time_step(eq, now)) return -EINVAL;
    return eq->phase == VF_HDMI_EQ_IDLE ? 0 : failed(eq, -ECANCELED);
}
int vf_hdmi_eq_needs_reset(const struct vf_hdmi_eq *eq)
{
    return eq ? eq->phase == VF_HDMI_EQ_FAILED && eq->modified : -EINVAL;
}
int vf_hdmi_eq_owner_reset(struct vf_hdmi_eq *eq, uint64_t now)
{
    if (time_step(eq, now)) return -EINVAL;
    const struct vf_hdmi_eq_ops ops = eq->ops;
    void *context = eq->context;
    return vf_hdmi_eq_init(eq, &ops, context, now);
}
