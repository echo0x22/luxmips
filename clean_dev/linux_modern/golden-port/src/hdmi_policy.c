#include "vfhdmi.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

struct vf_hdmi {
    struct vf_hdmi_config config;
    struct vf_hdmi_snapshot state;
    uint64_t last_time, sequence, due, stop_deadline, frame_deadline;
};

static uint64_t after(uint64_t now, unsigned delay)
{
    return UINT64_MAX - now < delay ? UINT64_MAX : now + delay;
}

static int clock_step(struct vf_hdmi *hdmi, uint64_t now)
{
    if (!hdmi || now < hdmi->last_time) return -EINVAL;
    hdmi->last_time = now;
    return 0;
}

static void failure(struct vf_hdmi *hdmi, enum vf_hdmi_failure kind, int error)
{
    if (!hdmi->state.failure) {
        hdmi->state.failure = kind;
        hdmi->state.backend_error = error;
    } else hdmi->state.cleanup_error = error;
}

static int generation_next(struct vf_hdmi *hdmi)
{
    if (hdmi->state.generation == UINT64_MAX) return -EOVERFLOW;
    ++hdmi->state.generation;
    return 0;
}

static void stopping(struct vf_hdmi *hdmi, uint64_t now)
{
    hdmi->state.phase = VF_HDMI_STOPPING;
    hdmi->stop_deadline = after(now, hdmi->config.stop_timeout_ms);
    hdmi->due = now;
}

static void transition(struct vf_hdmi *hdmi, uint64_t now)
{
    hdmi->state.first_frame_presented = 0;
    if (hdmi->config.audio_enabled && hdmi->state.audio_muted != 1) {
        hdmi->state.phase = VF_HDMI_MUTING;
        hdmi->due = now;
    } else stopping(hdmi, now);
}

static void abort_request(struct vf_hdmi *hdmi, enum vf_hdmi_failure kind, int error, uint64_t now)
{
    failure(hdmi, kind, error);
    hdmi->state.requested_on = 0;
    hdmi->state.first_frame_presented = 0;
    if (generation_next(hdmi)) failure(hdmi, VF_HDMI_FAILURE_COUNTER, -EOVERFLOW);
    if (hdmi->state.pending) hdmi->state.phase = VF_HDMI_DRAINING;
    else transition(hdmi, now);
}

static void advance(struct vf_hdmi *hdmi, uint64_t now)
{
    if (hdmi->state.pending) {
        if (!hdmi->state.pending_expired && now >= hdmi->state.action.deadline_ms) {
            abort_request(hdmi, VF_HDMI_FAILURE_OPERATION_TIMEOUT, -ETIMEDOUT, now);
            hdmi->state.pending_expired = 1;
            hdmi->state.phase = VF_HDMI_FAILED;
        }
        return;
    }
    if (hdmi->state.phase == VF_HDMI_STOPPING && now >= hdmi->stop_deadline) {
        failure(hdmi, VF_HDMI_FAILURE_STOP_TIMEOUT, -ETIMEDOUT);
        hdmi->state.requested_on = 0;
        hdmi->state.phase = VF_HDMI_FAILED;
    } else if (hdmi->state.phase == VF_HDMI_WAIT_FRAME && now >= hdmi->frame_deadline) {
        abort_request(hdmi, VF_HDMI_FAILURE_FRAME_TIMEOUT, -ETIMEDOUT, now);
    } else if (hdmi->state.phase == VF_HDMI_NO_SIGNAL && now >= hdmi->due) {
        hdmi->state.phase = VF_HDMI_PROBING;
    }
}

void vf_hdmi_config_default(struct vf_hdmi_config *config)
{
    if (config) *config = (struct vf_hdmi_config){.operation_timeout_ms = 1000,
        .stop_timeout_ms = 1000, .first_frame_timeout_ms = 3000,
        .probe_interval_ms = 250, .stop_retry_ms = 10, .audio_enabled = 0};
}

