#define _POSIX_C_SOURCE 200809L
#include "vfvideo.h"
#include <assert.h>
#include <errno.h>
#include <linux/videodev2.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct vf_capture_frame frame(const unsigned char *data, size_t size, unsigned fourcc,
                                     unsigned width, unsigned height, unsigned stride)
{
    return (struct vf_capture_frame){.data = data, .mapped_size = size, .bytes_used = size,
        .format = {.width = width, .height = height, .stride = stride, .image_size = size,
        .fourcc = fourcc, .field = V4L2_FIELD_NONE, .colorspace = V4L2_COLORSPACE_REC709}};
}
static struct vf_surface surface(void *data, size_t length, unsigned width, unsigned height, unsigned stride)
{
    return (struct vf_surface){.data = data, .length = length, .stride = stride, .width = width, .height = height,
        .red = 16, .green = 8, .blue = 0, .alpha = 24};
}
static unsigned clip(double value)
{
    return value < 0 ? 0 : value > 255 ? 255 : (unsigned)floor(value + 0.5);
}
static unsigned difference(unsigned a, unsigned b) { return a > b ? a - b : b - a; }

static void matrices_against_equations(void)
{
    static const unsigned values[] = {0,16,17,64,128,235,240,255};
    unsigned char input[4] = {0}; uint32_t output[2], scratch[2];
    struct vf_capture_frame f = frame(input, sizeof(input), V4L2_PIX_FMT_YUYV, 2, 1, 4);
    struct vf_surface s = surface(output, sizeof(output), 2, 1, 8);
    for (unsigned matrix = 0; matrix < 2; ++matrix) for (unsigned limited = 0; limited < 2; ++limited) {
        f.format.ycbcr_encoding = matrix ? V4L2_YCBCR_ENC_709 : V4L2_YCBCR_ENC_601;
        f.format.quantization = limited ? V4L2_QUANTIZATION_LIM_RANGE : V4L2_QUANTIZATION_FULL_RANGE;
        double kr = matrix ? 0.2126 : 0.299, kb = matrix ? 0.0722 : 0.114, kg = 1 - kr - kb;
        for (unsigned yi = 0; yi < 8; ++yi) for (unsigned ui = 0; ui < 8; ++ui) for (unsigned vi = 0; vi < 8; ++vi) {
            input[0] = input[2] = values[yi]; input[1] = values[ui]; input[3] = values[vi];
            assert(!vf_video_present(&f, &s, scratch, 2, NULL));
            double y = limited ? ((double)input[0] - 16) * 255 / 219 : input[0];
            double cb = ((double)input[1] - 128) * (limited ? 255. / 224 : 1.);
            double cr = ((double)input[3] - 128) * (limited ? 255. / 224 : 1.);
            unsigned r = clip(y + 2 * (1 - kr) * cr), b = clip(y + 2 * (1 - kb) * cb);
            unsigned g = clip(y - 2 * kb * (1 - kb) / kg * cb - 2 * kr * (1 - kr) / kg * cr);
            assert(difference((output[0] >> 16) & 255, r) <= 1);
            assert(difference((output[0] >> 8) & 255, g) <= 1);
            assert(difference(output[0] & 255, b) <= 1);
            assert(output[0] == output[1] && (output[0] >> 24) == 255);
        }
    }
}
static void layout_ranges_and_metadata(void)
{
    unsigned char input[32] = {0}; uint32_t output[4], scratch[2];
    struct vf_capture_frame f = frame(input, 12, V4L2_PIX_FMT_NV12, 2, 2, 4);
    struct vf_surface s = surface(output, sizeof(output), 2, 2, 8);
    input[0] = 16; input[1] = 235; input[4] = 235; input[5] = 16;
    input[8] = input[9] = 128; input[2] = input[3] = input[6] = input[7] = 255;
    struct vf_video_result result;
    assert(!vf_video_present(&f, &s, scratch, 2, &result));
    assert(output[0] == 0xff000000 && output[1] == 0xffffffff && output[2] == 0xffffffff && output[3] == 0xff000000);
    assert(result.source_encoding == V4L2_YCBCR_ENC_709 && result.source_quantization == V4L2_QUANTIZATION_LIM_RANGE);
    assert(result.transfer_function == V4L2_XFER_FUNC_709 && result.colorspace == V4L2_COLORSPACE_REC709);
    f = frame(input, 8, V4L2_PIX_FMT_BGR32, 2, 1, 8); f.format.colorspace = V4L2_COLORSPACE_SRGB;
    s.height = 1;
    memcpy(input, (unsigned char[]){0x33,0x22,0x11,0,0xcc,0xbb,0xaa,0}, 8);
    assert(!vf_video_present(&f, &s, scratch, 2, &result));
    assert(output[0] == 0xff112233 && output[1] == 0xffaabbcc && result.transfer_function == V4L2_XFER_FUNC_SRGB);
    f.format.fourcc = V4L2_PIX_FMT_RGB32;
    memcpy(input, (unsigned char[]){0,0x11,0x22,0x33,0,0xaa,0xbb,0xcc}, 8);
    assert(!vf_video_present(&f, &s, scratch, 2, NULL));
    assert(output[0] == 0xff112233 && output[1] == 0xffaabbcc);
    f.format.quantization = V4L2_QUANTIZATION_LIM_RANGE;
    memcpy(input, (unsigned char[]){0,16,16,16,0,235,235,235}, 8);
    assert(!vf_video_present(&f, &s, scratch, 2, NULL));
    assert(output[0] == 0xff000000 && output[1] == 0xffffffff);
}
static void letterbox_flip_and_guards(void)
{
    unsigned char input[] = {0,0,255,0,255,0,0,0};
    unsigned char output[160]; uint32_t scratch[4];
    memset(output, 0x55, sizeof(output));
    struct vf_capture_frame f = frame(input, sizeof(input), V4L2_PIX_FMT_BGR32, 2, 1, 8);
    f.format.colorspace = V4L2_COLORSPACE_SRGB;
    struct vf_surface s = surface(output, sizeof(output), 4, 4, 24);
    s.xoffset = s.yoffset = 1; s.flip_x = 1;
    struct vf_video_result result;
    assert(!vf_video_present(&f, &s, scratch, 4, &result));
    assert(result.x == 0 && result.y == 1 && result.width == 4 && result.height == 2);
    uint32_t top, left, right;
    memcpy(&top, output + 28, 4); memcpy(&left, output + 52, 4); memcpy(&right, output + 64, 4);
    assert(top == 0xff000000 && left == 0xff0000ff && right == 0xffff0000);
    assert(output[27] == 0x55 && output[44] == 0x55 && output[68] == 0x55 && output[116] == 0x55);
}
static void failures_leave_destination_unchanged(void)
{
    unsigned char input[16] = {0}; uint32_t output[4], scratch[2];
    struct vf_capture_frame f = frame(input, 8, V4L2_PIX_FMT_YUYV, 2, 2, 4), good = f;
    struct vf_surface s = surface(output, sizeof(output), 2, 2, 8);
    memset(output, 0x55, sizeof(output));
    for (unsigned variant = 0; variant < 11; ++variant) {
        f = good;
        switch (variant) {
        case 0: f.bytes_used--; break;
        case 1: f.mapped_size--; break;
        case 2: f.format.stride = 3; break;
        case 3: f.format.field = V4L2_FIELD_INTERLACED; break;
        case 4: f.format.fourcc = V4L2_PIX_FMT_MJPEG; break;
        case 5: f.format.colorspace = V4L2_COLORSPACE_DEFAULT; break;
        case 6: f.format.transfer_function = V4L2_XFER_FUNC_SMPTE2084; break;
        case 7: f.format.colorspace = V4L2_COLORSPACE_BT2020; break;
        case 8: f.format.width = UINT32_MAX; break;
        case 9: f.format.ycbcr_encoding = V4L2_YCBCR_ENC_XV709; break;
        case 10: f.format.quantization = 99; break;
        }
        assert(vf_video_present(&f, &s, scratch, 2, NULL) < 0);
        for (unsigned i = 0; i < 4; ++i) assert(output[i] == 0x55555555);
    }
    f = good;
    assert(vf_video_present(&f, &s, scratch, 1, NULL) == -ENOSPC);
    assert(vf_video_present(&f, &s, output, 4, NULL) == -EINVAL);
    assert(vf_video_present(&f, &s, (uint32_t *)input, 2, NULL) == -EINVAL);
    f.data = output; f.mapped_size = sizeof(output);
    assert(vf_video_present(&f, &s, scratch, 2, NULL) == -EINVAL);
}
static void fractional_scale_coordinates(void)
{
    unsigned char input[17 * 11 * 4]; uint32_t output[19 * 13], scratch[19];
    for (unsigned y = 0; y < 11; ++y) for (unsigned x = 0; x < 17; ++x) {
        size_t at = (y * 17 + x) * 4;
        input[at] = 0; input[at + 1] = y * 21; input[at + 2] = x * 11; input[at + 3] = 0;
    }
    struct vf_capture_frame f = frame(input, sizeof(input), V4L2_PIX_FMT_BGR32, 17, 11, 17 * 4);
    f.format.colorspace = V4L2_COLORSPACE_SRGB;
    for (unsigned width = 1; width <= 19; ++width) for (unsigned height = 1; height <= 13; ++height) {
        struct vf_surface s = surface(output, sizeof(output), width, height, width * 4);
        struct vf_video_result r;
        assert(!vf_video_present(&f, &s, scratch, 19, &r));
        for (unsigned y = 0; y < height; ++y) for (unsigned x = 0; x < width; ++x) {
            uint32_t expected = 0xff000000;
            if (x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height) {
                unsigned sx = (x - r.x) * 17 / r.width, sy = (y - r.y) * 11 / r.height;
                expected |= (sx * 11) << 16; expected |= (sy * 21) << 8;
            }
            assert(output[y * width + x] == expected);
        }
    }
}
static void tiled422_matches_linear(void)
{
    enum { WIDTH = 66, HEIGHT = 35, OUT_WIDTH = 83, OUT_HEIGHT = 47 };
    unsigned char linear[WIDTH * HEIGHT * 2] = {0};
    uint32_t actual[OUT_WIDTH * OUT_HEIGHT], expected[OUT_WIDTH * OUT_HEIGHT], scratch[OUT_WIDTH];
    const unsigned output_sizes[][2] = {{66,35},{83,47},{17,11},{1,1},{5,43}};
    struct vf_capture_frame plain = frame(linear,sizeof(linear),V4L2_PIX_FMT_YUYV,WIDTH,HEIGHT,WIDTH*2);
    for (unsigned kind = 0; kind < 2; ++kind) {
        struct vf_video_tiled422_frame tiled = {.field = V4L2_FIELD_NONE, .colorspace = V4L2_COLORSPACE_REC709};
        assert(!vf_tile_plan_make((enum vf_tile_kind)kind,WIDTH,HEIGHT,&tiled.layout));
        unsigned char *luma = malloc(tiled.layout.plane_bytes), *chroma = malloc(tiled.layout.plane_bytes);
        assert(luma && chroma);
        tiled.luma = luma; tiled.chroma = chroma;
        tiled.luma_bytes = tiled.chroma_bytes = tiled.layout.plane_bytes;
        memset(luma,0x7c,tiled.luma_bytes); memset(chroma,0x7d,tiled.chroma_bytes);
        for (unsigned y = 0; y < HEIGHT; ++y) for (unsigned x = 0; x < WIDTH; x += 2) {
            unsigned char yy = (unsigned char)(x*17+y*31), yy2 = (unsigned char)(x*71+y*13);
            unsigned char cb = (unsigned char)(x*3+y*53), cr = (unsigned char)(x*7+y*19);
            unsigned at = (y*WIDTH+x)*2;
            linear[at] = yy; linear[at+1] = cb; linear[at+2] = yy2; linear[at+3] = cr;
            at = vf_tile_sample_offset(&tiled.layout,x,y);
            luma[at] = yy; luma[at+1] = yy2; chroma[at] = cb; chroma[at+1] = cr;
        }
        for (unsigned encoding = 0; encoding < 2; ++encoding) for (unsigned limited = 0; limited < 2; ++limited)
            for (unsigned shape = 0; shape < sizeof(output_sizes)/sizeof(*output_sizes); ++shape) {
                plain.format.ycbcr_encoding = tiled.ycbcr_encoding = encoding ? V4L2_YCBCR_ENC_709 : V4L2_YCBCR_ENC_601;
                plain.format.quantization = tiled.quantization = limited ? V4L2_QUANTIZATION_LIM_RANGE : V4L2_QUANTIZATION_FULL_RANGE;
                struct vf_surface a = surface(actual,sizeof(actual),output_sizes[shape][0],output_sizes[shape][1],OUT_WIDTH*4);
                struct vf_surface b = a; b.data = (unsigned char *)expected;
                memset(actual,0x55,sizeof(actual)); memset(expected,0x55,sizeof(expected));
                struct vf_video_result ar,br;
                assert(!vf_video_present(&plain,&b,scratch,OUT_WIDTH,&br));
                assert(!vf_video_present_tiled422(&tiled,&a,scratch,OUT_WIDTH,&ar));
                assert(!memcmp(actual,expected,sizeof(actual)) && !memcmp(&ar,&br,sizeof(ar)));
            }
        struct vf_video_tiled422_frame good = tiled;
        struct vf_surface s = surface(actual,sizeof(actual),OUT_WIDTH,OUT_HEIGHT,OUT_WIDTH*4);
        memset(actual,0x55,sizeof(actual));
        for (unsigned fault = 0; fault < 10; ++fault) {
            tiled = good;
            switch (fault) {
            case 0: --tiled.luma_bytes; break;
            case 1: --tiled.chroma_bytes; break;
            case 2: tiled.layout.columns++; break;
            case 3: tiled.field = V4L2_FIELD_INTERLACED; break;
            case 4: tiled.chroma = NULL; break;
            case 5: tiled.chroma_bytes = SIZE_MAX; break;
            case 6: tiled.transfer_function = V4L2_XFER_FUNC_SMPTE2084; break;
            case 7: tiled.luma = actual; break;
            case 8: tiled.chroma = scratch; break;
            case 9: assert(!vf_tile_plan_make((enum vf_tile_kind)kind,65,HEIGHT,&tiled.layout)); break;
            }
            assert(vf_video_present_tiled422(&tiled,&s,scratch,OUT_WIDTH,NULL) < 0);
            for (unsigned i = 0; i < sizeof(actual)/sizeof(*actual); ++i) assert(actual[i] == 0x55555555);
        }
        free(luma); free(chroma);
    }
}
int main(void)
{
    matrices_against_equations(); layout_ranges_and_metadata(); letterbox_flip_and_guards();
    failures_leave_destination_unchanged(); fractional_scale_coordinates(); tiled422_matches_linear();
    puts("video: 601/709 equations, byte layouts, tiled422/linear agreement, letterbox/flip and transactional failures passed");
    return 0;
}
