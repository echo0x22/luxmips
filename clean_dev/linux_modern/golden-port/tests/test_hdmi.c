#include "vfhdmi.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

static struct vf_hdmi *create(int audio)
{
    struct vf_hdmi_config config;
    struct vf_hdmi *hdmi = NULL;
    vf_hdmi_config_default(&config);
    config.operation_timeout_ms = 40; config.stop_timeout_ms = 60;
    config.first_frame_timeout_ms = 100; config.probe_interval_ms = 20;
    config.stop_retry_ms = 5; config.audio_enabled = audio;
    assert(!vf_hdmi_create(&hdmi, &config, 0) && hdmi);
    return hdmi;
}

static struct vf_hdmi_snapshot state(struct vf_hdmi *hdmi)
{
    struct vf_hdmi_snapshot result;
    assert(!vf_hdmi_snapshot(hdmi, &result));
    return result;
}

static struct vf_hdmi_action take(struct vf_hdmi *hdmi, enum vf_hdmi_operation expected, uint64_t now)
{
    struct vf_hdmi_action result, none;
    assert(vf_hdmi_next(hdmi, now, &result) == 1);
    assert(result.operation == expected && result.sequence && result.generation);
    assert(result.deadline_ms > now);
    assert(vf_hdmi_next(hdmi, now, &none) == 0);
    assert(state(hdmi).pending);
    return result;
}

static void complete(struct vf_hdmi *hdmi, enum vf_hdmi_operation operation, int result, uint64_t *now)
{
    struct vf_hdmi_action action = take(hdmi, operation, *now);
    assert(vf_hdmi_complete(hdmi, &action, result, ++*now) == 1);
    assert(!state(hdmi).pending);
    assert(vf_hdmi_complete(hdmi, &action, result, *now) == 0);
}

static uint64_t start(struct vf_hdmi *hdmi, int audio, uint64_t *now)
{
    uint64_t generation;
    assert(!vf_hdmi_request(hdmi, 1, *now, &generation));
    if (audio) complete(hdmi, VF_HDMI_OP_MUTE, 0, now);
    complete(hdmi, VF_HDMI_OP_STOP, 0, now);
    complete(hdmi, VF_HDMI_OP_PROBE, 0, now);
    complete(hdmi, VF_HDMI_OP_START, 0, now);
    assert(state(hdmi).phase == VF_HDMI_WAIT_FRAME);
    assert(state(hdmi).capture_maybe_active && state(hdmi).active_generation == generation);
    return generation;
}

static void close_cleanly(struct vf_hdmi **hdmi, uint64_t *now)
{
    struct vf_hdmi_snapshot before = state(*hdmi);
    assert(!vf_hdmi_request(*hdmi, 0, *now, NULL));
    if (before.audio_enabled && before.audio_muted != 1) complete(*hdmi, VF_HDMI_OP_MUTE, 0, now);
    complete(*hdmi, VF_HDMI_OP_STOP, 0, now);
    assert(state(*hdmi).phase == VF_HDMI_OFF);
    assert(!vf_hdmi_destroy(hdmi) && !*hdmi);
}

static void test_signal_first_frame_and_reselect(void)
{
    struct vf_hdmi *hdmi = create(1);
    struct vf_hdmi_action action;
    uint64_t now = 0, generation, same;
    assert(!vf_hdmi_request(hdmi, 1, now, &generation));
    complete(hdmi, VF_HDMI_OP_MUTE, 0, &now);
    complete(hdmi, VF_HDMI_OP_STOP, 0, &now);
    complete(hdmi, VF_HDMI_OP_PROBE, -ENOLINK, &now);
    assert(state(hdmi).phase == VF_HDMI_NO_SIGNAL && state(hdmi).audio_muted == 1);
    assert(vf_hdmi_next(hdmi, now + 19, &action) == 0);
    now += 20;
    complete(hdmi, VF_HDMI_OP_PROBE, 0, &now);
    complete(hdmi, VF_HDMI_OP_START, 0, &now);
    assert(vf_hdmi_presented(hdmi, generation + 1, 0, now) == 0);
    assert(vf_hdmi_next(hdmi, now, &action) == 0);
    assert(vf_hdmi_destroy(&hdmi) == -EBUSY && hdmi);
    assert(vf_hdmi_presented(hdmi, generation, 0, now) == 1);
    complete(hdmi, VF_HDMI_OP_UNMUTE, 0, &now);
    assert(state(hdmi).phase == VF_HDMI_PLAYING && state(hdmi).audio_muted == 0);
    assert(!vf_hdmi_request(hdmi, 1, now, &same) && same == generation);
    assert(vf_hdmi_next(hdmi, now, &action) == 0);
    close_cleanly(&hdmi, &now);
}

