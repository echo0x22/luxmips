#include "vfport.h"
#include <stdint.h>
#include <string.h>

int vf_surface_validate(const struct vf_surface *s)
{
    if (!s->data || !s->width || !s->height || s->width > 4096 || s->height > 2160 ||
        s->xoffset > 8192 || s->yoffset > 8192 || s->stride > 65536 ||
        (uint64_t)(s->xoffset + s->width) * 4 > s->stride ||
        (uint64_t)(s->yoffset + s->height - 1) * s->stride +
            (uint64_t)(s->xoffset + s->width) * 4 > s->length) return -1;
    if (s->red > 24 || s->green > 24 || s->blue > 24 || s->alpha > 32 ||
        s->red % 8 || s->green % 8 || s->blue % 8 || s->alpha % 8 ||
        s->red == s->green || s->red == s->blue || s->green == s->blue ||
        s->alpha == s->red || s->alpha == s->green || s->alpha == s->blue) return -1;
    return 0;
}

int vf_surface_blit(struct vf_surface *s, int x, int y, unsigned width,
                    unsigned height, const uint32_t *argb)
{
    if (vf_surface_validate(s) || !argb || width > 4096 || height > 2160) return -1;
    for (unsigned row = 0; row < height; row++) {
        int64_t dy = (int64_t)y + row;
        if (dy < 0 || dy >= s->height) continue;
        if (s->flip_y) dy = s->height - dy - 1;
        for (unsigned col = 0; col < width; col++) {
            int64_t dx = (int64_t)x + col;
            if (dx < 0 || dx >= s->width) continue;
            if (s->flip_x) dx = s->width - dx - 1;
            uint32_t p = argb[(size_t)row * width + col];
            uint32_t value = (((p >> 16) & 255U) << s->red) |
                             (((p >> 8) & 255U) << s->green) | ((p & 255U) << s->blue);
            if (s->alpha != 32) value |= 255U << s->alpha;
            size_t offset = ((size_t)dy + s->yoffset) * s->stride + ((size_t)dx + s->xoffset) * 4;
            memcpy(s->data + offset, &value, 4);
        }
    }
    return 0;
}
