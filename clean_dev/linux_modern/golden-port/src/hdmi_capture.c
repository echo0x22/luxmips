#define _POSIX_C_SOURCE 200809L
#include "vfhdmi_capture.h"
#include <errno.h>
#include <linux/videodev2.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct vf_hdmi_capture {
    struct vf_capture *capture;
    struct vf_hdmi *policy;
    struct vf_capture_caps caps;
    struct vf_hdmi_clock clock;
    struct vf_hdmi_delivery held;
    uint64_t stream_generation;
    uint32_t fourcc;
    int running, borrowed;
};

static uint64_t monotonic_ms(void *context)
{
    struct timespec now;
    (void)context;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return 0;
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}

static uint64_t now_ms(struct vf_hdmi_capture *hdmi)
{
    return hdmi->clock.milliseconds(hdmi->clock.context);
}

static int probe(struct vf_hdmi_capture *hdmi)
{
    int result = vf_capture_probe(hdmi->capture, &hdmi->caps);
    if (result) return result;
    if (!hdmi->caps.digital_timings) return -ENOTSUP;
    if (!hdmi->caps.signal_locked) return hdmi->caps.signal_error ? hdmi->caps.signal_error : -ENOLINK;
    return 0;
}

int vf_hdmi_capture_create(struct vf_hdmi_capture **output, struct vf_capture **capture,
                           const struct vf_hdmi_config *config, uint32_t fourcc,
                           const struct vf_hdmi_clock *clock)
{
    if (!output || !capture || !*capture || !config || (clock && !clock->milliseconds)) return -EINVAL;
    *output = NULL;
    if (vf_capture_is_idle(*capture) != 1) return -EBUSY;
    if (fourcc != V4L2_PIX_FMT_YUYV && fourcc != V4L2_PIX_FMT_NV12 && fourcc != V4L2_PIX_FMT_RGB32 &&
        fourcc != V4L2_PIX_FMT_BGR32 && fourcc != V4L2_PIX_FMT_MJPEG) return -ENOTSUP;
    struct vf_hdmi_capture *hdmi = calloc(1, sizeof(*hdmi));
    if (!hdmi) return -ENOMEM;
    hdmi->capture = *capture;
    hdmi->clock = clock ? *clock : (struct vf_hdmi_clock){.milliseconds = monotonic_ms};
    hdmi->fourcc = fourcc;
    int result = vf_hdmi_create(&hdmi->policy, config, now_ms(hdmi));
    if (result) { free(hdmi); return result; }
    result = probe(hdmi);
    if (result && result != -ENOLINK && result != -ENOLCK && result != -ERANGE) {
        vf_hdmi_destroy(&hdmi->policy); free(hdmi); return result;
    }
    *capture = NULL; *output = hdmi;
    return 0;
}

int vf_hdmi_capture_request(struct vf_hdmi_capture *hdmi, int enabled, uint64_t *generation)
{
    return hdmi ? vf_hdmi_request(hdmi->policy, enabled, now_ms(hdmi), generation) : -EINVAL;
}

static int poll_changes(struct vf_hdmi_capture *hdmi, const struct vf_hdmi_snapshot *state,
                         int *ready)
{
    *ready = 0;
    if ((!hdmi->running && !hdmi->caps.source_events) || state->phase == VF_HDMI_OFF ||
        state->phase == VF_HDMI_FAILED || state->phase == VF_HDMI_STOPPING ||
        state->phase == VF_HDMI_MUTING || state->phase == VF_HDMI_DRAINING) return 0;
    int result = vf_capture_wait(hdmi->capture, 0);
    uint64_t generation = hdmi->running ? hdmi->stream_generation : state->generation;
    if (result < 0) {
        return vf_hdmi_fault(hdmi->policy, generation, result, now_ms(hdmi));
    }
    if (result & VF_CAPTURE_SOURCE_CHANGED) {
        return vf_hdmi_changed(hdmi->policy, generation, now_ms(hdmi));
    }
    *ready = result;
    return 0;
}

