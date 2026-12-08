#define _POSIX_C_SOURCE 200809L
#include "vfcapture.h"
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <linux/videodev2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static uint64_t now_ms(void)
{
    struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}
static int integer(const char *text, int maximum)
{
    char *end; errno = 0; long value = strtol(text, &end, 10);
    return errno || end == text || *end || value < 1 || value > maximum ? -1 : (int)value;
}
static int save_frame(const char *path, const struct vf_capture_frame *frame)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return -errno;
    size_t written = 0;
    int result = 0;
    while (written < frame->bytes_used) {
        ssize_t count = write(fd, (const unsigned char *)frame->data + written, frame->bytes_used - written);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { result = -(errno ? errno : EIO); break; }
        written += (size_t)count;
    }
    if (!result && fsync(fd)) result = -errno;
    if (close(fd) && !result) result = -errno;
    if (result) unlink(path);
    return result;
}
static void usage(const char *name)
{
    fprintf(stderr, "Usage: %s --video PATH probe|frame [options]\n"
        "  --output PATH     New raw-frame file for frame command; never overwrite\n"
        "  --format FORMAT   yuyv (default), nv12, rgb32, bgr32 or mjpeg\n"
        "  --width N         Requested width, max 1920 (default 1280)\n"
        "  --height N        Requested height, max 1080 (default 720)\n"
        "  --timeout-ms N    First-frame deadline, max 60000 (default 3000)\n"
        "Actual V4L2 format/timing metadata is returned as JSON.\n", name);
}
int main(int argc, char **argv)
{
    const char *path = NULL, *output = NULL, *format_name = "yuyv";
    int width = 1280, height = 720, timeout = 3000;
    static const struct option options[] = {
        {"video", required_argument, NULL, 'v'}, {"output", required_argument, NULL, 'o'},
        {"format", required_argument, NULL, 'f'}, {"width", required_argument, NULL, 'w'},
        {"height", required_argument, NULL, 'h'}, {"timeout-ms", required_argument, NULL, 't'},
        {"help", no_argument, NULL, 'H'}, {NULL, 0, NULL, 0}
    };
    int option;
    while ((option = getopt_long(argc, argv, "", options, NULL)) != -1) {
        switch (option) {
        case 'v': path = optarg; break;
        case 'o': output = optarg; break;
        case 'f': format_name = optarg; break;
        case 'w': width = integer(optarg, 1920); break;
        case 'h': height = integer(optarg, 1080); break;
        case 't': timeout = integer(optarg, 60000); break;
        case 'H': usage(argv[0]); return 0;
        default: usage(argv[0]); return 2;
        }
    }
    if (!path || optind + 1 != argc || width < 0 || height < 0 || timeout < 0) { usage(argv[0]); return 2; }
    int probing = !strcmp(argv[optind], "probe");
    if ((!probing && strcmp(argv[optind], "frame")) || (!probing && !output) || (probing && output)) { usage(argv[0]); return 2; }
    uint32_t fourcc = !strcmp(format_name, "yuyv") ? V4L2_PIX_FMT_YUYV : !strcmp(format_name, "nv12") ? V4L2_PIX_FMT_NV12 :
        !strcmp(format_name, "rgb32") ? V4L2_PIX_FMT_RGB32 : !strcmp(format_name, "bgr32") ? V4L2_PIX_FMT_BGR32 :
        !strcmp(format_name, "mjpeg") ? V4L2_PIX_FMT_MJPEG : 0;
    if (!fourcc) { usage(argv[0]); return 2; }
    struct vf_capture *capture = NULL;
    int result = vf_capture_open(&capture, path);
    if (result) goto done;
    struct vf_capture_caps caps;
    result = vf_capture_probe(capture, &caps);
    if (result) goto done;
    if (probing) {
        printf("{\"streaming\":true,\"source_events\":%s,\"digital_timings\":%s,\"signal_locked\":%s,"
               "\"signal_width\":%u,\"signal_height\":%u,\"pixel_clock\":%llu,\"interlaced\":%s,\"signal_error\":%d}\n",
               caps.source_events ? "true" : "false", caps.digital_timings ? "true" : "false", caps.signal_locked ? "true" : "false",
               caps.signal_width, caps.signal_height, (unsigned long long)caps.pixel_clock, caps.interlaced ? "true" : "false", caps.signal_error);
    } else {
        struct vf_capture_format requested = {.width = (uint32_t)width, .height = (uint32_t)height, .fourcc = fourcc};
        result = vf_capture_start(capture, &requested, NULL);
        if (result) goto done;
        uint64_t deadline = now_ms() + (unsigned)timeout;
        int captured = 0;
        while (now_ms() < deadline) {
            unsigned remaining = (unsigned)(deadline - now_ms());
            int ready = vf_capture_wait(capture, remaining > 100 ? 100 : remaining);
            if (ready < 0) { result = ready; break; }
            if (ready & VF_CAPTURE_SOURCE_CHANGED) { result = -EAGAIN; break; }
            if (!(ready & VF_CAPTURE_FRAME_READY)) continue;
            struct vf_capture_frame frame;
            result = vf_capture_dequeue(capture, &frame);
            if (result == -EBADMSG || !result) { result = 0; continue; }
            if (result < 0) break;
            result = save_frame(output, &frame);
            struct vf_capture_frame metadata = frame;
            int released = vf_capture_release(capture, &frame);
            if (!result) result = released;
            if (result) break;
            printf("{\"width\":%u,\"height\":%u,\"fourcc\":%u,\"stride\":%u,\"field\":%u,\"bytes\":%zu,"
                   "\"colorspace\":%u,\"ycbcr_encoding\":%u,\"quantization\":%u,\"transfer_function\":%u,"
                   "\"timestamp_ns\":%llu,\"timestamp_monotonic\":%s,\"generation\":%llu,\"sequence\":%u}\n",
                   metadata.format.width, metadata.format.height, metadata.format.fourcc, metadata.format.stride, metadata.format.field, metadata.bytes_used,
                   metadata.format.colorspace, metadata.format.ycbcr_encoding, metadata.format.quantization, metadata.format.transfer_function,
                   (unsigned long long)metadata.timestamp_ns, metadata.timestamp_monotonic ? "true" : "false", (unsigned long long)metadata.generation, metadata.sequence);
            captured = 1; break;
        }
        if (!captured && !result) result = -ETIMEDOUT;
        int stopped = vf_capture_stop(capture);
        if (!result) result = stopped;
    }
done:
    {
        int destroyed = vf_capture_destroy(&capture);
        if (!result) result = destroyed;
    }
    if (result) fprintf(stderr, "Capture failed: %s (%d)\n", strerror(-result), -result);
    return result ? 1 : 0;
}
