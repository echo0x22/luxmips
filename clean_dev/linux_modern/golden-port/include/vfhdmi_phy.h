#ifndef VFHDMI_PHY_H
#define VFHDMI_PHY_H
#include <stddef.h>
#include <stdint.h>

#define VF_HDMI_RATE_SAMPLES 10U
#define VF_HDMI_RATE_CANDIDATES 84U

/* Physical core18810000/PHY18814000. Values must be collected by an exclusive
 * driver owner; these pure functions perform no MMIO or initialization. */
struct vf_hdmi_phy_registers {
    uint32_t core_0030, core_0418;
    uint32_t phy_0000, phy_000c, phy_0054, phy_00b4, phy_00b8;
};
struct vf_hdmi_phy_status {
    unsigned clock_present, channel_lock, control_pll_lock, cea_enabled;
    unsigned phy_state, measured_counter, programmed_counter, clock_matches;
};
int vf_hdmi_phy_decode(const struct vf_hdmi_phy_registers *registers,
                        struct vf_hdmi_phy_status *status);

enum vf_hdmi_rate_state {
    VF_HDMI_RATE_UNSTABLE, VF_HDMI_RATE_UNSUPPORTED, VF_HDMI_RATE_AMBIGUOUS,
    VF_HDMI_RATE_SELECTED
};
struct vf_hdmi_rate_candidate {
    unsigned index, depth_bits, classification_counter, programmed_counter;
    unsigned nominal_clock_hz, scaled_clock_hz, distance;
};
struct vf_hdmi_rate_result {
    enum vf_hdmi_rate_state state;
    unsigned minimum, maximum, count;
    int selected;
    struct vf_hdmi_rate_candidate candidates[VF_HDMI_RATE_CANDIDATES];
};

/* Exactly ten 16-bit counter samples from one uninterrupted source generation.
 * depth_bits: 0=unknown, otherwise independently established8/10/12/16
 * transport scaling depth. YUV422 component depth alone is not this value.
 * Unknown depth preserves all hypotheses and selects only a sole candidate.
 * Known depth chooses the unique closest candidate; equal-distance ties stay
 * ambiguous. No data is changed on an invalid argument. No acquired signal,
 * pixel clock, supported video mode or complete PHY lock is inferred. */
int vf_hdmi_rate_classify(const uint16_t *samples, size_t count, unsigned depth_bits,
                          struct vf_hdmi_rate_result *result);
const char *vf_hdmi_rate_state_name(enum vf_hdmi_rate_state state);
#endif