static void test_video_only_and_mode_change(void)
{
    struct vf_hdmi *hdmi = create(0);
    uint64_t now = 0, generation = start(hdmi, 0, &now);
    assert(vf_hdmi_presented(hdmi, generation, 0, now) == 1);
    assert(state(hdmi).phase == VF_HDMI_PLAYING && state(hdmi).audio_muted == -1);
    assert(!state(hdmi).audio_enabled);
    assert(vf_hdmi_changed(hdmi, generation, now) == 1);
    uint64_t next = state(hdmi).generation;
    assert(next != generation && state(hdmi).phase == VF_HDMI_STOPPING);
    assert(vf_hdmi_presented(hdmi, generation, 0, now) == 0);
    complete(hdmi, VF_HDMI_OP_STOP, 0, &now);
    complete(hdmi, VF_HDMI_OP_PROBE, 0, &now);
    complete(hdmi, VF_HDMI_OP_START, 0, &now);
    assert(vf_hdmi_presented(hdmi, generation, 0, now) == 0);
    assert(vf_hdmi_presented(hdmi, next, 0, now) == 1);
    close_cleanly(&hdmi, &now);
}

static void test_cancel_during_start_and_foreign_completions(void)
{
    struct vf_hdmi *hdmi = create(1);
    uint64_t now = 0, generation;
    assert(!vf_hdmi_request(hdmi, 1, now, &generation));
    complete(hdmi, VF_HDMI_OP_MUTE, 0, &now);
    complete(hdmi, VF_HDMI_OP_STOP, 0, &now);
    complete(hdmi, VF_HDMI_OP_PROBE, 0, &now);
    struct vf_hdmi_action action = take(hdmi, VF_HDMI_OP_START, now), bad = action, next;
    ++bad.sequence;
    assert(vf_hdmi_complete(hdmi, &bad, 0, now) == 0);
    assert(!vf_hdmi_request(hdmi, 0, ++now, NULL));
    uint64_t cancelled = state(hdmi).generation;
    assert(cancelled != generation && state(hdmi).phase == VF_HDMI_DRAINING);
    assert(!vf_hdmi_request(hdmi, 0, now, NULL));
    assert(state(hdmi).generation == cancelled);
    assert(vf_hdmi_next(hdmi, now, &next) == 0);
    assert(vf_hdmi_complete(hdmi, &action, 0, ++now) == 1);
    assert(state(hdmi).phase == VF_HDMI_STOPPING);
    assert(vf_hdmi_presented(hdmi, generation, 0, now) == 0);
    complete(hdmi, VF_HDMI_OP_STOP, 0, &now);
    assert(state(hdmi).phase == VF_HDMI_OFF);
    assert(!vf_hdmi_destroy(&hdmi));
}

static void test_inflight_timeout_retains_ownership(void)
{
    struct vf_hdmi *hdmi = create(0);
    uint64_t now = 0;
    assert(!vf_hdmi_request(hdmi, 1, now, NULL));
    complete(hdmi, VF_HDMI_OP_STOP, 0, &now);
    complete(hdmi, VF_HDMI_OP_PROBE, 0, &now);
    struct vf_hdmi_action action = take(hdmi, VF_HDMI_OP_START, now), next;
    now = action.deadline_ms;
    assert(vf_hdmi_next(hdmi, now, &next) == 0);
    assert(state(hdmi).phase == VF_HDMI_FAILED && state(hdmi).pending_expired);
    assert(state(hdmi).capture_maybe_active && !state(hdmi).requested_on);
    assert(vf_hdmi_destroy(&hdmi) == -EBUSY);
    assert(vf_hdmi_next(hdmi, now + 100, &next) == 0);
    now += 100;
    assert(vf_hdmi_complete(hdmi, &action, 0, now) == 1);
    complete(hdmi, VF_HDMI_OP_STOP, 0, &now);
    assert(state(hdmi).phase == VF_HDMI_FAILED && !state(hdmi).capture_maybe_active);
    assert(state(hdmi).failure == VF_HDMI_FAILURE_OPERATION_TIMEOUT);
    assert(!vf_hdmi_destroy(&hdmi));
}

static void test_frame_deadline_and_audio_failure(void)
{
    struct vf_hdmi *hdmi = create(1);
    uint64_t now = 0, generation = start(hdmi, 1, &now);
    struct vf_hdmi_action action;
    now += 100;
    assert(vf_hdmi_presented(hdmi, generation, 0, now) == 0);
    assert(state(hdmi).failure == VF_HDMI_FAILURE_FRAME_TIMEOUT);
    complete(hdmi, VF_HDMI_OP_STOP, 0, &now);
    assert(state(hdmi).phase == VF_HDMI_FAILED);
    assert(!vf_hdmi_destroy(&hdmi));
    hdmi = create(1); now = 0;
    assert(!vf_hdmi_request(hdmi, 1, now, NULL));
    complete(hdmi, VF_HDMI_OP_MUTE, -EPIPE, &now);
    complete(hdmi, VF_HDMI_OP_STOP, 0, &now);
    assert(state(hdmi).phase == VF_HDMI_FAILED && state(hdmi).audio_muted == -1);
    assert(state(hdmi).failure == VF_HDMI_FAILURE_AUDIO);
    assert(vf_hdmi_next(hdmi, now, &action) == 0);
    assert(!vf_hdmi_destroy(&hdmi));
}

