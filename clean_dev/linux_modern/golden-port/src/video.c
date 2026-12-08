#define _POSIX_C_SOURCE 200809L
#include "vfvideo.h"
#include <errno.h>
#include <linux/videodev2.h>
#include <string.h>

struct conversion {
    int rgb, limited, y_scale, red_cr, green_cb, green_cr, blue_cb;
    uint32_t encoding, quantization, transfer;
    const struct vf_video_tiled422_frame *tiled;
};

static int prepare_color(const struct vf_capture_format *f, struct conversion *conversion);

static int prepare(const struct vf_capture_frame *frame, struct conversion *conversion)
{
    const struct vf_capture_format *f = &frame->format;
    if (!frame->data || !f->width || !f->height || f->width > 1920 || f->height > 1080 ||
        !f->image_size || f->image_size > VF_CAPTURE_POOL_LIMIT / 2 ||
        frame->mapped_size > VF_CAPTURE_POOL_LIMIT || frame->bytes_used > frame->mapped_size ||
        frame->bytes_used > f->image_size) return -EINVAL;
    if (f->field != V4L2_FIELD_NONE) return -ENOTSUP;
    uint64_t minimum = (uint64_t)f->stride * f->height;
    if (f->fourcc == V4L2_PIX_FMT_YUYV) {
        if ((f->width & 1) || f->stride < f->width * 2) return -EINVAL;
    } else if (f->fourcc == V4L2_PIX_FMT_NV12) {
        if ((f->width & 1) || (f->height & 1) || f->stride < f->width) return -EINVAL;
        minimum = minimum * 3 / 2;
    } else if (f->fourcc == V4L2_PIX_FMT_RGB32 || f->fourcc == V4L2_PIX_FMT_BGR32) {
        if (f->stride < f->width * 4) return -EINVAL;
        conversion->rgb = 1;
    } else return -ENOTSUP;
    if (minimum > frame->bytes_used) return -EMSGSIZE;
    return prepare_color(f,conversion);
}

static int prepare_color(const struct vf_capture_format *f, struct conversion *conversion)
{
    if (f->colorspace != V4L2_COLORSPACE_SMPTE170M && f->colorspace != V4L2_COLORSPACE_REC709 &&
        f->colorspace != V4L2_COLORSPACE_SRGB && f->colorspace != V4L2_COLORSPACE_JPEG) return -ENOTSUP;
    conversion->transfer = f->transfer_function == V4L2_XFER_FUNC_DEFAULT ?
        V4L2_MAP_XFER_FUNC_DEFAULT(f->colorspace) : f->transfer_function;
    if (conversion->transfer != V4L2_XFER_FUNC_709 && conversion->transfer != V4L2_XFER_FUNC_SRGB) return -ENOTSUP;
    conversion->quantization = f->quantization == V4L2_QUANTIZATION_DEFAULT ?
        ((conversion->rgb || f->colorspace == V4L2_COLORSPACE_JPEG) ?
         V4L2_QUANTIZATION_FULL_RANGE : V4L2_QUANTIZATION_LIM_RANGE) : f->quantization;
    if (conversion->quantization != V4L2_QUANTIZATION_FULL_RANGE &&
        conversion->quantization != V4L2_QUANTIZATION_LIM_RANGE) return -ENOTSUP;
    conversion->limited = conversion->quantization == V4L2_QUANTIZATION_LIM_RANGE;
    conversion->y_scale = conversion->limited ? 76309 : 65536;
    if (conversion->rgb) return 0;
    conversion->encoding = f->ycbcr_encoding == V4L2_YCBCR_ENC_DEFAULT ?
        V4L2_MAP_YCBCR_ENC_DEFAULT(f->colorspace) : f->ycbcr_encoding;
    if (conversion->encoding == V4L2_YCBCR_ENC_601) {
        conversion->red_cr = conversion->limited ? 104597 : 91881;
        conversion->green_cb = conversion->limited ? -25675 : -22553;
        conversion->green_cr = conversion->limited ? -53279 : -46802;
        conversion->blue_cb = conversion->limited ? 132201 : 116130;
    } else if (conversion->encoding == V4L2_YCBCR_ENC_709) {
        conversion->red_cr = conversion->limited ? 117489 : 103206;
        conversion->green_cb = conversion->limited ? -13975 : -12276;
        conversion->green_cr = conversion->limited ? -34925 : -30679;
        conversion->blue_cb = conversion->limited ? 138438 : 121609;
    } else return -ENOTSUP;
    return 0;
}

