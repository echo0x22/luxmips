#define _POSIX_C_SOURCE 200809L
#include "vfphoto.h"
#include "src/extra/libs/png/lodepng.h"
#include "src/extra/libs/sjpg/tjpgd.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PHOTO_FILE_MAX (8U * 1024U * 1024U)
#define PHOTO_PIXEL_MAX (1920U * 1080U)

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int dimensions(unsigned w, unsigned h)
{
    return w && h && w <= 4096 && h <= 4096 && (uint64_t)w * h <= PHOTO_PIXEL_MAX;
}

static int bmp(struct vf_photo *out, const uint8_t *data, size_t size)
{
    if (size < 54 || memcmp(data, "BM", 2) || le32(data + 14) < 40 ||
        le32(data + 30) != 0 || data[26] != 1 || data[27] != 0) return -1;
    int32_t w = (int32_t)le32(data + 18), signed_height = (int32_t)le32(data + 22);
    unsigned h = signed_height < 0 ? (unsigned)(-(int64_t)signed_height) : (unsigned)signed_height;
    unsigned bpp = data[28] | (unsigned)data[29] << 8;
    if (w <= 0 || !dimensions((unsigned)w, h) || (bpp != 24 && bpp != 32)) return -1;
    uint64_t stride = (((uint64_t)(unsigned)w * bpp + 31) / 32) * 4;
    uint32_t offset = le32(data + 10);
    if (offset < 54 || (uint64_t)offset + stride * h > size) return -1;
    out->pixels = malloc((size_t)w * h * 4);
    if (!out->pixels) return -1;
    out->width = (unsigned)w; out->height = h;
    for (unsigned y = 0; y < h; y++) {
        unsigned sy = signed_height < 0 ? y : h - 1 - y;
        const uint8_t *row = data + offset + sy * stride;
        for (unsigned x = 0; x < (unsigned)w; x++) {
            const uint8_t *p = row + x * (bpp / 8);
            out->pixels[(size_t)y * (unsigned)w + x] = 0xff000000U | (uint32_t)p[2] << 16 |
                                                      (uint32_t)p[1] << 8 | p[0];
        }
    }
    return 0;
}

struct jpeg_source { const uint8_t *data; size_t size, offset; struct vf_photo *photo; };
static size_t jpeg_read(JDEC *decoder, uint8_t *destination, size_t requested)
{
    struct jpeg_source *source = decoder->device;
    size_t available = source->size - source->offset;
    if (requested > available) requested = available;
    if (destination) memcpy(destination, source->data + source->offset, requested);
    source->offset += requested;
    return requested;
}

static int jpeg_output(JDEC *decoder, void *bitmap, JRECT *rect)
{
    struct vf_photo *photo = ((struct jpeg_source *)decoder->device)->photo;
    const uint8_t *rgb = bitmap;
    if (rect->right >= photo->width || rect->bottom >= photo->height) return 0;
    for (unsigned y = rect->top; y <= rect->bottom; y++)
        for (unsigned x = rect->left; x <= rect->right; x++, rgb += 3)
            photo->pixels[(size_t)y * photo->width + x] = 0xff000000U |
                    (uint32_t)rgb[0] << 16 | (uint32_t)rgb[1] << 8 | rgb[2];
    return 1;
}

static int jpeg(struct vf_photo *out, const uint8_t *data, size_t size)
{
    struct jpeg_source source = { .data = data, .size = size, .photo = out };
    JDEC decoder;
    void *work = malloc(8192);
    if (!work) return -1;
    JRESULT result = jd_prepare(&decoder, jpeg_read, work, 8192, &source);
    unsigned scale = 0;
    if (result != JDR_OK) { free(work); return -1; }
    while (scale < 3 && ((decoder.width >> scale) > 1280 || (decoder.height >> scale) > 720)) scale++;
    out->width = decoder.width >> scale; out->height = decoder.height >> scale;
    if (!dimensions(out->width, out->height)) { free(work); return -1; }
    out->pixels = calloc((size_t)out->width * out->height, 4);
    if (!out->pixels) { free(work); return -1; }
    result = jd_decomp(&decoder, jpeg_output, (uint8_t)scale);
    free(work);
    return result == JDR_OK ? 0 : -1;
}