int vf_hdmi_capture_step(struct vf_hdmi_capture *hdmi, struct vf_hdmi_output *output)
{
    if (!hdmi || !output) return -EINVAL;
    memset(output, 0, sizeof(*output));
    for (unsigned budget = 0; budget < 4; ++budget) {
        struct vf_hdmi_action action;
        struct vf_hdmi_snapshot state;
        int ready = 0;
        int result = vf_hdmi_tick(hdmi->policy, now_ms(hdmi));
        if (result) return result;
        vf_hdmi_snapshot(hdmi->policy, &state);
        int changed = poll_changes(hdmi, &state, &ready);
        if (changed < 0) return changed;
        /* Poll source changes before reserving an unmute. Account for time
         * spent in the real ioctl/poll path, even when it returned no event. */
        int available = vf_hdmi_next(hdmi->policy, now_ms(hdmi), &action);
        if (available < 0) return available;
        if (available) {
            if (action.operation == VF_HDMI_OP_MUTE || action.operation == VF_HDMI_OP_UNMUTE) {
                output->kind = VF_HDMI_OUTPUT_AUDIO; output->audio = action;
                return 1;
            }
            if (action.operation == VF_HDMI_OP_STOP) {
                result = vf_capture_stop(hdmi->capture);
                if (!result) hdmi->running = 0;
            } else if (action.operation == VF_HDMI_OP_PROBE) result = probe(hdmi);
            else if (action.operation == VF_HDMI_OP_START) {
                result = probe(hdmi);
                if (!result) {
                    struct vf_capture_format request = {.width = hdmi->caps.signal_width,
                        .height = hdmi->caps.signal_height, .fourcc = hdmi->fourcc};
                    result = vf_capture_start(hdmi->capture, &request, NULL);
                }
                if (!result) { hdmi->running = 1; hdmi->stream_generation = action.generation; }
            } else return -EINVAL;
            result = vf_hdmi_complete(hdmi->policy, &action, result, now_ms(hdmi));
            if (result < 0) return result;
            continue;
        }
        if (changed) continue;
        vf_hdmi_snapshot(hdmi->policy, &state);
        if (!hdmi->borrowed && (ready & VF_CAPTURE_FRAME_READY) &&
            hdmi->stream_generation == state.generation &&
            (state.phase == VF_HDMI_WAIT_FRAME || state.phase == VF_HDMI_UNMUTING || state.phase == VF_HDMI_PLAYING)) {
            result = vf_capture_dequeue(hdmi->capture, &hdmi->held.frame);
            if (result == -EBADMSG || !result) return 0;
            if (result < 0) {
                vf_hdmi_fault(hdmi->policy, state.generation, result, now_ms(hdmi));
                continue;
            }
            result = vf_hdmi_tick(hdmi->policy, now_ms(hdmi));
            vf_hdmi_snapshot(hdmi->policy, &state);
            if (result || state.generation != hdmi->stream_generation ||
                (state.phase != VF_HDMI_WAIT_FRAME && state.phase != VF_HDMI_UNMUTING && state.phase != VF_HDMI_PLAYING)) {
                int released = vf_capture_release(hdmi->capture, &hdmi->held.frame);
                if (released) vf_hdmi_fault(hdmi->policy, state.generation, released, now_ms(hdmi));
                if (result) return result;
                continue;
            }
            hdmi->borrowed = 1;
            hdmi->held.source_generation = hdmi->stream_generation;
            output->kind = VF_HDMI_OUTPUT_FRAME; output->delivery = hdmi->held;
            return 1;
        }
        return 0;
    }
    return 0;
}

int vf_hdmi_capture_audio_complete(struct vf_hdmi_capture *hdmi,
                                   const struct vf_hdmi_action *action, int result)
{
    if (!hdmi || !action || (action->operation != VF_HDMI_OP_MUTE && action->operation != VF_HDMI_OP_UNMUTE)) return -EINVAL;
    return vf_hdmi_complete(hdmi->policy, action, result, now_ms(hdmi));
}

int vf_hdmi_capture_release(struct vf_hdmi_capture *hdmi,
                            const struct vf_hdmi_delivery *delivery, int presentation)
{
    if (!hdmi || !delivery || presentation > 1) return -EINVAL;
    if (!hdmi->borrowed || delivery->source_generation != hdmi->held.source_generation ||
        delivery->frame.generation != hdmi->held.frame.generation || delivery->frame.lease != hdmi->held.frame.lease ||
        delivery->frame.index != hdmi->held.frame.index || delivery->frame.data != hdmi->held.frame.data) return -ESTALE;
    uint64_t generation = hdmi->held.source_generation;
    int result = vf_capture_release(hdmi->capture, &hdmi->held.frame);
    hdmi->borrowed = 0;
    memset(&hdmi->held, 0, sizeof(hdmi->held));
    if (result || presentation < 0)
        vf_hdmi_fault(hdmi->policy, generation, result ? result : presentation, now_ms(hdmi));
    else if (presentation == 1)
        vf_hdmi_presented(hdmi->policy, generation, 0, now_ms(hdmi));
    return result;
}

int vf_hdmi_capture_snapshot(const struct vf_hdmi_capture *hdmi, struct vf_hdmi_snapshot *snapshot)
{
    return hdmi ? vf_hdmi_snapshot(hdmi->policy, snapshot) : -EINVAL;
}

int vf_hdmi_capture_destroy(struct vf_hdmi_capture **pointer)
{
    if (!pointer || !*pointer) return 0;
    struct vf_hdmi_capture *hdmi = *pointer;
    struct vf_hdmi_snapshot state;
    uint64_t now = now_ms(hdmi);
    int tick = vf_hdmi_tick(hdmi->policy, now);
    if (tick) return tick;
    vf_hdmi_snapshot(hdmi->policy, &state);
    if (hdmi->borrowed || state.pending || (state.phase != VF_HDMI_OFF && state.phase != VF_HDMI_FAILED)) return -EBUSY;
    int result = vf_capture_destroy(&hdmi->capture);
    if (hdmi->capture) return result;
    int quiesced = vf_hdmi_backend_quiesced(hdmi->policy, now);
    int released = vf_hdmi_destroy(&hdmi->policy);
    if (released) return released;
    free(hdmi); *pointer = NULL;
    return result ? result : quiesced;
}
