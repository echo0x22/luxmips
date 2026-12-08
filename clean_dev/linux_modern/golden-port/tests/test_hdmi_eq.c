#include "vfhdmi_eq.h"
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "eq_fixture.h"

static void scoring_all_masks(void)
{
    for (unsigned mask = 0; mask < 65536; ++mask) {
        uint32_t raw[3][16]; uint8_t scores[3];
        unsigned best = 0;
        for (unsigned start = 0; start < 16; ++start) {
            unsigned length = 0;
            while (length < 16 && !(mask & (1U << ((start + length) % 16)))) ++length;
            if (length < 16 && length > best) best = length;
        }
        if (best < 4) best = 0;
        for (unsigned channel = 0; channel < 3; ++channel)
            for (unsigned bin = 0; bin < 16; ++bin)
                raw[channel][order[bin]] = mask & (1U << bin) ? 17 : 0;
        assert(!vf_hdmi_eq_score(raw, scores));
        for (unsigned channel = 0; channel < 3; ++channel) assert(scores[channel] == best);
    }
    uint32_t raw[3][16] = {{0}}; uint8_t scores[3] = {41,42,43};
    raw[2][15] = UINT32_MAX;
    assert(vf_hdmi_eq_score(raw, scores) == -ERANGE);
    assert(scores[0] == 41 && scores[1] == 42 && scores[2] == 43);
}
static void profile_acceptance(void)
{
    uint8_t scores[3][32]; struct vf_hdmi_eq_choice choice;
    memset(scores, 4, sizeof(scores));
    scores[0][2] = scores[0][3] = 12; scores[1][9] = 15; scores[2][5] = 8;
    assert(!vf_hdmi_eq_choose(scores, VF_HDMI_EQ_PROFILE_1, &choice));
    assert(choice.accepted && choice.setting[0] == 2 && choice.setting[1] == 9 && choice.setting[2] == 5);
    for (unsigned channel = 0; channel < 3; ++channel) scores[channel][0] = scores[channel][1] = 0;
    assert(!vf_hdmi_eq_choose(scores, VF_HDMI_EQ_PROFILE_1, &choice) && !choice.accepted);
    assert(!vf_hdmi_eq_choose(scores, VF_HDMI_EQ_PROFILE_7, &choice) && choice.accepted);
    memset(scores[1], 0, 8);
    assert(!vf_hdmi_eq_choose(scores, VF_HDMI_EQ_PROFILE_7, &choice) && !choice.accepted);
    memset(scores, 0, sizeof(scores));
    scores[0][31] = scores[1][17] = scores[2][8] = 4;
    assert(!vf_hdmi_eq_choose(scores, VF_HDMI_EQ_PROFILE_15, &choice) && choice.accepted);
    assert(choice.setting[0] == 31 && choice.setting[1] == 17 && choice.setting[2] == 8);
    scores[2][8] = 0;
    assert(!vf_hdmi_eq_choose(scores, VF_HDMI_EQ_PROFILE_10, &choice) && !choice.accepted);
    scores[2][8] = 16; choice.accepted = 71;
    assert(vf_hdmi_eq_choose(scores, VF_HDMI_EQ_PROFILE_10, &choice) == -ERANGE && choice.accepted == 71);
    assert(vf_hdmi_eq_choose(scores, (enum vf_hdmi_eq_profile)3, &choice) == -EINVAL);
}
static void initialize(struct vf_hdmi_eq *eq, struct hardware *h)
{
    const struct vf_hdmi_eq_ops ops = {read_register, write_register};
    hardware_initialize(h);
    assert(!vf_hdmi_eq_init(eq, &ops, h, 0));
}
static int step(struct vf_hdmi_eq *eq, struct hardware *h, unsigned now)
{
    h->reads_in_call = h->writes_in_call = 0;
    int result = vf_hdmi_eq_step(eq, 1, 1, now);
    assert(h->reads_in_call <= 60 && h->writes_in_call <= 11);
    return result;
}
static void acquisition_and_order(void)
{
    const enum vf_hdmi_eq_profile profiles[] = {VF_HDMI_EQ_PROFILE_1,VF_HDMI_EQ_PROFILE_7,
                                              VF_HDMI_EQ_PROFILE_10,VF_HDMI_EQ_PROFILE_15};
    for (unsigned p = 0; p < 4; ++p) {
        struct vf_hdmi_eq eq; struct hardware h; initialize(&eq, &h);
        assert(!vf_hdmi_eq_start(&eq, profiles[p], 2475000, 1, 1, 0, 3000));
        assert(eq.count == (p < 2 ? 10 : 32) && h.trigger_count == 1);
        for (unsigned c = 0; c < 3; ++c) assert(h.integration[c] == 2475000 && setting(&h, c) == 0);
        unsigned reads = h.reads, writes = h.writes;
        assert(!step(&eq, &h, 49) && h.reads == reads && h.writes == writes);
        for (unsigned i = 1; i <= eq.count; ++i) assert(step(&eq, &h, i * 50) == (i == eq.count));
        assert(eq.phase == VF_HDMI_EQ_READY && eq.choice.accepted && h.trigger_count == eq.count);
        for (unsigned c = 0; c < 3; ++c) assert(setting(&h, c) == c + 2 && eq.choice.score[c] == 9);
        assert((h.registers[0x18 / 4] & ~0x00ff0f00U) == (0xabcdeff0 & ~0x00ff0f00U));
        assert((h.registers[0x1c / 4] & ~0x00101010U) == (0xabcdeff0 & ~0x00101010U));
        assert(!vf_hdmi_eq_needs_reset(&eq));
        assert(vf_hdmi_eq_step(&eq, 2, 1, 1700) == -ESTALE && vf_hdmi_eq_needs_reset(&eq));
    }
}
static void deadline_cancel_and_failure(void)
{
    for (unsigned reason = 0; reason < 6; ++reason) {
        struct vf_hdmi_eq eq; struct hardware h; initialize(&eq, &h);
        assert(!vf_hdmi_eq_start(&eq, VF_HDMI_EQ_PROFILE_7, 1, 1, 1, 0, 1000));
        unsigned writes = h.writes;
        int result = reason == 0 ? vf_hdmi_eq_step(&eq, 2, 1, 1) :
                     reason == 1 ? vf_hdmi_eq_step(&eq, 1, 0, 1) :
                     reason == 2 ? vf_hdmi_eq_step(&eq, 1, 1, 1000) :
                     reason == 3 ? vf_hdmi_eq_cancel(&eq, 1) : 0;
        if (reason >= 4) {
            h.all_zero = reason == 4; h.negative_counter = reason == 5;
            for (unsigned now = 50; result >= 0 && now <= 500; now += 50) result = step(&eq, &h, now);
        } else assert(h.writes == writes);
        assert(result == (reason == 0 ? -ESTALE : reason == 1 ? -ENOLINK : reason == 2 ? -ETIMEDOUT :
                          reason == 3 ? -ECANCELED : reason == 4 ? -ENODATA : -ERANGE));
        assert(vf_hdmi_eq_needs_reset(&eq));
        writes = h.writes;
        assert(vf_hdmi_eq_start(&eq, VF_HDMI_EQ_PROFILE_7, 1, 2, 1, 1001, 2000) == -EBUSY);
        assert(vf_hdmi_eq_step(&eq, 1, 1, 1001) == result && h.writes == writes);
        assert(!vf_hdmi_eq_owner_reset(&eq, 1002) && h.writes == writes && !vf_hdmi_eq_needs_reset(&eq));
    }
    struct vf_hdmi_eq eq; struct hardware h; initialize(&eq, &h);
    assert(!vf_hdmi_eq_start(&eq, VF_HDMI_EQ_PROFILE_7, 1, 1, 1, 0, 3000));
    assert(!step(&eq, &h, 1000));
    unsigned reads = h.reads, writes = h.writes;
    assert(!step(&eq, &h, 1049) && h.reads == reads && h.writes == writes);
    assert(!step(&eq, &h, 1050));
    assert(vf_hdmi_eq_step(&eq, 1, 1, 1000) == -EINVAL);
}
static void every_io_failure(void)
{
    struct vf_hdmi_eq eq; struct hardware h; initialize(&eq, &h);
    assert(!vf_hdmi_eq_start(&eq, VF_HDMI_EQ_PROFILE_7, 1, 1, 1, 0, 1000));
    for (unsigned now = 50; now <= 500; now += 50) assert(step(&eq, &h, now) >= 0);
    unsigned reads = h.reads, writes = h.writes;
    for (unsigned write = 0; write < 2; ++write) for (unsigned ordinal = 1; ordinal <= (write ? writes : reads); ++ordinal) {
        initialize(&eq, &h);
        if (write) h.fail_write = ordinal; else h.fail_read = ordinal;
        int result = vf_hdmi_eq_start(&eq, VF_HDMI_EQ_PROFILE_7, 1, 1, 1, 0, 1000);
        for (unsigned now = 50; result >= 0 && now <= 500; now += 50) result = step(&eq, &h, now);
        assert(result == -EIO && eq.phase == VF_HDMI_EQ_FAILED);
        assert(vf_hdmi_eq_needs_reset(&eq) == (h.writes != 0));
        unsigned last_reads = h.reads, last_writes = h.writes;
        assert(vf_hdmi_eq_step(&eq, 1, 1, 501) == -EIO);
        assert(h.reads == last_reads && h.writes == last_writes);
    }
}
int main(void)
{
    scoring_all_masks(); profile_acceptance(); acquisition_and_order();
    deadline_cancel_and_failure(); every_io_failure();
    puts("HDMI EQ: exhaustive windows, bounded three-channel sweep, acceptance and every I/O failure passed");
    return 0;
}
