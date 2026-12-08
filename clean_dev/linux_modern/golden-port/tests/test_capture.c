#define _POSIX_C_SOURCE 200809L
#include "vfcapture.h"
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
static struct vf_capture_format requested = {.width = 4, .height = 2, .fourcc = V4L2_PIX_FMT_YUYV};
int main(void)
{
    struct fixture fixture = {0};
    struct vf_capture *capture = open_fixture(&fixture);
    struct vf_capture_caps caps;
    assert(!vf_capture_probe(capture, &caps) && caps.digital_timings && caps.signal_locked && caps.signal_width == 4);
    struct vf_capture_format actual;
    assert(!vf_capture_start(capture, &requested, &actual));
    assert(actual.stride == 8 && actual.quantization == V4L2_QUANTIZATION_LIM_RANGE);
    assert(vf_capture_start(capture, &requested, &actual) == -EBUSY);
    struct vf_capture_frame frame;
    assert(vf_capture_dequeue(capture, &frame) == 1 && frame.bytes_used == 16);
    assert(*(const unsigned char *)frame.data == 0x55 && frame.timestamp_ns == 7000123000ull && frame.timestamp_monotonic);
    assert(vf_capture_stop(capture) == -EBUSY && !fixture.unmaps);
    assert(vf_capture_destroy(&capture) == -EBUSY && capture && !fixture.closes);
    struct vf_capture_frame old = frame;
    assert(!vf_capture_release(capture, &frame) && !frame.data);
    assert(vf_capture_dequeue(capture, &frame) == 1);
    assert(vf_capture_release(capture, &old) == -ESTALE);
    assert(!vf_capture_release(capture, &frame));
    fixture.source_change = 1;
    assert(vf_capture_wait(capture, 0) == (VF_CAPTURE_FRAME_READY | VF_CAPTURE_SOURCE_CHANGED));
    assert(!vf_capture_stop(capture) && fixture.unmaps == 3 && fixture.released == 1);
    assert(!vf_capture_start(capture, &requested, NULL));
    assert(vf_capture_release(capture, &old) == -ESTALE);
    fixture.no_frame = 1;
    assert(vf_capture_dequeue(capture, &frame) == 0);
    fixture.no_frame = 0; fixture.error_frame = 1;
    assert(vf_capture_dequeue(capture, &frame) == -EBADMSG && !frame.data);
    fixture.error_frame = 0; fixture.bad_bytes = 1;
    assert(vf_capture_dequeue(capture, &frame) == -EOVERFLOW);
    assert(!vf_capture_stop(capture));
    assert(!vf_capture_destroy(&capture) && !capture && fixture.closes == 1 && fixture.maps == fixture.unmaps);

    for (int mode = 0; mode < 4; mode++) {
        fixture = (struct fixture){.map_fail = mode == 0 ? 2 : 0, .count_override = mode == 1 ? 7 : 0,
            .huge_buffer = mode == 2, .queue_fail = mode == 3};
        capture = open_fixture(&fixture);
        assert(vf_capture_start(capture, &requested, NULL) < 0);
        assert(fixture.released == 1);
        assert(fixture.unmaps == fixture.maps - (mode == 0));
        assert(!vf_capture_destroy(&capture));
    }
    fixture = (struct fixture){0}; capture = open_fixture(&fixture);
    assert(!vf_capture_start(capture, &requested, NULL));
    assert(vf_capture_dequeue(capture, &frame) == 1);
    fixture.queue_fail = 1;
    assert(vf_capture_release(capture, &frame) == -EIO && !frame.data);
    fixture.stop_fail = 1;
    assert(vf_capture_stop(capture) == -EIO && fixture.unmaps == 0);
    assert(!vf_capture_destroy(&capture) && fixture.closes == 1 && fixture.unmaps == 3);
    fixture = (struct fixture){.no_signal = 1}; capture = open_fixture(&fixture);
    assert(!vf_capture_probe(capture, &caps) && !caps.signal_locked);
    assert(vf_capture_start(capture, &requested, NULL) == -ENOLINK);
    fixture.source_change = 1;
    assert(vf_capture_wait(capture, 0) == VF_CAPTURE_SOURCE_CHANGED);
    fixture.no_signal = 0; fixture.signal_error = ERANGE;
    assert(!vf_capture_probe(capture, &caps) && caps.signal_error == -ERANGE);
    assert(vf_capture_start(capture, &requested, NULL) == -ERANGE);
    assert(!vf_capture_destroy(&capture));
    puts("capture: format/pool bounds, frame leases, source changes, rollback, faults and no-signal lifecycle passed");
    return 0;
}