static unsigned component(int value)
{
    if (value <= 0) return 0;
    if (value >= 255 * 65536) return 255;
    return (unsigned)(value + 32768) / 65536;
}

static uint32_t pixel(const struct vf_capture_frame *frame, const struct conversion *c, unsigned x, unsigned y)
{
    const struct vf_capture_format *f = &frame->format;
    const unsigned char *bytes = frame->data, *row = bytes + (size_t)y * f->stride;
    unsigned r, g, b;
    if (c->rgb) {
        row += (size_t)x * 4;
        r = row[f->fourcc == V4L2_PIX_FMT_RGB32 ? 1 : 2];
        g = row[f->fourcc == V4L2_PIX_FMT_RGB32 ? 2 : 1];
        b = row[f->fourcc == V4L2_PIX_FMT_RGB32 ? 3 : 0];
        if (c->limited) {
            r = component(((int)r - 16) * c->y_scale);
            g = component(((int)g - 16) * c->y_scale);
            b = component(((int)b - 16) * c->y_scale);
        }
    } else {
        int luma, cb, cr;
        if (c->tiled) {
            uint32_t offset = vf_tile_sample_offset(&c->tiled->layout,x,y);
            const unsigned char *y_plane = c->tiled->luma, *uv_plane = c->tiled->chroma;
            luma = y_plane[offset]; cb = uv_plane[offset & ~1U]; cr = uv_plane[(offset & ~1U) + 1];
        } else if (f->fourcc == V4L2_PIX_FMT_YUYV) {
            row += (size_t)(x / 2) * 4;
            luma = row[(x & 1) * 2]; cb = row[1]; cr = row[3];
        } else {
            const unsigned char *chroma = bytes + (size_t)f->stride * f->height + (size_t)(y / 2) * f->stride + (x / 2) * 2;
            luma = row[x]; cb = chroma[0]; cr = chroma[1];
        }
        luma = (luma - (c->limited ? 16 : 0)) * c->y_scale;
        cb -= 128; cr -= 128;
        r = component(luma + c->red_cr * cr);
        g = component(luma + c->green_cb * cb + c->green_cr * cr);
        b = component(luma + c->blue_cb * cb);
    }
    return 0xff000000U | (r << 16) | (g << 8) | b;
}

static int overlap(const void *a, size_t a_size, const void *b, size_t b_size)
{
    uintptr_t first = (uintptr_t)a, second = (uintptr_t)b;
    if (a_size > UINTPTR_MAX - first || b_size > UINTPTR_MAX - second) return 1;
    return first < second + b_size && second < first + a_size;
}

