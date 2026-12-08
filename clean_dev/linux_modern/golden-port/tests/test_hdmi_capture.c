#define _POSIX_C_SOURCE 200809L
#include "vfhdmi_capture.h"
#include "vfvideo.h"
#include "vfcapture_ops.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "capture_fixture.h"

static uint64_t fake_clock(void *context) { return ((struct fixture *)context)->clock_ms; }
static struct vf_hdmi_capture *create_hdmi(struct fixture *fixture, int audio)
{
    struct vf_capture *capture = open_fixture(fixture);
    struct vf_hdmi_capture *hdmi = NULL;
    struct vf_hdmi_config config;
    struct vf_hdmi_clock clock = {.context = fixture, .milliseconds = fake_clock};
    vf_hdmi_config_default(&config);
    config.audio_enabled = audio;
    config.operation_timeout_ms = 40; config.first_frame_timeout_ms = 100;
    config.stop_timeout_ms = 60; config.probe_interval_ms = 20; config.stop_retry_ms = 5;
    assert(!vf_hdmi_capture_create(&hdmi, &capture, &config, V4L2_PIX_FMT_YUYV, &clock));
    assert(hdmi && !capture);
    return hdmi;
}
static struct vf_hdmi_snapshot state(struct vf_hdmi_capture *hdmi)
{
    struct vf_hdmi_snapshot result;
    assert(!vf_hdmi_capture_snapshot(hdmi, &result)); return result;
}
static void test_video_only_mode_loss_and_leases(void)
{
    struct fixture fixture = {0};
    struct vf_hdmi_capture *hdmi = create_hdmi(&fixture, 0);
    struct vf_hdmi_output output;
    uint64_t generation;
    assert(!vf_hdmi_capture_request(hdmi, 1, &generation));
    assert(vf_hdmi_capture_step(hdmi, &output) == 1 && output.kind == VF_HDMI_OUTPUT_FRAME);
    struct vf_hdmi_delivery old = output.delivery;
    assert(old.frame.bytes_used == 16 && old.source_generation == generation);
    assert(state(hdmi).phase == VF_HDMI_WAIT_FRAME && !state(hdmi).first_frame_presented);
    assert(vf_hdmi_capture_step(hdmi, &output) == 0); /* One renderer lease only. */
    assert(vf_hdmi_capture_destroy(&hdmi) == -EBUSY && hdmi);
    fixture.no_signal = fixture.source_change = 1;
    assert(vf_hdmi_capture_step(hdmi, &output) == 0);
    assert(state(hdmi).phase == VF_HDMI_STOPPING && state(hdmi).generation != generation);
    assert(fixture.unmaps == 0 && fixture.streaming);
    assert(!vf_hdmi_capture_release(hdmi, &old, 1)); /* Old presented ack is ignored after lease release. */
    assert(!state(hdmi).first_frame_presented);
    fixture.clock_ms += 6;
    assert(vf_hdmi_capture_step(hdmi, &output) == 0);
    assert(state(hdmi).phase == VF_HDMI_NO_SIGNAL && fixture.unmaps == 3 && !fixture.streaming);
    fixture.no_signal = 0; fixture.source_change = 1;
    assert(vf_hdmi_capture_step(hdmi, &output) == 1 && output.kind == VF_HDMI_OUTPUT_FRAME);
    assert(output.delivery.source_generation != generation);
    assert(vf_hdmi_capture_release(hdmi, &old, 1) == -ESTALE);
    uint32_t pixels[64], line[8];
    struct vf_surface surface = {.data = (void *)pixels, .length = sizeof(pixels), .stride = 32,
        .width = 8, .height = 8, .red = 16, .green = 8, .blue = 0, .alpha = 24};
    assert(!vf_video_present(&output.delivery.frame, &surface, line, 8, NULL));
    assert(pixels[0] == 0xff000000 && pixels[16] == 0xff037000);
    assert(!vf_hdmi_capture_release(hdmi, &output.delivery, 1));
    assert(state(hdmi).phase == VF_HDMI_PLAYING && state(hdmi).audio_muted == -1);
    assert(!vf_hdmi_capture_request(hdmi, 0, NULL));
    assert(vf_hdmi_capture_step(hdmi, &output) == 0 && state(hdmi).phase == VF_HDMI_OFF);
    assert(!vf_hdmi_capture_destroy(&hdmi) && !hdmi);
    assert(fixture.closes == 1 && fixture.maps == fixture.unmaps);
}
static void test_audio_owner_order_and_quarantine(void)
{
    struct fixture fixture = {0};
    struct vf_hdmi_capture *hdmi = create_hdmi(&fixture, 1);
    struct vf_hdmi_output output;
    assert(!vf_hdmi_capture_request(hdmi, 1, NULL));
    assert(vf_hdmi_capture_step(hdmi, &output) == 1 && output.kind == VF_HDMI_OUTPUT_AUDIO);
    assert(output.audio.operation == VF_HDMI_OP_MUTE && !fixture.streaming && !fixture.maps);
    assert(vf_hdmi_capture_audio_complete(hdmi, &output.audio, 0) == 1);
    assert(vf_hdmi_capture_step(hdmi, &output) == 1 && output.kind == VF_HDMI_OUTPUT_FRAME);
    assert(state(hdmi).phase == VF_HDMI_WAIT_FRAME && state(hdmi).audio_muted == 1);
    assert(!vf_hdmi_capture_release(hdmi, &output.delivery, 1));
    assert(vf_hdmi_capture_step(hdmi, &output) == 1 && output.kind == VF_HDMI_OUTPUT_AUDIO);
    struct vf_hdmi_action old_unmute = output.audio;
    assert(old_unmute.operation == VF_HDMI_OP_UNMUTE);
    assert(!vf_hdmi_capture_request(hdmi, 0, NULL));
    assert(vf_hdmi_capture_step(hdmi, &output) == 0);
    assert(state(hdmi).phase == VF_HDMI_DRAINING);
    assert(vf_hdmi_capture_destroy(&hdmi) == -EBUSY);
    assert(vf_hdmi_capture_audio_complete(hdmi, &old_unmute, 0) == 1);
    assert(vf_hdmi_capture_step(hdmi, &output) == 1 && output.kind == VF_HDMI_OUTPUT_AUDIO);
    assert(output.audio.operation == VF_HDMI_OP_MUTE);
    assert(vf_hdmi_capture_audio_complete(hdmi, &output.audio, -EUCLEAN) == 1);
    assert(vf_hdmi_capture_step(hdmi, &output) == 0);
    assert(state(hdmi).phase == VF_HDMI_FAILED && state(hdmi).audio_muted == -1);
    assert(state(hdmi).backend_error == -EUCLEAN && !fixture.streaming);
    assert(!vf_hdmi_capture_destroy(&hdmi));
}
static void test_mode_event_precedes_unmute_dispatch(void)
{
    struct fixture fixture = {0};
    struct vf_hdmi_capture *hdmi = create_hdmi(&fixture, 1);
    struct vf_hdmi_output output;
    assert(!vf_hdmi_capture_request(hdmi, 1, NULL));
    assert(vf_hdmi_capture_step(hdmi, &output) == 1);
    assert(vf_hdmi_capture_audio_complete(hdmi, &output.audio, 0) == 1);
    assert(vf_hdmi_capture_step(hdmi, &output) == 1 && output.kind == VF_HDMI_OUTPUT_FRAME);
    uint64_t first = output.delivery.source_generation;
    assert(!vf_hdmi_capture_release(hdmi, &output.delivery, 1));
    fixture.source_change = 1; fixture.no_signal = 1;
    assert(vf_hdmi_capture_step(hdmi, &output) == 0); /* No old unmute escaped. */
    assert(state(hdmi).phase == VF_HDMI_NO_SIGNAL && state(hdmi).generation != first);
    assert(state(hdmi).audio_muted == 1);
    assert(!vf_hdmi_capture_request(hdmi, 0, NULL));
    assert(vf_hdmi_capture_step(hdmi, &output) == 0);
    assert(!vf_hdmi_capture_destroy(&hdmi));
}
static void test_elapsed_ioctl_time_and_late_frame(void)
{
    for (int dequeue = 0; dequeue < 2; ++dequeue) {
        struct fixture fixture = {.stall_start_ms = dequeue ? 0 : 45,
                                  .stall_dequeue_ms = dequeue ? 101 : 0};
        struct vf_hdmi_capture *hdmi = create_hdmi(&fixture, 0);
        struct vf_hdmi_output output;
        assert(!vf_hdmi_capture_request(hdmi, 1, NULL));
        assert(vf_hdmi_capture_step(hdmi, &output) == 0); /* Never hands out a late frame. */
        /* The four-operation budget can defer final cleanup to the next step. */
        assert(vf_hdmi_capture_step(hdmi, &output) == 0);
        assert(state(hdmi).phase == VF_HDMI_FAILED && !state(hdmi).pending);
        assert(state(hdmi).failure == (dequeue ? VF_HDMI_FAILURE_FRAME_TIMEOUT : VF_HDMI_FAILURE_OPERATION_TIMEOUT));
        assert(!fixture.streaming && fixture.maps == fixture.unmaps);
        assert(!vf_hdmi_capture_destroy(&hdmi));
    }
}
static void test_mute_timeout_does_not_retry_wire_action(void)
{
    struct fixture fixture = {0};
    struct vf_hdmi_capture *hdmi = create_hdmi(&fixture, 1);
    struct vf_hdmi_output output;
    assert(!vf_hdmi_capture_request(hdmi, 1, NULL));
    assert(vf_hdmi_capture_step(hdmi, &output) == 1);
    struct vf_hdmi_action pending = output.audio;
    fixture.clock_ms = pending.deadline_ms;
    assert(vf_hdmi_capture_step(hdmi, &output) == 0 && state(hdmi).pending_expired);
    assert(vf_hdmi_capture_destroy(&hdmi) == -EBUSY);
    assert(vf_hdmi_capture_audio_complete(hdmi, &pending, -ETIMEDOUT) == 1);
    assert(vf_hdmi_capture_step(hdmi, &output) == 0); /* STOP only, no new mute request. */
    assert(state(hdmi).phase == VF_HDMI_FAILED && !state(hdmi).pending);
    assert(!fixture.maps);
    assert(!vf_hdmi_capture_destroy(&hdmi));
}
static void test_capture_failure_closes_after_stop_failure(void)
{
    struct fixture fixture = {0};
    struct vf_hdmi_capture *hdmi = create_hdmi(&fixture, 0);
    struct vf_hdmi_output output;
    assert(!vf_hdmi_capture_request(hdmi, 1, NULL));
    assert(vf_hdmi_capture_step(hdmi, &output) == 1);
    fixture.queue_fail = fixture.stop_fail = 1;
    assert(vf_hdmi_capture_release(hdmi, &output.delivery, 1) == -EIO);
    assert(vf_hdmi_capture_step(hdmi, &output) == 0);
    assert(state(hdmi).phase == VF_HDMI_FAILED && state(hdmi).capture_maybe_active);
    assert(!fixture.unmaps);
    assert(!vf_hdmi_capture_destroy(&hdmi));
    assert(fixture.closes == 1 && fixture.unmaps == fixture.maps);
}
static void test_ownership_transfer_rejects_active_capture(void)
{
    struct fixture fixture = {0};
    struct vf_capture *capture = open_fixture(&fixture), *original = capture;
    struct vf_hdmi_capture *hdmi = NULL;
    struct vf_hdmi_config config;
    struct vf_hdmi_clock clock = {.context = &fixture, .milliseconds = fake_clock};
    struct vf_capture_format requested = {.width = 4, .height = 2, .fourcc = V4L2_PIX_FMT_YUYV};
    struct vf_capture_frame frame;
    vf_hdmi_config_default(&config);
    assert(vf_capture_is_idle(capture) == 1);
    assert(!vf_capture_start(capture, &requested, NULL));
    assert(vf_capture_is_idle(capture) == 0);
    assert(vf_capture_dequeue(capture, &frame) == 1);
    assert(vf_hdmi_capture_create(&hdmi, &capture, &config, requested.fourcc, &clock) == -EBUSY);
    assert(capture == original && !hdmi && fixture.closes == 0);
    assert(!vf_capture_release(capture, &frame));
    assert(!vf_capture_stop(capture));
    assert(vf_capture_is_idle(capture) == 1);
    assert(!vf_hdmi_capture_create(&hdmi, &capture, &config, requested.fourcc, &clock));
    assert(!capture && hdmi);
    assert(!vf_hdmi_capture_destroy(&hdmi));
}
int main(void)
{
    test_video_only_mode_loss_and_leases(); test_audio_owner_order_and_quarantine();
    test_mode_event_precedes_unmute_dispatch(); test_elapsed_ioctl_time_and_late_frame();
    test_mute_timeout_does_not_retry_wire_action(); test_capture_failure_closes_after_stop_failure();
    test_ownership_transfer_rejects_active_capture();
    puts("HDMI/V4L2 integration: real adapter ownership, source events, audio actions and elapsed ioctl deadlines passed");
    return 0;
}
