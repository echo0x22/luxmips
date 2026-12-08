#include "vfhdmi_phy.h"
#include "vfhdmi_calibrate.h"
#include <errno.h>
#include <limits.h>

struct rate_row {
    unsigned classify_counter, program_counter, nominal_hz;
    unsigned analog_word, integration_word, low_i, low_j, high_i, high_j;
};
#include "hdmi_phy_data.inc"

int vf_hdmi_phy_decode(const struct vf_hdmi_phy_registers *raw, struct vf_hdmi_phy_status *status)
{
    if (!raw || !status) return -EINVAL;
    unsigned measured = raw->phy_0054 & 0xffffU;
    unsigned programmed = ((raw->phy_000c >> 8) & 0xffU) | ((raw->phy_000c & 0xffU) << 8);
    unsigned difference = measured > programmed ? measured - programmed : programmed - measured;
    *status = (struct vf_hdmi_phy_status){
        .clock_present = (raw->phy_0000 >> 1) & 1U,
        .channel_lock = !!((raw->phy_00b4 & (1U << 9)) && (raw->phy_00b4 & (1U << 25)) &&
                           (raw->phy_00b8 & (1U << 9))),
        .control_pll_lock = raw->core_0030 & 1U, .cea_enabled = raw->core_0418 & 1U,
        .phy_state = raw->phy_0054 >> 28, .measured_counter = measured, .programmed_counter = programmed,
        .clock_matches = difference < 6 && programmed > 34};
    return 0;
}

int vf_hdmi_rate_classify(const uint16_t *samples, size_t count, unsigned depth_bits,
                          struct vf_hdmi_rate_result *result)
{
    static const unsigned depths[] = {8, 10, 12, 16}, numerator[] = {1, 5, 3, 2}, denominator[] = {1, 4, 2, 1};
    if (!samples || !result || count != VF_HDMI_RATE_SAMPLES ||
        (depth_bits && depth_bits != 8 && depth_bits != 10 && depth_bits != 12 && depth_bits != 16)) return -EINVAL;
    struct vf_hdmi_rate_result parsed = {.state = VF_HDMI_RATE_UNSTABLE, .minimum = UINT16_MAX, .selected = -1};
    for (size_t i = 0; i < count; ++i) {
        if (samples[i] < parsed.minimum) parsed.minimum = samples[i];
        if (samples[i] > parsed.maximum) parsed.maximum = samples[i];
    }
    if (parsed.minimum <= 34 || parsed.maximum - parsed.minimum >= 6) {
        *result = parsed;
        return 0;
    }
    unsigned best_distance = UINT_MAX, closest = 0;
    int best = -1;
    for (unsigned depth = 0; depth < 4; ++depth) {
        if (depth_bits && depth_bits != depths[depth]) continue;
        unsigned scaled = parsed.minimum * numerator[depth] / denominator[depth];
        for (unsigned row = 0; row < sizeof(rate_rows) / sizeof(rate_rows[0]); ++row) {
            const struct rate_row *rate = &rate_rows[row];
            unsigned distance = scaled > rate->classify_counter ? scaled - rate->classify_counter : rate->classify_counter - scaled;
            if (distance >= 5) continue;
            unsigned index = parsed.count++;
            parsed.candidates[index] = (struct vf_hdmi_rate_candidate){
                .index = row, .depth_bits = depths[depth], .classification_counter = rate->classify_counter,
                .programmed_counter = rate->program_counter, .nominal_clock_hz = rate->nominal_hz,
                .scaled_clock_hz = (unsigned)((uint64_t)rate->nominal_hz * numerator[depth] / denominator[depth]),
                .distance = distance};
            if (distance < best_distance) { best = (int)index; best_distance = distance; closest = 1; }
            else if (distance == best_distance) ++closest;
        }
    }
    parsed.state = !parsed.count ? VF_HDMI_RATE_UNSUPPORTED : VF_HDMI_RATE_AMBIGUOUS;
    if (parsed.count == 1 || (depth_bits && closest == 1)) {
        parsed.state = VF_HDMI_RATE_SELECTED;
        parsed.selected = best;
    }
    *result = parsed;
    return 0;
}

const char *vf_hdmi_rate_state_name(enum vf_hdmi_rate_state state)
{
    static const char *const names[] = {"unstable", "unsupported", "ambiguous", "selected"};
    return (unsigned)state < sizeof(names) / sizeof(names[0]) ? names[state] : "invalid";
}

int vf_hdmi_calibration_parameters(unsigned index, unsigned depth, enum vf_hdmi_eq_profile profile,
                                    struct vf_hdmi_calibration_parameters *parameters)
{
    if (!parameters || index >= sizeof(rate_rows) / sizeof(rate_rows[0]) ||
        (depth != 8 && depth != 10 && depth != 12 && depth != 16) ||
        (profile != VF_HDMI_EQ_PROFILE_1 && profile != VF_HDMI_EQ_PROFILE_7 &&
         profile != VF_HDMI_EQ_PROFILE_10 && profile != VF_HDMI_EQ_PROFILE_15)) return -EINVAL;
    const struct rate_row *row = &rate_rows[index];
    unsigned numerator = depth == 10 ? 5 : depth == 12 ? 3 : depth == 16 ? 2 : 1;
    unsigned denominator = depth == 10 ? 4 : depth == 12 ? 2 : 1;
    unsigned reference = row->program_counter * denominator / numerator;
    uint64_t integration = (uint64_t)row->integration_word * numerator / denominator;
    /* These combinations cannot satisfy the proven >34 reference predicate. */
    if (reference <= 34 || reference > UINT16_MAX || !integration || integration > UINT32_MAX) return -ERANGE;
    unsigned i = row->low_i, j = row->low_j;
    if (profile == VF_HDMI_EQ_PROFILE_15) { i = row->high_i; j = row->high_j; }
    if (profile == VF_HDMI_EQ_PROFILE_10) i = j = 2;
    if (i > 15 || j > 15) return -ERANGE;
    *parameters = (struct vf_hdmi_calibration_parameters){
        .row_index = index, .depth_bits = depth, .profile = profile,
        .reference_counter = reference, .integration_word = (uint32_t)integration,
        .analog_word = (row->analog_word & 0xffff00ffU) | (i << 8) | (j << 12),
        .set_offset_bias = profile != VF_HDMI_EQ_PROFILE_1,
        .offset_enable = profile == VF_HDMI_EQ_PROFILE_7, .bias = profile == VF_HDMI_EQ_PROFILE_7 ? 2U : 0U,
        .nc = (unsigned)profile};
    return 0;
}