static int png(struct vf_photo *out, const uint8_t *data, size_t size)
{
    unsigned w = 0, h = 0;
    LodePNGState state;
    lodepng_state_init(&state);
    unsigned result = lodepng_inspect(&w, &h, &state, data, size);
    if (result || !dimensions(w, h)) { lodepng_state_cleanup(&state); return -1; }
    state.decoder.zlibsettings.max_output_size = 16U * 1024U * 1024U;
    state.decoder.max_text_size = 4096;
    state.decoder.max_icc_size = 65536;
    state.decoder.read_text_chunks = 0;
    state.decoder.remember_unknown_chunks = 0;
    uint8_t *rgba = NULL;
    result = lodepng_decode(&rgba, &w, &h, &state, data, size);
    lodepng_state_cleanup(&state);
    if (result) { free(rgba); return -1; }
    out->pixels = (uint32_t *)rgba; out->width = w; out->height = h;
    for (size_t i = 0; i < (size_t)w * h; i++) {
        uint8_t *p = rgba + i * 4;
        uint32_t argb = (uint32_t)p[3] << 24 | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
        out->pixels[i] = argb;
    }
    return 0;
}

static int fit_display(struct vf_photo *photo)
{
    /* LVGL 8 image dimensions have 11 bits. Keep decoded photos inside both
     * that representation and the actual display, including very wide images. */
    if (photo->width <= 1280 && photo->height <= 720) return 0;
    unsigned width = photo->width, height = photo->height;
    if (width > 1280) { height = (unsigned)((uint64_t)height * 1280 / width); width = 1280; }
    if (height > 720) { width = (unsigned)((uint64_t)width * 720 / height); height = 720; }
    if (!width) width = 1;
    if (!height) height = 1;
    uint32_t *pixels = malloc((size_t)width * height * 4);
    if (!pixels) return -1;
    for (unsigned y = 0; y < height; y++)
        for (unsigned x = 0; x < width; x++)
            pixels[(size_t)y * width + x] = photo->pixels[
                (size_t)((uint64_t)y * photo->height / height) * photo->width +
                (unsigned)((uint64_t)x * photo->width / width)];
    free(photo->pixels);
    photo->pixels = pixels; photo->width = width; photo->height = height;
    return 0;
}

int vf_photo_load(struct vf_photo *photo, int fd, char *error, size_t size)
{
    struct stat st;
    struct vf_photo candidate = {0};
    uint8_t *data = NULL;
    const char *message = "Unsupported or damaged image";
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 8 || st.st_size > (off_t)PHOTO_FILE_MAX) {
        message = "Image file must be between 8 bytes and 8 MiB";
        goto invalid;
    }
    size_t length = (size_t)st.st_size, have = 0;
    data = malloc(length);
    if (!data) { message = "Not enough memory for image"; goto invalid; }
    while (have < length) {
        ssize_t n = pread(fd, data + have, length - have, (off_t)have);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) goto invalid;
        have += (size_t)n;
    }
    int result = -1;
    if (!memcmp(data, "\x89PNG\r\n\x1a\n", 8)) result = png(&candidate, data, length);
    else if (data[0] == 0xff && data[1] == 0xd8) result = jpeg(&candidate, data, length);
    else if (!memcmp(data, "BM", 2)) result = bmp(&candidate, data, length);
    if (result || fit_display(&candidate)) goto invalid;
    free(data);
    vf_photo_free(photo);
    *photo = candidate;
    return 0;
invalid:
    free(data);
    vf_photo_free(&candidate);
    if (size) snprintf(error, size, "%s", message);
    return -1;
}

void vf_photo_free(struct vf_photo *photo)
{
    free(photo->pixels);
    memset(photo, 0, sizeof(*photo));
}
