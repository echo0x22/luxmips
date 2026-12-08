#include "vfhdmi_calibrate.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "eq_fixture.h"

static void initialize(struct vf_hdmi_calibration *c, struct hardware *h)
{
    const struct vf_hdmi_eq_ops ops = {read_register, write_register};
    hardware_initialize(h);
    h->registers[0x54 / 4] = 0x80000050;
    h->registers[0xb4 / 4] = (1U << 9) | (1U << 25);
    h->registers[0xb8 / 4] = 1U << 9;
    assert(!vf_hdmi_calibration_init(c, &ops, h, 0));
}
static void parameters(void)
{
    const enum vf_hdmi_eq_profile profiles[] = {VF_HDMI_EQ_PROFILE_1,VF_HDMI_EQ_PROFILE_7,
                                              VF_HDMI_EQ_PROFILE_10,VF_HDMI_EQ_PROFILE_15};
    const unsigned depths[] = {8,10,12,16};
    unsigned accepted = 0, unreachable = 0;
    for (unsigned row = 0; row < 21; ++row) for (unsigned d = 0; d < 4; ++d) for (unsigned p = 0; p < 4; ++p) {
        struct vf_hdmi_calibration_parameters value = {.row_index = 71};
        int result = vf_hdmi_calibration_parameters(row, depths[d], profiles[p], &value);
        if (result == -ERANGE) { ++unreachable; assert(value.row_index == 71); continue; }
        assert(!result); ++accepted;
        assert(value.reference_counter > 34 && value.reference_counter <= 65535 && value.integration_word);
        assert(value.row_index == row && value.depth_bits == depths[d] && value.profile == profiles[p]);
        assert(value.nc == (unsigned)profiles[p]);
        assert(value.set_offset_bias == (p != 0));
        assert(value.offset_enable == (p == 1) && value.bias == (p == 1 ? 2U : 0U));
    }
    assert(accepted == 312 && unreachable == 24);
    struct vf_hdmi_calibration_parameters value;
    assert(!vf_hdmi_calibration_parameters(3, 10, VF_HDMI_EQ_PROFILE_7, &value));
    assert(value.reference_counter == 64 && value.integration_word == 3093750 && value.analog_word == 0x01071108);
    assert(!vf_hdmi_calibration_parameters(0, 8, VF_HDMI_EQ_PROFILE_1, &value));
    assert(value.reference_counter == 440 && value.analog_word == 0x0107490c);
    assert(vf_hdmi_calibration_parameters(21, 8, VF_HDMI_EQ_PROFILE_1, &value) == -EINVAL);
    assert(vf_hdmi_calibration_parameters(1, 9, VF_HDMI_EQ_PROFILE_1, &value) == -EINVAL);
}
static int step(struct vf_hdmi_calibration *c, struct hardware *h, unsigned now)
{
    h->reads_in_call = h->writes_in_call = 0;
    int result = vf_hdmi_calibration_step(c, 1, 1, now);
    assert(h->reads_in_call <= 59 && h->writes_in_call <= 27);
    return result;
}
static void complete_sequence(void)
{
    const enum vf_hdmi_eq_profile profiles[] = {VF_HDMI_EQ_PROFILE_1,VF_HDMI_EQ_PROFILE_7,
                                              VF_HDMI_EQ_PROFILE_10,VF_HDMI_EQ_PROFILE_15};
    for (unsigned p = 0; p < 4; ++p) {
        struct vf_hdmi_calibration c; struct hardware h; initialize(&c, &h);
        uint32_t offset_before = h.registers[0x10 / 4], bias_before = h.registers[0x14 / 4];
        assert(!vf_hdmi_calibration_start(&c, 3, 10, profiles[p], 1, 1, 0, 4000));
        assert((h.registers[0xc / 4] & 0xffff) == 0x4000);
        unsigned reads = h.reads, writes = h.writes;
        assert(!step(&c, &h, 4) && h.reads == reads && h.writes == writes);
        assert(!step(&c, &h, 5));
        assert(c.phase == VF_HDMI_CAL_EQ && h.trigger_count == 1);
        if (p == 0) assert(h.registers[0x10 / 4] == offset_before && h.registers[0x14 / 4] == bias_before);
        else {
            assert((h.registers[0x10 / 4] & 0xf00) == (p == 1 ? 0x800U : 0U));
            assert((h.registers[0x14 / 4] & 0x03030000U) == (p == 1 ? 0x02020000U : 0U));
        }
        assert(h.registers[0x2c / 4] == 0x01000500 && h.registers[0x30 / 4] == c.parameters.analog_word);
        int result = 0;
        for (unsigned now = 6; result == 0 && now <= 4000; ++now) result = step(&c, &h, now);
        assert(result == 1 && c.phase == VF_HDMI_CAL_READY && h.final_phase == 5);
        assert(c.last_ms == (p < 2 ? 695U : 1795U));
        for (unsigned channel = 0; channel < 3; ++channel) assert(h.flush_count[channel] == 1 && setting(&h, channel) == channel + 2);
        assert(!vf_hdmi_calibration_needs_reset(&c));
        assert(vf_hdmi_calibration_start(&c, 3, 8, profiles[p], 2, 1, 4001, 8000) == -EBUSY);
        assert(vf_hdmi_calibration_cancel(&c, 4001) == -ECANCELED && vf_hdmi_calibration_needs_reset(&c));
    }
}
static void invalidation_in_every_phase(void)
{
    for (enum vf_hdmi_calibration_phase phase = VF_HDMI_CAL_REFERENCE; phase <= VF_HDMI_CAL_READY; ++phase) {
        struct vf_hdmi_calibration c; struct hardware h; initialize(&c, &h);
        if (phase == VF_HDMI_CAL_STATE) h.registers[0x54 / 4] = 0;
        if (phase == VF_HDMI_CAL_LOCK) h.registers[0xb8 / 4] = 0;
        assert(!vf_hdmi_calibration_start(&c, 3, 8, VF_HDMI_EQ_PROFILE_7, 1, 1, 0, 4000));
        unsigned now = 0;
        while (c.phase != phase && now < 4000) assert(step(&c, &h, ++now) >= 0);
        assert(c.phase == phase);
        unsigned reads = h.reads, writes = h.writes;
        assert(vf_hdmi_calibration_step(&c, 2, 1, now + 1) == -ESTALE);
        assert(h.reads == reads && h.writes == writes && vf_hdmi_calibration_needs_reset(&c));
    }
    struct vf_hdmi_calibration c; struct hardware h; initialize(&c, &h);
    assert(vf_hdmi_calibration_start(&c, 21, 8, VF_HDMI_EQ_PROFILE_7, 1, 1, 0, 4000) == -EINVAL);
    assert(vf_hdmi_calibration_start(&c, 4, 10, VF_HDMI_EQ_PROFILE_7, 1, 1, 0, 4000) == -ERANGE);
    assert(!h.reads && !h.writes && c.phase == VF_HDMI_CAL_IDLE);
    assert(vf_hdmi_calibration_start(&c, 3, 8, VF_HDMI_EQ_PROFILE_7, 1, 0, 0, 4000) == -ENOLINK);
    assert(!h.reads && !h.writes && !vf_hdmi_calibration_needs_reset(&c));
    assert(!vf_hdmi_calibration_start(&c, 3, 8, VF_HDMI_EQ_PROFILE_7, 1, 1, 1, 4000));
    assert(vf_hdmi_calibration_step(&c, 1, 1, 0) == -EINVAL);
}
static void deadlines_and_cancellation(void)
{
    for (unsigned reason = 0; reason < 6; ++reason) {
        struct vf_hdmi_calibration c; struct hardware h; initialize(&c, &h);
        if (reason == 0) h.registers[0x54 / 4] = 0;
        if (reason == 1) h.registers[0xb8 / 4] = 0;
        assert(!vf_hdmi_calibration_start(&c, 3, 8, VF_HDMI_EQ_PROFILE_7, 1, 1, 0, reason == 2 ? 10 : 4000));
        int result = 0;
        if (reason <= 2) for (unsigned now = 1; !result && now <= 4000; ++now) result = step(&c, &h, now);
        else if (reason == 3) result = vf_hdmi_calibration_step(&c, 2, 1, 1);
        else if (reason == 4) result = vf_hdmi_calibration_step(&c, 1, 0, 1);
        else result = vf_hdmi_calibration_cancel(&c, 1);
        assert(result == (reason <= 2 ? -ETIMEDOUT : reason == 3 ? -ESTALE : reason == 4 ? -ENOLINK : -ECANCELED));
        assert(vf_hdmi_calibration_needs_reset(&c));
        unsigned reads = h.reads, writes = h.writes;
        assert(vf_hdmi_calibration_step(&c, 1, 1, 4001) == result && h.reads == reads && h.writes == writes);
        assert(!vf_hdmi_calibration_owner_reset(&c, 4002) && h.reads == reads && h.writes == writes);
        assert(c.phase == VF_HDMI_CAL_IDLE && !vf_hdmi_calibration_needs_reset(&c));
    }
}
static void every_io_failure(void)
{
    struct vf_hdmi_calibration c; struct hardware h; initialize(&c, &h);
    assert(!vf_hdmi_calibration_start(&c, 3, 8, VF_HDMI_EQ_PROFILE_7, 1, 1, 0, 4000));
    int result = 0;
    for (unsigned now = 1; !result && now <= 4000; ++now) result = step(&c, &h, now);
    assert(result == 1);
    unsigned reads = h.reads, writes = h.writes;
    for (unsigned write = 0; write < 2; ++write) for (unsigned ordinal = 1; ordinal <= (write ? writes : reads); ++ordinal) {
        initialize(&c, &h);
        if (write) h.fail_write = ordinal; else h.fail_read = ordinal;
        result = vf_hdmi_calibration_start(&c, 3, 8, VF_HDMI_EQ_PROFILE_7, 1, 1, 0, 4000);
        for (unsigned now = 1; !result && now <= 4000; ++now) result = step(&c, &h, now);
        assert(result == -EIO && c.phase == VF_HDMI_CAL_FAILED);
        assert(vf_hdmi_calibration_needs_reset(&c) == (h.writes != 0));
        unsigned last_reads = h.reads, last_writes = h.writes;
        assert(vf_hdmi_calibration_step(&c, 1, 1, 4001) == -EIO);
        assert(h.reads == last_reads && h.writes == last_writes);
    }
}
static void channel_lock_combinations(void)
{
    for (unsigned mask = 0; mask < 8; ++mask) {
        struct vf_hdmi_calibration c; struct hardware h; initialize(&c, &h);
        h.registers[0xb4 / 4] = ((mask & 1U) << 9) | ((mask & 2U) << 24);
        h.registers[0xb8 / 4] = (mask & 4U) << 7;
        assert(!vf_hdmi_calibration_start(&c, 3, 8, VF_HDMI_EQ_PROFILE_7, 1, 1, 0, 4000));
        for (unsigned now = 1; now < 695; ++now) assert(!step(&c, &h, now));
        assert(step(&c, &h, 695) == (mask == 7));
        if (mask != 7) {
            assert(c.phase == VF_HDMI_CAL_LOCK && !h.final_phase);
            h.registers[0xb4 / 4] |= (1U << 9) | (1U << 25); h.registers[0xb8 / 4] |= 1U << 9;
            assert(step(&c, &h, 696) == 1 && h.final_phase == 5);
        }
    }
}
int main(void)
{
    parameters(); complete_sequence(); deadlines_and_cancellation(); invalidation_in_every_phase();
    every_io_failure(); channel_lock_combinations();
    puts("HDMI calibration: table parameters, bounded profile/EQ/lane-pulse/channel-lock sequence and I/O failures passed");
    return 0;
}
