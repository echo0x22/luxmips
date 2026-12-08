#ifndef VFHDMI_CALIBRATE_H
#define VFHDMI_CALIBRATE_H
#include "vfhdmi_eq.h"

struct vf_hdmi_calibration_parameters {
    unsigned row_index, depth_bits;
    enum vf_hdmi_eq_profile profile;
    uint32_t reference_counter, integration_word, analog_word;
    unsigned set_offset_bias, offset_enable, bias, nc;
};
/* Derive exact public golden table parameters. Caller must resolve the row and
 * transport depth independently, not choose an ambiguous rate candidate.
 * No register I/O; invalid/unreachable combinations leave output unchanged. */
int vf_hdmi_calibration_parameters(unsigned row_index, unsigned depth_bits, enum vf_hdmi_eq_profile profile,
                                    struct vf_hdmi_calibration_parameters *parameters);

enum vf_hdmi_calibration_phase {
    VF_HDMI_CAL_IDLE, VF_HDMI_CAL_REFERENCE, VF_HDMI_CAL_STATE,
    VF_HDMI_CAL_EQ, VF_HDMI_CAL_FLUSH, VF_HDMI_CAL_SETTLE,
    VF_HDMI_CAL_LOCK, VF_HDMI_CAL_READY, VF_HDMI_CAL_FAILED
};
struct vf_hdmi_calibration {
    struct vf_hdmi_eq_ops ops;
    void *context;
    struct vf_hdmi_eq equalizer;
    struct vf_hdmi_calibration_parameters parameters;
    enum vf_hdmi_calibration_phase phase;
    uint64_t generation, last_ms, due_ms, deadline_ms, stage_deadline_ms;
    unsigned flush_channel, modified;
    int error;
};
/* Fresh storage only. No mapped MMIO or reset implementation is supplied. */
int vf_hdmi_calibration_init(struct vf_hdmi_calibration *calibration, const struct vf_hdmi_eq_ops *ops,
                              void *context, uint64_t now_ms);
/* One explicit analog-profile attempt: reference counter -> PHY state 8 -> EQ
 * -> three lane pulses -> channel lock -> final register sequence. The owner
 * must already reset/initialize the PHY and own clocks, GPIO/HPD and interrupts.
 * Profile 1 preserves baseline offset/bias as golden does; other profiles set
 * them explicitly. connected means source present AND usable clock. */
int vf_hdmi_calibration_start(struct vf_hdmi_calibration *calibration, unsigned row_index, unsigned depth_bits,
                               enum vf_hdmi_eq_profile profile, uint64_t generation, int connected,
                               uint64_t now_ms, uint64_t deadline_ms);
/* 0=waiting, 1=calibration/channel-lock sequence complete, negative=failure.
 * READY is not control-PLL/CEA lock, video timing or capture readiness. */
int vf_hdmi_calibration_step(struct vf_hdmi_calibration *calibration, uint64_t generation,
                              int connected, uint64_t now_ms);
int vf_hdmi_calibration_cancel(struct vf_hdmi_calibration *calibration, uint64_t now_ms);
int vf_hdmi_calibration_needs_reset(const struct vf_hdmi_calibration *calibration);
/* Only after actual exclusive-owner PHY reset/quiescence. No I/O performed. */
int vf_hdmi_calibration_owner_reset(struct vf_hdmi_calibration *calibration, uint64_t now_ms);
#endif
