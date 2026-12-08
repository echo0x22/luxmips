#ifndef VFHDMI_MEASURE_H
#define VFHDMI_MEASURE_H
#include <stdint.h>

#define VF_HDMI_MEASURE_SETTLE_MS 100U
enum vf_hdmi_measure_phase {
    VF_HDMI_MEASURE_IDLE, VF_HDMI_MEASURE_HSYNC, VF_HDMI_MEASURE_HACTIVE,
    VF_HDMI_MEASURE_VSYNC, VF_HDMI_MEASURE_VSTART,
    VF_HDMI_MEASURE_READY, VF_HDMI_MEASURE_FAILED
};
struct vf_hdmi_measure_ops {
    /* Core18810000-relative offsets. read width is2 or4; writes are32-bit.
     * Callbacks must be bounded/nonblocking and return0 or negative errno. */
    int (*read)(void *context, unsigned offset, unsigned width, uint32_t *value);
    int (*write)(void *context, unsigned offset, uint32_t value);
};
struct vf_hdmi_measure_result {
    unsigned h_total, h_sync, h_start, h_active;
    unsigned v_total, v_sync, v_start, v_active;
    unsigned interlaced, transport_depth_bits;
};
struct vf_hdmi_measure {
    struct vf_hdmi_measure_ops ops;
    void *context;
    enum vf_hdmi_measure_phase phase;
    struct vf_hdmi_measure_result result;
    uint64_t generation, last_ms, due_ms, deadline_ms;
    uint32_t original_h, original_v;
    uint32_t baseline[4];
    unsigned owns_h, owns_v;
    int error, restore_error;
};

/* Initialize fresh storage only. This core neither acquires a lock nor enables
 * a PHY. Its caller must own measurement selectors exclusively and report
 * source-generation/lock changes while measurement interrupts are coordinated.
 * It never masks/acknowledges interrupts, toggles HPD or loads key material. */
int vf_hdmi_measure_init(struct vf_hdmi_measure *measure, const struct vf_hdmi_measure_ops *ops,
                         void *context, uint64_t now_ms);
/* depth is independently established transport scaling8/10/12/16, not YUV422
 * component depth. Preserve original100-ms waits; deadline must be future. */
int vf_hdmi_measure_start(struct vf_hdmi_measure *measure, uint64_t generation,
                          unsigned depth_bits, int locked, uint64_t now_ms, uint64_t deadline_ms);
/*0=waiting,1=complete,negative=failure. Result is valid only in READY.
 * Source change/unlock/timeouts restore owned selector bits. Failed restore
 * retains ownership; subsequent step performs no automatic retry. */
int vf_hdmi_measure_step(struct vf_hdmi_measure *measure, uint64_t generation, int locked, uint64_t now_ms);
/* Explicit bounded restoration attempt. Does not clear retained errors. */
int vf_hdmi_measure_cancel(struct vf_hdmi_measure *measure, uint64_t now_ms);
int vf_hdmi_measure_needs_restore(const struct vf_hdmi_measure *measure);
/* Only after the exclusive driver owner actually resets/quiesces the hardware.
 * Clears stale restoration obligations without writing old register values. */
int vf_hdmi_measure_owner_reset(struct vf_hdmi_measure *measure, uint64_t now_ms);
#endif