static void test_busy_frame_lease_is_bounded(void)
{
    struct vf_hdmi *hdmi = create(0);
    uint64_t now = 0, generation = start(hdmi, 0, &now);
    assert(vf_hdmi_presented(hdmi, generation, 0, now) == 1);
    assert(!vf_hdmi_request(hdmi, 0, now, NULL));
    uint64_t limit = now + 60;
    while (now + 1 < limit) {
        complete(hdmi, VF_HDMI_OP_STOP, -EBUSY, &now);
        now += 5;
    }
    struct vf_hdmi_action action;
    assert(vf_hdmi_next(hdmi, now, &action) == 0);
    assert(state(hdmi).phase == VF_HDMI_FAILED && state(hdmi).capture_maybe_active);
    assert(state(hdmi).failure == VF_HDMI_FAILURE_STOP_TIMEOUT);
    assert(vf_hdmi_destroy(&hdmi) == -EBUSY);
    /* Test backend releases its lease and reports a successful stop. */
    assert(!vf_hdmi_request(hdmi, 0, now, NULL));
    complete(hdmi, VF_HDMI_OP_STOP, 0, &now);
    assert(!vf_hdmi_destroy(&hdmi));
}

static void test_old_unmute_and_failure_cleanup(void)
{
    struct vf_hdmi *hdmi = create(1);
    uint64_t now = 0, generation = start(hdmi, 1, &now);
    assert(vf_hdmi_presented(hdmi, generation, 0, now) == 1);
    struct vf_hdmi_action action = take(hdmi, VF_HDMI_OP_UNMUTE, now), next;
    assert(vf_hdmi_changed(hdmi, generation, ++now) == 1);
    assert(state(hdmi).phase == VF_HDMI_DRAINING);
    assert(vf_hdmi_next(hdmi, now, &next) == 0);
    assert(vf_hdmi_complete(hdmi, &action, 0, ++now) == 1);
    assert(state(hdmi).phase == VF_HDMI_MUTING && state(hdmi).audio_muted == 0);
    complete(hdmi, VF_HDMI_OP_MUTE, -EUCLEAN, &now);
    complete(hdmi, VF_HDMI_OP_STOP, 0, &now);
    assert(state(hdmi).phase == VF_HDMI_FAILED && state(hdmi).audio_muted == -1);
    assert(vf_hdmi_presented(hdmi, generation, 0, now) == 0);
    assert(!vf_hdmi_destroy(&hdmi));
}

static void test_errors_and_external_quiescence(void)
{
    struct vf_hdmi *hdmi = create(0);
    uint64_t now = 0;
    assert(!vf_hdmi_request(hdmi, 1, now, NULL));
    complete(hdmi, VF_HDMI_OP_STOP, 0, &now);
    complete(hdmi, VF_HDMI_OP_PROBE, -ENODEV, &now);
    complete(hdmi, VF_HDMI_OP_STOP, 0, &now);
    assert(state(hdmi).failure == VF_HDMI_FAILURE_PROBE && state(hdmi).backend_error == -ENODEV);
    assert(!vf_hdmi_destroy(&hdmi));
    hdmi = create(0); now = 0;
    uint64_t generation = start(hdmi, 0, &now);
    assert(vf_hdmi_fault(hdmi, generation + 1, -EIO, now) == 0);
    assert(vf_hdmi_fault(hdmi, generation, -EIO, now) == 1);
    struct vf_hdmi_action action = take(hdmi, VF_HDMI_OP_STOP, now), empty;
    assert(vf_hdmi_next(hdmi, now - 1, &empty) == -EINVAL);
    assert(vf_hdmi_complete(hdmi, &action, 1, now) == -EINVAL);
    assert(vf_hdmi_destroy(&hdmi) == -EBUSY);
    /* This explicit assertion is valid only after external close/drain. */
    assert(!vf_hdmi_backend_quiesced(hdmi, now));
    assert(vf_hdmi_complete(hdmi, &action, 0, now) == 0);
    assert(state(hdmi).audio_muted == -1);
    assert(!vf_hdmi_destroy(&hdmi));
}

int main(void)
{
    test_signal_first_frame_and_reselect(); test_video_only_and_mode_change();
    test_cancel_during_start_and_foreign_completions(); test_inflight_timeout_retains_ownership();
    test_frame_deadline_and_audio_failure(); test_busy_frame_lease_is_bounded();
    test_old_unmute_and_failure_cleanup(); test_errors_and_external_quiescence();
    assert(!strcmp(vf_hdmi_phase_name(VF_HDMI_NO_SIGNAL), "no_signal"));
    assert(!strcmp(vf_hdmi_failure_name(VF_HDMI_FAILURE_AUDIO), "audio"));
    assert(!strcmp(vf_hdmi_phase_name(-1), "invalid"));
    puts("HDMI policy: signal/first-frame/audio ordering, generations, late results, deadlines and ownership passed");
    return 0;
}
