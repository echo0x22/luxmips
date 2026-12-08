#ifndef VFCAPTURE_H
#define VFCAPTURE_H
#include <stddef.h>
#include <stdint.h>

#define VF_CAPTURE_MAX_BUFFERS 4
#define VF_CAPTURE_POOL_LIMIT (16u * 1024u * 1024u)
struct vf_capture;
struct vf_capture_format {
    uint32_t width, height, fourcc, stride, image_size, field;
    uint32_t colorspace, ycbcr_encoding, quantization, transfer_function;
};
struct vf_capture_caps {
    char driver[17], card[33];
    int streaming, source_events, digital_timings, signal_locked, signal_error;
    uint32_t signal_width, signal_height;
    uint64_t pixel_clock;
    int interlaced;
};
struct vf_capture_frame {
    const void *data;
    size_t mapped_size, bytes_used;
    uint64_t generation, lease, timestamp_ns;
    uint32_t index, sequence;
    int timestamp_monotonic;
    struct vf_capture_format format;
};
enum vf_capture_ready { VF_CAPTURE_FRAME_READY = 1, VF_CAPTURE_SOURCE_CHANGED = 2 };

/* Negative results are -errno. Objects belong to one event loop. A frame is
 * borrowed until release; release consumes the lease even if requeue fails. */
int vf_capture_open(struct vf_capture **capture, const char *path);
/* 1 only with no stream, buffers, borrowed frames or known fault; no I/O. */
int vf_capture_is_idle(const struct vf_capture *capture);
int vf_capture_probe(struct vf_capture *capture, struct vf_capture_caps *caps);
int vf_capture_start(struct vf_capture *capture, const struct vf_capture_format *requested,
                     struct vf_capture_format *actual);
int vf_capture_wait(struct vf_capture *capture, unsigned timeout_ms);
int vf_capture_dequeue(struct vf_capture *capture, struct vf_capture_frame *frame);
int vf_capture_release(struct vf_capture *capture, struct vf_capture_frame *frame);
int vf_capture_stop(struct vf_capture *capture);
/* Destruction returns -EBUSY while frames are borrowed, preserving the object.
 * Otherwise it closes the driver before releasing the maps and clears *capture. */
int vf_capture_destroy(struct vf_capture **capture);
#endif
