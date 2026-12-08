#ifndef VFHDMI_EQ_H
#define VFHDMI_EQ_H
#include <stdint.h>

#define VF_HDMI_EQ_CHANNELS 3U
#define VF_HDMI_EQ_BINS 16U
#define VF_HDMI_EQ_SETTINGS 32U
#define VF_HDMI_EQ_SETTLE_MS 50U

/* Values identify the four golden analog profiles, not verified cable types. */
enum vf_hdmi_eq_profile {
    VF_HDMI_EQ_PROFILE_1 = 1, VF_HDMI_EQ_PROFILE_7 = 7,
    VF_HDMI_EQ_PROFILE_10 = 10, VF_HDMI_EQ_PROFILE_15 = 15
};
struct vf_hdmi_eq_choice {
    unsigned accepted, setting[3], score[3], missing[3];
};
/* Raw register order 0x140..0x17c; reorders the 16 bins exactly as golden.
 * Rejects signed-negative/overflowed counters transactionally. An all-zero
 * histogram scores zero, as in golden; it is not evidence of an open window. */
int vf_hdmi_eq_score(const uint32_t raw[3][16], uint8_t scores[3]);
/* The profile selects 10 or 32 entries per channel. Ties retain the first
 * setting. Returns zero for a valid decision, even when accepted is false. */
int vf_hdmi_eq_choose(const uint8_t scores[3][32], enum vf_hdmi_eq_profile profile,
                       struct vf_hdmi_eq_choice *choice);

struct vf_hdmi_eq_ops {
    /* PHY 0x18814000-relative, 32-bit accesses only. Bounded/nonblocking,
     * zero on completed operation or negative errno. */
    int (*read)(void *context, unsigned offset, uint32_t *value);
    int (*write)(void *context, unsigned offset, uint32_t value);
};
enum vf_hdmi_eq_phase { VF_HDMI_EQ_IDLE, VF_HDMI_EQ_WAIT, VF_HDMI_EQ_READY, VF_HDMI_EQ_FAILED };
struct vf_hdmi_eq {
    struct vf_hdmi_eq_ops ops;
    void *context;
    enum vf_hdmi_eq_phase phase;
    enum vf_hdmi_eq_profile profile;
    uint64_t generation, last_ms, due_ms, deadline_ms;
    uint8_t scores[3][32];
    struct vf_hdmi_eq_choice choice;
    unsigned index, count, modified;
    int error;
};
/* Initialize fresh storage only, never over an active/modified PHY owner. */
int vf_hdmi_eq_init(struct vf_hdmi_eq *equalizer, const struct vf_hdmi_eq_ops *ops,
                     void *context, uint64_t now_ms);
/* The exclusive PHY owner must already establish the analog profile, reference
 * clock and integration word. This operation initializes/sweeps the measurement
 * block and applies the chosen per-channel settings only after acceptance.
 * connected means source present AND usable clock, independently observed.
 * No reset, HPD, key load, audio route or full PHY lock is supplied here. */
int vf_hdmi_eq_start(struct vf_hdmi_eq *equalizer, enum vf_hdmi_eq_profile profile,
                      uint32_t integration_word, uint64_t generation, int connected,
                      uint64_t now_ms, uint64_t deadline_ms);
/* 0=waiting; 1=accepted settings programmed; negative=failure. At most one
 * 50-ms measurement completes per call, with fixed bounded register work.
 * Failure after hardware mutation requires actual owner reset/quiescence,
 * not blind restoration of analog/measurement control registers. */
int vf_hdmi_eq_step(struct vf_hdmi_eq *equalizer, uint64_t generation, int connected, uint64_t now_ms);
int vf_hdmi_eq_cancel(struct vf_hdmi_eq *equalizer, uint64_t now_ms);
int vf_hdmi_eq_needs_reset(const struct vf_hdmi_eq *equalizer);
/* External assertion: the exclusive owner really reset/quiesced the PHY. */
int vf_hdmi_eq_owner_reset(struct vf_hdmi_eq *equalizer, uint64_t now_ms);
#endif