int vf_hdmi_create(struct vf_hdmi **output, const struct vf_hdmi_config *config, uint64_t now)
{
    if (!output || !config || !config->operation_timeout_ms || config->operation_timeout_ms > 60000 ||
        !config->stop_timeout_ms || config->stop_timeout_ms > 60000 ||
        !config->first_frame_timeout_ms || config->first_frame_timeout_ms > 60000 ||
        config->probe_interval_ms < 10 || config->probe_interval_ms > 10000 ||
        !config->stop_retry_ms || config->stop_retry_ms > config->stop_timeout_ms ||
        (config->audio_enabled != 0 && config->audio_enabled != 1)) return -EINVAL;
    *output = calloc(1, sizeof(**output));
    if (!*output) return -ENOMEM;
    (*output)->config = *config;
    (*output)->last_time = now;
    (*output)->state.phase = VF_HDMI_OFF;
    (*output)->state.audio_enabled = config->audio_enabled;
    (*output)->state.audio_muted = -1;
    return 0;
}

int vf_hdmi_request(struct vf_hdmi *hdmi, int enabled, uint64_t now, uint64_t *generation)
{
    if ((enabled != 0 && enabled != 1) || clock_step(hdmi, now)) return -EINVAL;
    advance(hdmi, now);
    if (enabled == hdmi->state.requested_on && !hdmi->state.failure &&
        hdmi->state.phase != VF_HDMI_FAILED &&
        (enabled || hdmi->state.phase != VF_HDMI_OFF ||
                    (!hdmi->state.capture_maybe_active && !hdmi->state.pending &&
                     (!hdmi->config.audio_enabled || hdmi->state.audio_muted == 1)))) {
        if (generation) *generation = hdmi->state.generation;
        return 0;
    }
    if (generation_next(hdmi)) return -EOVERFLOW;
    hdmi->state.requested_on = enabled;
    hdmi->state.failure = VF_HDMI_FAILURE_NONE;
    hdmi->state.backend_error = hdmi->state.cleanup_error = 0;
    hdmi->state.first_frame_presented = 0;
    if (hdmi->state.pending) hdmi->state.phase = VF_HDMI_DRAINING;
    else transition(hdmi, now);
    if (generation) *generation = hdmi->state.generation;
    return 0;
}

int vf_hdmi_tick(struct vf_hdmi *hdmi, uint64_t now)
{
    if (clock_step(hdmi, now)) return -EINVAL;
    advance(hdmi, now);
    return 0;
}

int vf_hdmi_next(struct vf_hdmi *hdmi, uint64_t now, struct vf_hdmi_action *action)
{
    enum vf_hdmi_operation operation;
    if (!action || clock_step(hdmi, now)) return -EINVAL;
    memset(action, 0, sizeof(*action));
    advance(hdmi, now);
    if (hdmi->state.pending || now < hdmi->due) return 0;
    switch (hdmi->state.phase) {
    case VF_HDMI_MUTING: operation = VF_HDMI_OP_MUTE; break;
    case VF_HDMI_STOPPING: operation = VF_HDMI_OP_STOP; break;
    case VF_HDMI_PROBING: operation = VF_HDMI_OP_PROBE; break;
    case VF_HDMI_STARTING: operation = VF_HDMI_OP_START; break;
    case VF_HDMI_UNMUTING: operation = VF_HDMI_OP_UNMUTE; break;
    default: return 0;
    }
    if (hdmi->sequence == UINT64_MAX) {
        failure(hdmi, VF_HDMI_FAILURE_COUNTER, -EOVERFLOW);
        hdmi->state.requested_on = 0;
        hdmi->state.phase = VF_HDMI_FAILED;
        return -EOVERFLOW;
    }
    *action = (struct vf_hdmi_action){.operation = operation, .generation = hdmi->state.generation,
        .sequence = ++hdmi->sequence, .deadline_ms = after(now, hdmi->config.operation_timeout_ms)};
    if (operation == VF_HDMI_OP_STOP && action->deadline_ms > hdmi->stop_deadline)
        action->deadline_ms = hdmi->stop_deadline;
    if (operation == VF_HDMI_OP_START) {
        /* An unsuccessful or timed-out start may still own kernel resources. */
        hdmi->state.capture_maybe_active = 1;
        hdmi->state.active_generation = action->generation;
    }
    if (operation == VF_HDMI_OP_UNMUTE) hdmi->state.audio_muted = -1;
    hdmi->state.action = *action;
    hdmi->state.pending = 1;
    hdmi->state.pending_expired = 0;
    return 1;
}

