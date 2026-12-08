#ifndef VFHDMI_CAPTURE_H
#define VFHDMI_CAPTURE_H
#include "vfcapture.h"
#include "vfhdmi.h"

struct vf_hdmi_capture;
struct vf_hdmi_clock {
    void *context;
    uint64_t (*milliseconds)(void *context);
};
struct vf_hdmi_delivery {
    struct vf_capture_frame frame;
    uint64_t source_generation;
};
enum vf_hdmi_output_kind { VF_HDMI_OUTPUT_NONE, VF_HDMI_OUTPUT_FRAME, VF_HDMI_OUTPUT_AUDIO };
struct vf_hdmi_output {
    enum vf_hdmi_output_kind kind;
    struct vf_hdmi_delivery delivery;
    struct vf_hdmi_action audio;
};

/* Requires an idle, unborrowed capture; consumes *capture on success only.
 * A null clock selects CLOCK_MONOTONIC.
 * The adapter uses real vfcapture operations, never fabricated video success.
 * Four operations at most per step; poll is nonblocking. Kernel ioctl latency
 * itself depends on the real driver and is checked after each operation. */
int vf_hdmi_capture_create(struct vf_hdmi_capture **hdmi, struct vf_capture **capture,
                           const struct vf_hdmi_config *config, uint32_t fourcc,
                           const struct vf_hdmi_clock *clock);
int vf_hdmi_capture_request(struct vf_hdmi_capture *hdmi, int enabled, uint64_t *generation);
int vf_hdmi_capture_step(struct vf_hdmi_capture *hdmi, struct vf_hdmi_output *output);
int vf_hdmi_capture_audio_complete(struct vf_hdmi_capture *hdmi,
                                   const struct vf_hdmi_action *action, int result);
/* One outstanding frame maximum. presentation: 0=not shown, 1=shown, negative
 * errno=display failure. Releases the real V4L2 lease before reporting shown.
 * Stale delivery tokens cannot release a newer frame using the same slot. */
int vf_hdmi_capture_release(struct vf_hdmi_capture *hdmi,
                            const struct vf_hdmi_delivery *delivery, int presentation);
int vf_hdmi_capture_snapshot(const struct vf_hdmi_capture *hdmi, struct vf_hdmi_snapshot *snapshot);
/* Request off and finish outstanding audio/renderer callbacks first. A failed
 * stop may be destroyed by closing the fd; active/borrowed/pending use is EBUSY. */
int vf_hdmi_capture_destroy(struct vf_hdmi_capture **hdmi);
#endif
