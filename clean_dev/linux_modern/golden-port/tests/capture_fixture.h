#ifndef CAPTURE_FIXTURE_H
#define CAPTURE_FIXTURE_H
struct fixture {
    int opens, closes, maps, unmaps, released, streaming, queue_calls;
    int map_fail, queue_fail, stop_fail, no_signal, bad_caps, bad_index, bad_bytes, error_frame, no_frame;
    int source_change, event_pending, count_override, huge_buffer, order, signal_error;
    uint64_t clock_ms;
    unsigned stall_start_ms, stall_dequeue_ms;
};
static int fake_open(void *context, const char *path, int flags)
{
    struct fixture *f = context;
    assert(!strcmp(path, "injected-fixture"));
    assert(flags & O_NONBLOCK); assert(flags & O_NOFOLLOW);
    f->opens++; return 42;
}
static int fake_close(void *context, int fd)
{
    struct fixture *f = context; assert(fd == 42); f->closes++; f->order = 1; return 0;
}
static void *fake_map(void *context, int fd, size_t size, off_t offset)
{
    struct fixture *f = context; assert(fd == 42); assert(offset >= 0);
    f->maps++;
    if (f->map_fail && f->maps == f->map_fail) { errno = ENOMEM; return MAP_FAILED; }
    void *result = malloc(size); memset(result, 0x55, size); return result;
}
static int fake_unmap(void *context, void *address, size_t size)
{
    struct fixture *f = context; assert(address && size); f->unmaps++; free(address); return 0;
}
static int fail(int error) { errno = error; return -1; }
static int fake_ioctl(void *context, int fd, unsigned long command, void *argument)
{
    struct fixture *f = context; assert(fd == 42);
    if (command == VIDIOC_QUERYCAP) {
        struct v4l2_capability *caps = argument;
        caps->capabilities = V4L2_CAP_DEVICE_CAPS;
        caps->device_caps = V4L2_CAP_STREAMING | (f->bad_caps ? V4L2_CAP_VIDEO_CAPTURE_MPLANE : V4L2_CAP_VIDEO_CAPTURE);
        memcpy(caps->driver, "fixture", 8); return 0;
    }
    if (command == VIDIOC_SUBSCRIBE_EVENT) return 0;
    if (command == VIDIOC_QUERY_DV_TIMINGS) {
        if (f->no_signal) return fail(ENOLINK);
        if (f->signal_error) return fail(f->signal_error);
        struct v4l2_dv_timings *timings = argument;
        timings->type = V4L2_DV_BT_656_1120;
        timings->bt.width = 4; timings->bt.height = 2; timings->bt.pixelclock = 74250000; return 0;
    }
    if (command == VIDIOC_S_DV_TIMINGS) return 0;
    if (command == VIDIOC_S_FMT) {
        struct v4l2_format *format = argument;
        format->fmt.pix = (struct v4l2_pix_format){.width = 4, .height = 2, .pixelformat = V4L2_PIX_FMT_YUYV,
            .field = V4L2_FIELD_NONE, .bytesperline = 8, .sizeimage = 16, .colorspace = V4L2_COLORSPACE_REC709,
            .quantization = V4L2_QUANTIZATION_LIM_RANGE, .ycbcr_enc = V4L2_YCBCR_ENC_709}; return 0;
    }
    if (command == VIDIOC_REQBUFS) {
        struct v4l2_requestbuffers *request = argument;
        if (!request->count) { f->released++; return 0; }
        request->count = f->count_override ? (unsigned)f->count_override : 3; return 0;
    }
    if (command == VIDIOC_QUERYBUF) {
        struct v4l2_buffer *buffer = argument;
        buffer->length = f->huge_buffer ? VF_CAPTURE_POOL_LIMIT + 1 : 4096;
        buffer->m.offset = buffer->index * 4096; return 0;
    }
    if (command == VIDIOC_QBUF) { f->queue_calls++; return f->queue_fail ? fail(EIO) : 0; }
    if (command == VIDIOC_STREAMON) { f->clock_ms += f->stall_start_ms; f->streaming = 1; return 0; }
    if (command == VIDIOC_STREAMOFF) { if (f->stop_fail) return fail(EIO); f->streaming = 0; return 0; }
    if (command == VIDIOC_DQBUF) {
        f->clock_ms += f->stall_dequeue_ms;
        if (f->no_frame) return fail(EAGAIN);
        struct v4l2_buffer *buffer = argument;
        buffer->index = f->bad_index ? 99 : 0;
        buffer->bytesused = f->error_frame ? 0 : f->bad_bytes ? 4097 : 16;
        buffer->timestamp.tv_sec = 7; buffer->timestamp.tv_usec = 123;
        buffer->flags = V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC | (f->error_frame ? V4L2_BUF_FLAG_ERROR : 0);
        return 0;
    }
    if (command == VIDIOC_DQEVENT) {
        if (!f->event_pending) return fail(EAGAIN);
        f->event_pending = 0;
        ((struct v4l2_event *)argument)->type = V4L2_EVENT_SOURCE_CHANGE; return 0;
    }
    assert(!"unhandled fake ioctl"); return fail(EINVAL);
}
static int fake_poll(void *context, int fd, short events, int timeout, short *returned)
{
    struct fixture *f = context; assert(fd == 42 && (events & POLLPRI) && timeout >= 0);
    *returned = POLLIN | (f->source_change ? POLLPRI : 0);
    f->event_pending = f->source_change; f->source_change = 0;
    return 1;
}
static struct vf_capture *open_fixture(struct fixture *fixture)
{
    const struct vf_capture_ops ops = {.context = fixture, .open = fake_open, .close = fake_close, .ioctl = fake_ioctl,
        .map = fake_map, .unmap = fake_unmap, .poll = fake_poll};
    struct vf_capture *capture = NULL;
    assert(!vf_capture_open_with_ops(&capture, "injected-fixture", &ops));
    return capture;
}
#endif
