#include "vfhdmi_phy.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

static struct vf_hdmi_rate_result classify(unsigned counter, unsigned depth)
{
    uint16_t samples[VF_HDMI_RATE_SAMPLES];
    struct vf_hdmi_rate_result result;
    for (size_t i = 0; i < VF_HDMI_RATE_SAMPLES; ++i) samples[i] = counter;
    assert(!vf_hdmi_rate_classify(samples, VF_HDMI_RATE_SAMPLES, depth, &result));
    return result;
}

static void status_fields(void)
{
    struct vf_hdmi_phy_registers raw = {0};
    struct vf_hdmi_phy_status state;
    assert(!vf_hdmi_phy_decode(&raw, &state));
    assert(!state.clock_present && !state.channel_lock && !state.clock_matches);
    raw = (struct vf_hdmi_phy_registers){.core_0030 = 1, .core_0418 = 1, .phy_0000 = 2,
        .phy_000c = 0xb801, .phy_0054 = 0x800001b8, .phy_00b4 = (1U << 9) | (1U << 25),
        .phy_00b8 = 1U << 9};
    assert(!vf_hdmi_phy_decode(&raw, &state));
    assert(state.clock_present && state.channel_lock && state.control_pll_lock && state.cea_enabled);
    assert(state.phy_state == 8 && state.measured_counter == 440 && state.programmed_counter == 440);
    assert(state.clock_matches);
    raw.phy_0054 += 5; assert(!vf_hdmi_phy_decode(&raw, &state) && state.clock_matches);
    raw.phy_0054++; assert(!vf_hdmi_phy_decode(&raw, &state) && !state.clock_matches);
    for (unsigned mask = 0; mask < 8; ++mask) {
        raw.phy_00b4 = ((mask & 1U) << 9) | ((mask & 2U) << 24);
        raw.phy_00b8 = (mask & 4U) << 7;
        assert(!vf_hdmi_phy_decode(&raw, &state));
        assert(state.channel_lock == (mask == 7));
    }
    assert(vf_hdmi_phy_decode(NULL, &state) == -EINVAL);
    assert(vf_hdmi_phy_decode(&raw, NULL) == -EINVAL);
}

static void known_depth_and_ambiguity(void)
{
    struct vf_hdmi_rate_result r = classify(440, 8);
    assert(r.state == VF_HDMI_RATE_SELECTED && r.count == 1 && r.selected == 0);
    assert(r.candidates[0].index == 0 && r.candidates[0].nominal_clock_hz == 27000000);
    r = classify(80, 0);
    assert(r.state == VF_HDMI_RATE_AMBIGUOUS && r.selected == -1 && r.count >= 2);
    r = classify(80, 16);
    assert(r.state == VF_HDMI_RATE_SELECTED);
    assert(r.candidates[r.selected].index == 2 && r.candidates[r.selected].scaled_clock_hz == 148500000);
    r = classify(164, 8);
    assert(r.state == VF_HDMI_RATE_AMBIGUOUS && r.selected == -1 && r.count == 2);
    r = classify(63, 8);
    assert(r.state == VF_HDMI_RATE_SELECTED && r.candidates[r.selected].index == 18);
    r = classify(139, 8);
    assert(r.state == VF_HDMI_RATE_SELECTED && r.candidates[r.selected].index == 8);
    assert(r.candidates[r.selected].classification_counter == 139 && r.candidates[r.selected].programmed_counter == 140);
}

static void window_and_argument_bounds(void)
{
    uint16_t samples[VF_HDMI_RATE_SAMPLES];
    struct vf_hdmi_rate_result r, before;
    for (size_t i = 0; i < VF_HDMI_RATE_SAMPLES; ++i) samples[i] = 440 + i % 6;
    assert(!vf_hdmi_rate_classify(samples, VF_HDMI_RATE_SAMPLES, 8, &r));
    assert(r.state == VF_HDMI_RATE_SELECTED && r.minimum == 440 && r.maximum == 445);
    samples[9] = 446;
    assert(!vf_hdmi_rate_classify(samples, VF_HDMI_RATE_SAMPLES, 8, &r));
    assert(r.state == VF_HDMI_RATE_UNSTABLE && !r.count && r.selected == -1);
    r = classify(34, 8); assert(r.state == VF_HDMI_RATE_UNSTABLE);
    r = classify(1000, 8); assert(r.state == VF_HDMI_RATE_UNSUPPORTED);
    memset(&r, 0xa5, sizeof(r)); before = r;
    assert(vf_hdmi_rate_classify(samples, 9, 8, &r) == -EINVAL);
    assert(vf_hdmi_rate_classify(samples, 10, 9, &r) == -EINVAL);
    assert(vf_hdmi_rate_classify(NULL, 10, 8, &r) == -EINVAL);
    assert(!memcmp(&r, &before, sizeof(r)));
}

static void exhaustive_counter_domain(void)
{
    for (unsigned counter = 0; counter <= 65535; ++counter) {
        struct vf_hdmi_rate_result r = classify(counter, 0);
        assert(r.count <= VF_HDMI_RATE_CANDIDATES);
        assert((r.state == VF_HDMI_RATE_SELECTED) == (r.selected >= 0));
        if (r.selected >= 0) assert((unsigned)r.selected < r.count);
        for (unsigned i = 0; i < r.count; ++i) {
            assert(r.candidates[i].index < 21 && r.candidates[i].distance < 5);
            assert(r.candidates[i].scaled_clock_hz && r.candidates[i].scaled_clock_hz <= 594000000);
        }
    }
}

int main(void)
{
    status_fields(); known_depth_and_ambiguity(); window_and_argument_bounds(); exhaustive_counter_domain();
    puts("HDMI PHY: register observables, stable counter windows, depth ambiguity and all 65536 counters passed");
    return 0;
}
