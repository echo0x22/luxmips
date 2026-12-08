#define _POSIX_C_SOURCE 200809L
#include "vfcapture.h"
#include "vfcapture_ops.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

struct buffer { void *data; size_t size; uint64_t lease; int borrowed; };
struct vf_capture {
    struct vf_capture_ops ops;
    struct vf_capture_caps caps;
    struct vf_capture_format format;
    struct v4l2_dv_timings timings;
    struct buffer buffers[VF_CAPTURE_MAX_BUFFERS];
    unsigned count, borrowed;
    int fd, streaming, fault;
    uint64_t generation, next_lease;
};
static int system_open(void *context, const char *path, int flags) { (void)context; return open(path, flags); }
static int system_close(void *context, int fd) { (void)context; return close(fd); }
static int system_ioctl(void *context, int fd, unsigned long request, void *argument) { (void)context; return ioctl(fd, request, argument); }
static void *system_map(void *context, int fd, size_t size, off_t offset)
{ (void)context; return mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, offset); }
static int system_unmap(void *context, void *address, size_t size) { (void)context; return munmap(address, size); }
static int system_poll(void *context, int fd, short events, int timeout_ms, short *returned)
{
    (void)context;
    struct pollfd event = {.fd = fd, .events = events};
    int result = poll(&event, 1, timeout_ms); *returned = event.revents; return result;
}
static uint64_t now_ms(void)
{
    struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}
