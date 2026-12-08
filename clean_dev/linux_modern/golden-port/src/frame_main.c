#define _POSIX_C_SOURCE 200809L
#include "vfvideo.h"
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <linux/videodev2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int integer(const char *text, unsigned maximum)
{
    char *end; errno = 0; unsigned long value = strtoul(text, &end, 10);
    return errno || end == text || *end || !value || value > maximum ? -1 : (int)value;
}
static int read_frame(const char *path, unsigned char **data, size_t *size)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return -errno;
    struct stat status;
    int error = fstat(fd, &status) ? -errno : 0;
    if (!error && (!S_ISREG(status.st_mode) || status.st_size < 1 || status.st_size > VF_CAPTURE_POOL_LIMIT / 2)) error = -EINVAL;
    unsigned char *bytes = error ? NULL : malloc((size_t)status.st_size);
    if (!error && !bytes) error = -ENOMEM;
    size_t offset = 0;
    while (!error && offset < (size_t)status.st_size) {
        ssize_t count = read(fd, bytes + offset, (size_t)status.st_size - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { error = count < 0 ? -errno : -ESTALE; break; }
        offset += (size_t)count;
    }
    if (!error) {
        unsigned char extra;
        ssize_t count;
        do { count = read(fd, &extra, 1); } while (count < 0 && errno == EINTR);
        if (count) error = count < 0 ? -errno : -ESTALE;
    }
    if (close(fd) && !error) error = -errno;
    if (error) free(bytes);
    else { *data = bytes; *size = offset; }
    return error;
}
static int write_all(int fd, const void *bytes, size_t size)
{
    size_t offset = 0;
    while (offset < size) {
        ssize_t count = write(fd, (const unsigned char *)bytes + offset, size - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return -(errno ? errno : EIO);
        offset += (size_t)count;
    }
    return 0;
}
static int save_ppm(const char *path, const struct vf_surface *surface, unsigned char *row)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return -errno;
    char header[64];
    int length = snprintf(header, sizeof(header), "P6\n%u %u\n255\n", surface->width, surface->height);
    int result = write_all(fd, header, (size_t)length);
    for (unsigned y = 0; !result && y < surface->height; ++y) {
        for (unsigned x = 0; x < surface->width; ++x) {
            uint32_t value;
            memcpy(&value, surface->data + (size_t)y * surface->stride + (size_t)x * 4, 4);
            row[x * 3] = value >> 16; row[x * 3 + 1] = value >> 8; row[x * 3 + 2] = value;
        }
        result = write_all(fd, row, (size_t)surface->width * 3);
    }
    if (!result && fsync(fd)) result = -errno;
    if (close(fd) && !result) result = -errno;
    if (result) unlink(path);
    return result;
}
static void usage(const char *name)
{
    fprintf(stderr, "Usage: %s --input RAW --output NEW.ppm --width N --height N\n"
        "  --format yuyv|nv12|rgb32|bgr32|tile422-32x16|tile422-16x32\n"
        "  --colorspace 170m|709|srgb|jpeg [--stride N (required for linear only)]\n"
        "  [--encoding default|601|709] [--range default|full|limited]\n"
        "  [--transfer default|709|srgb] [--output-width N] [--output-height N]\n"
        "Progressive SDR raw-frame preview only. Use actual negotiated metadata.\n"
        "Tiled files contain exactly one padded Y plane then one padded Cb/Cr plane.\n"
        "Input must be a regular file <=8 MiB. Output is new mode0600 PPM, default1280x720.\n", name);
}
int main(int argc, char **argv)
{
    const char *input = NULL, *output = NULL;
    int width = -1, height = -1, stride = -1, stride_seen = 0, tiled_kind = -1, output_width = 1280, output_height = 720;
    unsigned fourcc = 0, colorspace = 0, encoding = 0, quantization = 0, transfer = 0;
    static const struct option options[] = {
        {"input", required_argument, NULL, 'i'}, {"output", required_argument, NULL, 'o'},
        {"width", required_argument, NULL, 'w'}, {"height", required_argument, NULL, 'h'},
        {"stride", required_argument, NULL, 's'}, {"format", required_argument, NULL, 'f'},
        {"colorspace", required_argument, NULL, 'c'}, {"encoding", required_argument, NULL, 'e'},
        {"range", required_argument, NULL, 'r'}, {"transfer", required_argument, NULL, 't'},
        {"output-width", required_argument, NULL, 'W'}, {"output-height", required_argument, NULL, 'H'},
        {"help", no_argument, NULL, '?'}, {NULL, 0, NULL, 0}};
    int option;
    while ((option = getopt_long(argc, argv, "", options, NULL)) != -1) {
        switch (option) {
        case 'i': input = optarg; break;
        case 'o': output = optarg; break;
        case 'w': width = integer(optarg, 1920); break;
        case 'h': height = integer(optarg, 1080); break;
        case 's': stride = integer(optarg, 65536); stride_seen = 1; break;
        case 'W': output_width = integer(optarg, 1920); break;
        case 'H': output_height = integer(optarg, 1080); break;
        case 'f':
            tiled_kind = !strcmp(optarg,"tile422-32x16") ? VF_TILE_32X16 :
                !strcmp(optarg,"tile422-16x32") ? VF_TILE_16X32 : -1;
            fourcc = !strcmp(optarg, "yuyv") ? V4L2_PIX_FMT_YUYV : !strcmp(optarg, "nv12") ? V4L2_PIX_FMT_NV12 :
                !strcmp(optarg, "rgb32") ? V4L2_PIX_FMT_RGB32 : !strcmp(optarg, "bgr32") ? V4L2_PIX_FMT_BGR32 : 0;
            if (!fourcc && tiled_kind < 0) goto invalid;
            break;
        case 'c':
            colorspace = !strcmp(optarg, "170m") ? V4L2_COLORSPACE_SMPTE170M : !strcmp(optarg, "709") ? V4L2_COLORSPACE_REC709 :
                !strcmp(optarg, "srgb") ? V4L2_COLORSPACE_SRGB : !strcmp(optarg, "jpeg") ? V4L2_COLORSPACE_JPEG : 0;
            if (!colorspace) goto invalid;
            break;
        case 'e':
            if (!strcmp(optarg, "default")) encoding = 0;
            else if (!strcmp(optarg, "601")) encoding = V4L2_YCBCR_ENC_601;
            else if (!strcmp(optarg, "709")) encoding = V4L2_YCBCR_ENC_709;
            else goto invalid;
            break;
        case 'r':
            if (!strcmp(optarg, "default")) quantization = 0;
            else if (!strcmp(optarg, "full")) quantization = V4L2_QUANTIZATION_FULL_RANGE;
            else if (!strcmp(optarg, "limited")) quantization = V4L2_QUANTIZATION_LIM_RANGE;
            else goto invalid;
            break;
        case 't':
            if (!strcmp(optarg, "default")) transfer = 0;
            else if (!strcmp(optarg, "709")) transfer = V4L2_XFER_FUNC_709;
            else if (!strcmp(optarg, "srgb")) transfer = V4L2_XFER_FUNC_SRGB;
            else goto invalid;
            break;
        case '?':
            usage(argv[0]); return argc == 2 && !strcmp(argv[1], "--help") ? 0 : 2;
        default: goto invalid;
        }
    }
    if (!input || !output || (!fourcc && tiled_kind < 0) || !colorspace || width < 1 || height < 1 ||
        (tiled_kind < 0 ? stride < 1 : stride_seen) ||
        output_width < 1 || output_height < 1 || optind != argc) goto invalid;
    unsigned char *bytes = NULL; size_t size = 0;
    int result = read_frame(input, &bytes, &size);
    if (result) { fprintf(stderr, "Read failed: %s\n", strerror(-result)); return 1; }
    struct vf_surface surface = {.length = (size_t)output_width * output_height * 4, .stride = (size_t)output_width * 4,
        .width = (unsigned)output_width, .height = (unsigned)output_height, .red = 16, .green = 8, .blue = 0, .alpha = 24};
    surface.data = malloc(surface.length);
    uint32_t *scratch = malloc(surface.stride);
    struct vf_capture_frame frame = {.data = bytes, .mapped_size = size, .bytes_used = size,
        .format = {.width = (unsigned)width, .height = (unsigned)height, .stride = (unsigned)stride,
        .image_size = (uint32_t)size, .fourcc = fourcc, .field = V4L2_FIELD_NONE, .colorspace = colorspace,
        .ycbcr_encoding = encoding, .quantization = quantization, .transfer_function = transfer}};
    struct vf_video_result info;
    result = !surface.data || !scratch ? -ENOMEM : 0;
    if (!result && tiled_kind < 0) result = vf_video_present(&frame,&surface,scratch,surface.width,&info);
    if (!result && tiled_kind >= 0) {
        struct vf_video_tiled422_frame tiled = {.field = V4L2_FIELD_NONE, .colorspace = colorspace,
            .ycbcr_encoding = encoding, .quantization = quantization, .transfer_function = transfer};
        result = vf_tile_plan_make((enum vf_tile_kind)tiled_kind,(unsigned)width,(unsigned)height,&tiled.layout);
        if (!result && size != (size_t)tiled.layout.plane_bytes * 2) result = -EMSGSIZE;
        if (!result) {
            tiled.luma = bytes; tiled.chroma = bytes + tiled.layout.plane_bytes;
            tiled.luma_bytes = tiled.chroma_bytes = tiled.layout.plane_bytes;
            result = vf_video_present_tiled422(&tiled,&surface,scratch,surface.width,&info);
        }
    }
    if (!result) result = save_ppm(output, &surface, (unsigned char *)scratch);
    if (!result) printf("{\"software_preview\":true,\"device_io\":false,\"width\":%u,\"height\":%u,"
        "\"active_x\":%u,\"active_y\":%u,\"active_width\":%u,\"active_height\":%u,"
        "\"colorspace\":%u,\"transfer_function\":%u,\"source_encoding\":%u,\"source_quantization\":%u,"
        "\"source_layout\":\"%s\"}\n",
        surface.width, surface.height, info.x, info.y, info.width, info.height,
        info.colorspace, info.transfer_function, info.source_encoding, info.source_quantization,
        tiled_kind == VF_TILE_32X16 ? "tile422-32x16" : tiled_kind == VF_TILE_16X32 ? "tile422-16x32" : "linear");
    else fprintf(stderr, "Preview failed: %s\n", strerror(-result));
    free(scratch); free(surface.data); free(bytes);
    return result ? 1 : 0;
invalid:
    usage(argv[0]); return 2;
}