int vf_hdmi_complete(struct vf_hdmi *hdmi, const struct vf_hdmi_action *action,
                     int result, uint64_t now)
{
    int superseded;
    if (!action || result > 0 || clock_step(hdmi, now)) return -EINVAL;
    advance(hdmi, now);
    if (!hdmi->state.pending || action->sequence != hdmi->state.action.sequence ||
        action->generation != hdmi->state.action.generation || action->operation != hdmi->state.action.operation)
        return 0;
    superseded = action->generation != hdmi->state.generation || hdmi->state.pending_expired;
    hdmi->state.pending = hdmi->state.pending_expired = 0;
    memset(&hdmi->state.action, 0, sizeof(hdmi->state.action));
    if (action->operation == VF_HDMI_OP_MUTE) hdmi->state.audio_muted = result ? -1 : 1;
    if (action->operation == VF_HDMI_OP_UNMUTE) hdmi->state.audio_muted = result ? -1 : 0;
    if (action->operation == VF_HDMI_OP_STOP && !result) {
        hdmi->state.capture_maybe_active = 0;
        hdmi->state.active_generation = 0;
    }
    if (superseded) {
        /* A timed-out mute whose terminal result failed is not retried on a
         * possibly poisoned audio link. Release video resources instead. An
         * explicit newer request clears failure and can start a fresh attempt. */
        if (action->operation == VF_HDMI_OP_MUTE && result && hdmi->state.failure) {
            failure(hdmi, VF_HDMI_FAILURE_AUDIO, result);
            stopping(hdmi, now);
        } else transition(hdmi, now);
        return 1;
    }
    switch (action->operation) {
    case VF_HDMI_OP_MUTE:
        if (result) {
            failure(hdmi, VF_HDMI_FAILURE_AUDIO, result);
            hdmi->state.requested_on = 0;
        }
        stopping(hdmi, now);
        break;
    case VF_HDMI_OP_STOP:
        if (result == -EBUSY) {
            hdmi->state.phase = VF_HDMI_STOPPING;
            hdmi->due = after(now, hdmi->config.stop_retry_ms);
            advance(hdmi, now);
        } else if (result) {
            failure(hdmi, VF_HDMI_FAILURE_STOP, result);
            hdmi->state.requested_on = 0;
            hdmi->state.phase = VF_HDMI_FAILED;
        } else if (hdmi->state.failure) hdmi->state.phase = VF_HDMI_FAILED;
        else if (!hdmi->state.requested_on) hdmi->state.phase = VF_HDMI_OFF;
        else { hdmi->state.phase = VF_HDMI_PROBING; hdmi->due = now; }
        break;
    case VF_HDMI_OP_PROBE:
        if (result == -ENOLINK || result == -ENOLCK) {
            hdmi->state.phase = VF_HDMI_NO_SIGNAL;
            hdmi->due = after(now, hdmi->config.probe_interval_ms);
        } else if (result) {
            abort_request(hdmi, VF_HDMI_FAILURE_PROBE, result, now);
        } else { hdmi->state.phase = VF_HDMI_STARTING; hdmi->due = now; }
        break;
    case VF_HDMI_OP_START:
        if (result) abort_request(hdmi, VF_HDMI_FAILURE_START, result, now);
        else {
            hdmi->state.phase = VF_HDMI_WAIT_FRAME;
            hdmi->frame_deadline = after(now, hdmi->config.first_frame_timeout_ms);
        }
        break;
    case VF_HDMI_OP_UNMUTE:
        if (result) abort_request(hdmi, VF_HDMI_FAILURE_AUDIO, result, now);
        else hdmi->state.phase = VF_HDMI_PLAYING;
        break;
    default: return -EINVAL;
    }
    return 1;
}