static int control(struct vf_capture *capture, unsigned long request, void *argument)
{
    int result;
    do { result = capture->ops.ioctl(capture->ops.context, capture->fd, request, argument); }
    while (result < 0 && errno == EINTR);
    return result < 0 ? -(errno ? errno : EIO) : result;
}
static void unmap_buffers(struct vf_capture *capture)
{
    for (unsigned i = 0; i < capture->count; i++) {
        if (capture->buffers[i].data && capture->buffers[i].data != MAP_FAILED)
            capture->ops.unmap(capture->ops.context, capture->buffers[i].data, capture->buffers[i].size);
        memset(&capture->buffers[i], 0, sizeof(capture->buffers[i]));
    }
    capture->count = 0;
}
static int release_pool(struct vf_capture *capture)
{
    unmap_buffers(capture);
    struct v4l2_requestbuffers request = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP, .count = 0};
    return control(capture, VIDIOC_REQBUFS, &request);
}
int vf_capture_probe(struct vf_capture *capture, struct vf_capture_caps *caps)
{
    if (!capture) return -EINVAL;
    struct v4l2_dv_timings timings = {0};
    int result = control(capture, VIDIOC_QUERY_DV_TIMINGS, &timings);
    if (!result) {
        if (timings.type != V4L2_DV_BT_656_1120) return -ENOTSUP;
        capture->caps.digital_timings = capture->caps.signal_locked = 1;
        capture->caps.signal_error = 0;
        capture->caps.signal_width = timings.bt.width; capture->caps.signal_height = timings.bt.height;
        capture->caps.pixel_clock = timings.bt.pixelclock; capture->caps.interlaced = !!timings.bt.interlaced;
        capture->timings = timings;
    } else {
        capture->caps.signal_locked = 0;
        capture->caps.signal_width = capture->caps.signal_height = 0; capture->caps.pixel_clock = 0;
        capture->caps.interlaced = 0;
        memset(&capture->timings, 0, sizeof(capture->timings));
        if (result == -ENOLINK || result == -ENOLCK || result == -ERANGE) {
            capture->caps.digital_timings = 1; capture->caps.signal_error = result;
        } else if (result == -ENOTTY || result == -EINVAL) {
            capture->caps.digital_timings = 0; capture->caps.signal_error = 0;
        }
        else return result;
    }
    if (caps) *caps = capture->caps;
    return 0;
}
int vf_capture_open_with_ops(struct vf_capture **output, const char *path, const struct vf_capture_ops *ops)
{
    if (!output || !path || !*path || !ops || !ops->open || !ops->close || !ops->ioctl || !ops->map || !ops->unmap || !ops->poll) return -EINVAL;
    *output = NULL;
    struct vf_capture *capture = calloc(1, sizeof(*capture));
    if (!capture) return -ENOMEM;
    capture->ops = *ops;
    capture->fd = ops->open(ops->context, path, O_RDWR | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (capture->fd < 0) { int result = -(errno ? errno : EIO); free(capture); return result; }
    struct v4l2_capability capability = {0};
    int result = control(capture, VIDIOC_QUERYCAP, &capability);
    if (result) goto failure;
    uint32_t flags = capability.capabilities & V4L2_CAP_DEVICE_CAPS ? capability.device_caps : capability.capabilities;
    if (!(flags & V4L2_CAP_VIDEO_CAPTURE) || !(flags & V4L2_CAP_STREAMING)) { result = -ENOTSUP; goto failure; }
    memcpy(capture->caps.driver, capability.driver, sizeof(capability.driver));
    memcpy(capture->caps.card, capability.card, sizeof(capability.card));
    capture->caps.streaming = 1;
    struct v4l2_event_subscription subscription = {.type = V4L2_EVENT_SOURCE_CHANGE};
    result = control(capture, VIDIOC_SUBSCRIBE_EVENT, &subscription);
    if (!result) capture->caps.source_events = 1;
    else if (result != -EINVAL && result != -ENOTTY) goto failure;
    result = vf_capture_probe(capture, NULL);
    if (result) goto failure;
    *output = capture;
    return 0;
failure:
    ops->close(ops->context, capture->fd); free(capture); return result;
}
int vf_capture_open(struct vf_capture **capture, const char *path)
{
    const struct vf_capture_ops ops = {.open = system_open, .close = system_close, .ioctl = system_ioctl,
        .map = system_map, .unmap = system_unmap, .poll = system_poll};
    return vf_capture_open_with_ops(capture, path, &ops);
}
int vf_capture_is_idle(const struct vf_capture *capture)
{
    if (!capture) return -EINVAL;
    return !capture->streaming && !capture->count && !capture->borrowed && !capture->fault;
}
static int validate_format(const struct v4l2_pix_format *format)
{
    if (!format->width || !format->height || format->width > 1920 || format->height > 1080 ||
        !format->sizeimage || format->sizeimage > VF_CAPTURE_POOL_LIMIT / 2 ||
        (format->field != V4L2_FIELD_NONE && format->field != V4L2_FIELD_INTERLACED && format->field != V4L2_FIELD_INTERLACED_TB && format->field != V4L2_FIELD_INTERLACED_BT)) return -ENOTSUP;
    uint64_t minimum;
    if (format->pixelformat == V4L2_PIX_FMT_YUYV) {
        if ((format->width & 1) || format->bytesperline < format->width * 2) return -EINVAL;
        minimum = (uint64_t)format->bytesperline * format->height;
    } else if (format->pixelformat == V4L2_PIX_FMT_NV12) {
        if ((format->width & 1) || (format->height & 1) || format->bytesperline < format->width) return -EINVAL;
        minimum = (uint64_t)format->bytesperline * format->height * 3 / 2;
    } else if (format->pixelformat == V4L2_PIX_FMT_RGB32 || format->pixelformat == V4L2_PIX_FMT_BGR32) {
        if (format->bytesperline < format->width * 4) return -EINVAL;
        minimum = (uint64_t)format->bytesperline * format->height;
    } else if (format->pixelformat == V4L2_PIX_FMT_MJPEG) minimum = 1;
    else return -ENOTSUP;
    return minimum > format->sizeimage ? -EINVAL : 0;
}
int vf_capture_start(struct vf_capture *capture, const struct vf_capture_format *requested, struct vf_capture_format *actual)
{
    if (!capture || !requested || !requested->width || !requested->height || requested->width > 1920 || requested->height > 1080) return -EINVAL;
    if (capture->streaming || capture->count || capture->borrowed) return -EBUSY;
    if (capture->fault) return -EIO;
    int result = vf_capture_probe(capture, NULL);
    if (result) return result;
    if (capture->caps.digital_timings) {
        if (!capture->caps.signal_locked) return capture->caps.signal_error ? capture->caps.signal_error : -ENOLINK;
        result = control(capture, VIDIOC_S_DV_TIMINGS, &capture->timings);
        if (result) return result;
    }
    struct v4l2_format format = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE};
    format.fmt.pix.width = requested->width; format.fmt.pix.height = requested->height;
    format.fmt.pix.pixelformat = requested->fourcc; format.fmt.pix.field = V4L2_FIELD_ANY;
    result = control(capture, VIDIOC_S_FMT, &format);
    if (result) return result;
    result = validate_format(&format.fmt.pix);
    if (result) return result;
    struct v4l2_requestbuffers request = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP, .count = 3};
    result = control(capture, VIDIOC_REQBUFS, &request);
    if (result) return result;
    if (request.count < 2 || request.count > VF_CAPTURE_MAX_BUFFERS) { result = -ENOMEM; goto failure; }
    capture->count = request.count;
    size_t total = 0;
    for (unsigned i = 0; i < capture->count; i++) {
        struct v4l2_buffer buffer = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP, .index = i};
        result = control(capture, VIDIOC_QUERYBUF, &buffer);
        if (result) goto failure;
        if (buffer.index != i || buffer.length < format.fmt.pix.sizeimage || buffer.length > VF_CAPTURE_POOL_LIMIT - total) { result = -EOVERFLOW; goto failure; }
        total += buffer.length;
        capture->buffers[i].size = buffer.length;
        capture->buffers[i].data = capture->ops.map(capture->ops.context, capture->fd, buffer.length, (off_t)buffer.m.offset);
        if (capture->buffers[i].data == MAP_FAILED || !capture->buffers[i].data) { result = -(errno ? errno : ENOMEM); goto failure; }
        result = control(capture, VIDIOC_QBUF, &buffer);
        if (result) goto failure;
    }
    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    result = control(capture, VIDIOC_STREAMON, &type);
    if (result) goto failure;
    capture->streaming = 1; capture->generation++;
    capture->format = (struct vf_capture_format){.width = format.fmt.pix.width, .height = format.fmt.pix.height,
        .fourcc = format.fmt.pix.pixelformat, .stride = format.fmt.pix.bytesperline, .image_size = format.fmt.pix.sizeimage,
        .field = format.fmt.pix.field,
        .colorspace = format.fmt.pix.colorspace, .ycbcr_encoding = format.fmt.pix.ycbcr_enc,
        .quantization = format.fmt.pix.quantization, .transfer_function = format.fmt.pix.xfer_func};
    if (actual) *actual = capture->format;
    return 0;