static int present_prepared(const struct vf_capture_frame *frame, struct vf_surface *surface,
                            uint32_t *scratch, const struct conversion *conversion, struct vf_video_result *result)
{
    unsigned width = surface->width, height = surface->height;
    if ((uint64_t)frame->format.width * height > (uint64_t)frame->format.height * width)
        height = (unsigned)((uint64_t)frame->format.height * width / frame->format.width);
    else width = (unsigned)((uint64_t)frame->format.width * height / frame->format.height);
    if (!width) width = 1;
    if (!height) height = 1;
    unsigned left = (surface->width - width) / 2, top = (surface->height - height) / 2;
    unsigned x_step = frame->format.width / width, x_remainder = frame->format.width % width;
    for (unsigned y = 0; y < surface->height; ++y) {
        for (unsigned x = 0; x < surface->width; ++x) scratch[x] = 0xff000000U;
        if (y >= top && y < top + height) {
            unsigned source_y = (unsigned)((uint64_t)(y - top) * frame->format.height / height);
            unsigned source_x = 0, remainder = 0;
            for (unsigned x = 0; x < width; ++x) {
                scratch[left + x] = pixel(frame, conversion, source_x, source_y);
                source_x += x_step;
                remainder += x_remainder;
                if (remainder >= width) { remainder -= width; ++source_x; }
            }
        }
        /* Format and bounds were validated before the first write. The single
         * event-loop owner must not mutate the surface during presentation. */
        if (vf_surface_blit(surface, 0, (int)y, surface->width, 1, scratch)) return -EIO;
    }
    if (result) *result = (struct vf_video_result){.x = left, .y = top, .width = width, .height = height,
        .colorspace = frame->format.colorspace, .transfer_function = conversion->transfer,
        .source_encoding = conversion->encoding, .source_quantization = conversion->quantization};
    return 0;
}

int vf_video_present(const struct vf_capture_frame *frame, struct vf_surface *surface,
                      uint32_t *scratch, size_t scratch_count, struct vf_video_result *result)
{
    if (!frame || !surface || !scratch || vf_surface_validate(surface)) return -EINVAL;
    if (scratch_count < surface->width) return -ENOSPC;
    struct conversion conversion = {0};
    int error = prepare(frame, &conversion);
    if (error) return error;
    size_t scratch_bytes = (size_t)surface->width * sizeof(*scratch);
    if (overlap(frame->data, frame->mapped_size, surface->data, surface->length) ||
        overlap(frame->data, frame->mapped_size, scratch, scratch_bytes) ||
        overlap(surface->data, surface->length, scratch, scratch_bytes)) return -EINVAL;
    return present_prepared(frame,surface,scratch,&conversion,result);
}

int vf_video_present_tiled422(const struct vf_video_tiled422_frame *frame, struct vf_surface *surface,
                               uint32_t *scratch, size_t scratch_count, struct vf_video_result *result)
{
    if (!frame || !surface || !scratch || vf_surface_validate(surface) || vf_tile_plan_validate(&frame->layout) ||
        (frame->layout.width & 1) || !frame->luma || !frame->chroma ||
        frame->luma_bytes > VF_CAPTURE_POOL_LIMIT || frame->chroma_bytes > VF_CAPTURE_POOL_LIMIT) return -EINVAL;
    if (scratch_count < surface->width) return -ENOSPC;
    if (frame->luma_bytes < frame->layout.plane_bytes || frame->chroma_bytes < frame->layout.plane_bytes) return -EMSGSIZE;
    if (frame->field != V4L2_FIELD_NONE) return -ENOTSUP;
    struct vf_capture_frame view = {.data = frame->luma, .mapped_size = frame->luma_bytes,
        .format = {.width = frame->layout.width, .height = frame->layout.height,
            .colorspace = frame->colorspace, .ycbcr_encoding = frame->ycbcr_encoding,
            .quantization = frame->quantization, .transfer_function = frame->transfer_function}};
    struct conversion conversion = {.tiled = frame};
    int error = prepare_color(&view.format,&conversion);
    if (error) return error;
    size_t scratch_bytes = (size_t)surface->width * sizeof(*scratch);
    if (overlap(frame->luma,frame->luma_bytes,surface->data,surface->length) ||
        overlap(frame->chroma,frame->chroma_bytes,surface->data,surface->length) ||
        overlap(frame->luma,frame->luma_bytes,scratch,scratch_bytes) ||
        overlap(frame->chroma,frame->chroma_bytes,scratch,scratch_bytes) ||
        overlap(surface->data,surface->length,scratch,scratch_bytes)) return -EINVAL;
    return present_prepared(&view,surface,scratch,&conversion,result);
}