int vf_hdmi_presented(struct vf_hdmi *hdmi, uint64_t generation, int result, uint64_t now)
{
    if (result > 0 || clock_step(hdmi, now)) return -EINVAL;
    advance(hdmi, now);
    if (generation != hdmi->state.generation || generation != hdmi->state.active_generation ||
        hdmi->state.phase != VF_HDMI_WAIT_FRAME || !hdmi->state.requested_on) return 0;
    if (result) abort_request(hdmi, VF_HDMI_FAILURE_PRESENT, result, now);
    else {
        hdmi->state.first_frame_presented = 1;
        hdmi->state.phase = hdmi->config.audio_enabled ? VF_HDMI_UNMUTING : VF_HDMI_PLAYING;
        hdmi->due = now;
    }
    return 1;
}

int vf_hdmi_changed(struct vf_hdmi *hdmi, uint64_t generation, uint64_t now)
{
    if (clock_step(hdmi, now)) return -EINVAL;
    advance(hdmi, now);
    if (generation != hdmi->state.generation || !hdmi->state.requested_on) return 0;
    if (hdmi->state.phase == VF_HDMI_NO_SIGNAL && !hdmi->state.pending) {
        hdmi->state.phase = VF_HDMI_PROBING; hdmi->due = now;
        return 1;
    }
    if (generation_next(hdmi)) return -EOVERFLOW;
    hdmi->state.first_frame_presented = 0;
    if (hdmi->state.pending) hdmi->state.phase = VF_HDMI_DRAINING;
    else transition(hdmi, now);
    return 1;
}

int vf_hdmi_fault(struct vf_hdmi *hdmi, uint64_t generation, int error, uint64_t now)
{
    if (error >= 0 || clock_step(hdmi, now)) return -EINVAL;
    advance(hdmi, now);
    if (generation != hdmi->state.generation) return 0;
    abort_request(hdmi, VF_HDMI_FAILURE_EXTERNAL, error, now);
    return 1;
}

int vf_hdmi_snapshot(const struct vf_hdmi *hdmi, struct vf_hdmi_snapshot *snapshot)
{
    if (!hdmi || !snapshot) return -EINVAL;
    *snapshot = hdmi->state;
    return 0;
}

int vf_hdmi_backend_quiesced(struct vf_hdmi *hdmi, uint64_t now)
{
    if (clock_step(hdmi, now)) return -EINVAL;
    int overflow = generation_next(hdmi);
    if (overflow) failure(hdmi, VF_HDMI_FAILURE_COUNTER, overflow);
    hdmi->state.pending = hdmi->state.pending_expired = 0;
    hdmi->state.requested_on = hdmi->state.capture_maybe_active = 0;
    hdmi->state.active_generation = 0;
    hdmi->state.audio_muted = -1;
    hdmi->state.first_frame_presented = 0;
    memset(&hdmi->state.action, 0, sizeof(hdmi->state.action));
    hdmi->state.phase = hdmi->state.failure ? VF_HDMI_FAILED : VF_HDMI_OFF;
    return overflow;
}

int vf_hdmi_destroy(struct vf_hdmi **pointer)
{
    if (!pointer || !*pointer) return 0;
    if ((*pointer)->state.pending || (*pointer)->state.capture_maybe_active) return -EBUSY;
    free(*pointer); *pointer = NULL;
    return 0;
}

const char *vf_hdmi_phase_name(enum vf_hdmi_phase phase)
{
    static const char *const names[] = {"off", "muting", "stopping", "probing", "no_signal", "starting",
        "waiting_for_frame", "unmuting", "playing", "draining", "failed"};
    return (unsigned)phase < sizeof(names) / sizeof(names[0]) ? names[phase] : "invalid";
}

const char *vf_hdmi_failure_name(enum vf_hdmi_failure failure_kind)
{
    static const char *const names[] = {"none", "audio", "stop", "probe", "start", "present",
        "operation_timeout", "frame_timeout", "stop_timeout", "external", "counter_exhausted"};
    return (unsigned)failure_kind < sizeof(names) / sizeof(names[0]) ? names[failure_kind] : "invalid";
}