failure:
    if (release_pool(capture)) capture->fault = 1;
    return result;
}
int vf_capture_wait(struct vf_capture *capture, unsigned timeout_ms)
{
    if (!capture || (!capture->streaming && !capture->caps.source_events) || capture->fault || timeout_ms > 60000) return -EINVAL;
    uint64_t deadline = now_ms() + timeout_ms;
    short returned = 0;
    int result;
    do {
        uint64_t now = now_ms();
        unsigned wait = now >= deadline ? 0 : (unsigned)(deadline - now);
        result = capture->ops.poll(capture->ops.context, capture->fd, (capture->streaming ? POLLIN : 0) | POLLPRI, (int)wait, &returned);
    } while (result < 0 && errno == EINTR && now_ms() < deadline);
    if (result < 0) return -(errno ? errno : EIO);
    if (!result) return 0;
    if (returned & (POLLHUP | POLLNVAL)) { capture->fault = 1; return -EPIPE; }
    int ready = capture->streaming && (returned & POLLIN) ? VF_CAPTURE_FRAME_READY : 0;
    if (returned & POLLPRI) {
        struct v4l2_event event = {0};
        for (unsigned i = 0; i < 64; i++) {
            result = control(capture, VIDIOC_DQEVENT, &event);
            if (result == -EAGAIN) break;
            if (result) return result;
            if (event.type == V4L2_EVENT_SOURCE_CHANGE) ready |= VF_CAPTURE_SOURCE_CHANGED;
        }
    }
    if ((returned & POLLERR) && !ready) return -EIO;
    return ready;
}
int vf_capture_dequeue(struct vf_capture *capture, struct vf_capture_frame *frame)
{
    if (!capture || !frame || !capture->streaming || capture->fault) return -EINVAL;
    memset(frame, 0, sizeof(*frame));
    struct v4l2_buffer buffer = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP};
    int result = control(capture, VIDIOC_DQBUF, &buffer);
    if (result == -EAGAIN) return 0;
    if (result) return result;
    if (buffer.index >= capture->count || capture->buffers[buffer.index].borrowed) { capture->fault = 1; return -EOVERFLOW; }
    if (buffer.flags & V4L2_BUF_FLAG_ERROR) {
        struct v4l2_buffer retry = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP, .index = buffer.index};
        result = control(capture, VIDIOC_QBUF, &retry);
        if (result) capture->fault = 1;
        return result ? result : -EBADMSG;
    }
    if (!buffer.bytesused || buffer.bytesused > capture->buffers[buffer.index].size ||
        buffer.bytesused > capture->format.image_size || buffer.timestamp.tv_sec < 0 ||
        buffer.timestamp.tv_usec < 0 || buffer.timestamp.tv_usec >= 1000000) { capture->fault = 1; return -EOVERFLOW; }
    uint64_t microseconds = (uint64_t)buffer.timestamp.tv_usec * 1000;
    if ((uint64_t)buffer.timestamp.tv_sec > (UINT64_MAX - microseconds) / 1000000000) { capture->fault = 1; return -EOVERFLOW; }
    uint64_t minimum = (uint64_t)capture->format.stride * capture->format.height;
    if (capture->format.fourcc == V4L2_PIX_FMT_NV12) minimum = minimum * 3 / 2;
    if (capture->format.fourcc != V4L2_PIX_FMT_MJPEG && buffer.bytesused < minimum) { capture->fault = 1; return -EMSGSIZE; }
    struct buffer *slot = &capture->buffers[buffer.index];
    slot->borrowed = 1; capture->borrowed++;
    slot->lease = ++capture->next_lease;
    *frame = (struct vf_capture_frame){.data = slot->data, .mapped_size = slot->size, .bytes_used = buffer.bytesused,
        .generation = capture->generation, .lease = slot->lease, .index = buffer.index, .sequence = buffer.sequence,
        .timestamp_ns = (uint64_t)buffer.timestamp.tv_sec * 1000000000 + (uint64_t)buffer.timestamp.tv_usec * 1000,
        .timestamp_monotonic = (buffer.flags & V4L2_BUF_FLAG_TIMESTAMP_MASK) == V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC,
        .format = capture->format};
    return 1;
}
int vf_capture_release(struct vf_capture *capture, struct vf_capture_frame *frame)
{
    if (!capture || !frame) return -EINVAL;
    if (frame->generation != capture->generation) return -ESTALE;
    if (frame->index < capture->count && frame->lease != capture->buffers[frame->index].lease) return -ESTALE;
    if (frame->index >= capture->count || !capture->buffers[frame->index].borrowed || frame->data != capture->buffers[frame->index].data) return -EINVAL;
    struct v4l2_buffer buffer = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP, .index = frame->index};
    int result = capture->fault ? -EIO : control(capture, VIDIOC_QBUF, &buffer);
    capture->buffers[frame->index].borrowed = 0; capture->borrowed--;
    memset(frame, 0, sizeof(*frame));
    if (result) capture->fault = 1;
    return result;
}
int vf_capture_stop(struct vf_capture *capture)
{
    if (!capture) return -EINVAL;
    if (capture->borrowed) return -EBUSY;
    if (!capture->streaming && !capture->count) return 0;
    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (capture->streaming) {
        int result = control(capture, VIDIOC_STREAMOFF, &type);
        if (result) { capture->fault = 1; return result; }
        capture->streaming = 0;
    }
    int result = release_pool(capture);
    if (result) capture->fault = 1;
    else capture->fault = 0;
    capture->generation++;
    return result;
}
int vf_capture_destroy(struct vf_capture **pointer)
{
    if (!pointer || !*pointer) return 0;
    struct vf_capture *capture = *pointer;
    if (capture->borrowed) return -EBUSY;
    /* Closing first lets the driver cancel DMA even if STREAMOFF has failed.
     * Existing mappings remain valid until the following munmap calls. */
    int result = capture->ops.close(capture->ops.context, capture->fd);
    int error = result < 0 ? -(errno ? errno : EIO) : 0;
    unmap_buffers(capture);
    free(capture); *pointer = NULL;
    return error;
}
