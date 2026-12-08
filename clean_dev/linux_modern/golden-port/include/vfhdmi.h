#ifndef VFHDMI_H
#define VFHDMI_H
#include <stdint.h>

struct vf_hdmi;
enum vf_hdmi_phase {
    VF_HDMI_OFF, VF_HDMI_MUTING, VF_HDMI_STOPPING, VF_HDMI_PROBING,
    VF_HDMI_NO_SIGNAL, VF_HDMI_STARTING, VF_HDMI_WAIT_FRAME,
    VF_HDMI_UNMUTING, VF_HDMI_PLAYING, VF_HDMI_DRAINING, VF_HDMI_FAILED
};
enum vf_hdmi_operation {
    VF_HDMI_OP_NONE, VF_HDMI_OP_MUTE, VF_HDMI_OP_STOP,
    VF_HDMI_OP_PROBE, VF_HDMI_OP_START, VF_HDMI_OP_UNMUTE
};
enum vf_hdmi_failure {
    VF_HDMI_FAILURE_NONE, VF_HDMI_FAILURE_AUDIO, VF_HDMI_FAILURE_STOP,
    VF_HDMI_FAILURE_PROBE, VF_HDMI_FAILURE_START, VF_HDMI_FAILURE_PRESENT,
    VF_HDMI_FAILURE_OPERATION_TIMEOUT, VF_HDMI_FAILURE_FRAME_TIMEOUT,
    VF_HDMI_FAILURE_STOP_TIMEOUT, VF_HDMI_FAILURE_EXTERNAL, VF_HDMI_FAILURE_COUNTER
};
struct vf_hdmi_config {
    unsigned operation_timeout_ms, stop_timeout_ms, first_frame_timeout_ms;
    unsigned probe_interval_ms, stop_retry_ms;
    /* Zero means video-only. The capture backend must not enable any audio
     * route, and no mute/unmute command or audio-confirmation claim is made. */
    int audio_enabled;
};
struct vf_hdmi_action {
    enum vf_hdmi_operation operation;
    uint64_t generation, sequence, deadline_ms;
};
struct vf_hdmi_snapshot {
    enum vf_hdmi_phase phase;
    enum vf_hdmi_failure failure;
    uint64_t generation, active_generation;
    int requested_on, capture_maybe_active, audio_enabled, audio_muted;
    int first_frame_presented, backend_error, cleanup_error;
    int pending, pending_expired;
    struct vf_hdmi_action action;
};

/* Single event-loop owner; all time arguments are monotonic milliseconds.
 * The core schedules actions but performs no I/O. Each returned action remains
 * owned until its exact token receives a terminal completion. Accepted/queued
 * backend requests are not completion. Neither audio completion nor PLAYING
 * proves acoustic output or a physical panel result. */
void vf_hdmi_config_default(struct vf_hdmi_config *config);
int vf_hdmi_create(struct vf_hdmi **hdmi, const struct vf_hdmi_config *config, uint64_t now);
int vf_hdmi_request(struct vf_hdmi *hdmi, int enabled, uint64_t now, uint64_t *generation);
int vf_hdmi_tick(struct vf_hdmi *hdmi, uint64_t now);
int vf_hdmi_next(struct vf_hdmi *hdmi, uint64_t now, struct vf_hdmi_action *action);
/* PROBE: 0=locked, -ENOLINK/-ENOLCK=no signal, other negative errors=failure.
 * STOP -EBUSY is retried for a bounded interval to let borrowed frames drain.
 * Duplicate/foreign tokens return0. A recognized terminal completion returns1,
 * including a late completion used solely to finish cleanup. */
int vf_hdmi_complete(struct vf_hdmi *hdmi, const struct vf_hdmi_action *action,
                     int result, uint64_t now);
int vf_hdmi_presented(struct vf_hdmi *hdmi, uint64_t generation, int result, uint64_t now);
int vf_hdmi_changed(struct vf_hdmi *hdmi, uint64_t generation, uint64_t now);
int vf_hdmi_fault(struct vf_hdmi *hdmi, uint64_t generation, int error, uint64_t now);
int vf_hdmi_snapshot(const struct vf_hdmi *hdmi, struct vf_hdmi_snapshot *snapshot);
/* Only call after the backend has closed/drained all operations and frame
 * leases; this is an external ownership assertion, never an automatic timeout
 * shortcut. It makes no audio-mute claim. */
int vf_hdmi_backend_quiesced(struct vf_hdmi *hdmi, uint64_t now);
int vf_hdmi_destroy(struct vf_hdmi **hdmi);
const char *vf_hdmi_phase_name(enum vf_hdmi_phase phase);
const char *vf_hdmi_failure_name(enum vf_hdmi_failure failure);
#endif
