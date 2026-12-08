#define _POSIX_C_SOURCE 200809L
#include "vfui.h"
#include "src/draw/sw/lv_draw_sw.h"
#include <fcntl.h>
#include <linux/fb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static void flush(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *pixels)
{
    struct vf_display *display = driver->user_data;
    unsigned width = (unsigned)(area->x2 - area->x1 + 1);
    unsigned height = (unsigned)(area->y2 - area->y1 + 1);
    vf_surface_blit(&display->surface, area->x1, area->y1, width, height, (uint32_t *)pixels);
    display->flushes++;
    display->pixels += (uint64_t)width * height;
    lv_disp_flush_ready(driver);
}

int vf_display_open(struct vf_display *display, const char *framebuffer, int flip_x, int flip_y)
{
    memset(display, 0, sizeof(*display));
    display->fd = -1;
    struct vf_surface *s = &display->surface;
    s->flip_x = flip_x; s->flip_y = flip_y;
    if (framebuffer) {
        struct fb_fix_screeninfo fix;
        struct fb_var_screeninfo var;
        display->fd = open(framebuffer, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
        if (display->fd < 0 || ioctl(display->fd, FBIOGET_FSCREENINFO, &fix) ||
            ioctl(display->fd, FBIOGET_VSCREENINFO, &var)) goto failure;
        if (var.bits_per_pixel != 32 || var.red.length != 8 || var.green.length != 8 ||
            var.blue.length != 8 || (var.transp.length != 0 && var.transp.length != 8) ||
            var.red.msb_right || var.green.msb_right || var.blue.msb_right || var.transp.msb_right ||
            fix.type != FB_TYPE_PACKED_PIXELS || fix.visual != FB_VISUAL_TRUECOLOR ||
            fix.smem_len > 64U * 1024U * 1024U) {
            fprintf(stderr, "Unsupported framebuffer format; need packed 32-bit truecolor\n");
            goto failure;
        }
        s->width = var.xres; s->height = var.yres;
        s->xoffset = var.xoffset; s->yoffset = var.yoffset;
        s->stride = fix.line_length; s->length = fix.smem_len;
        s->red = var.red.offset; s->green = var.green.offset; s->blue = var.blue.offset;
        s->alpha = var.transp.length ? var.transp.offset : 32;
        s->data = mmap(NULL, s->length, PROT_READ | PROT_WRITE, MAP_SHARED, display->fd, 0);
        if (s->data == MAP_FAILED) { s->data = NULL; goto failure; }
        display->mapped = 1;
    } else {
        s->width = 1280; s->height = 720; s->stride = 1280 * 4;
        s->length = s->height * s->stride;
        s->red = 16; s->green = 8; s->blue = 0; s->alpha = 24;
        s->data = calloc(1, s->length);
    }
    if (vf_surface_validate(s) || s->width < 800 || s->height < 480) goto failure;
    display->draw_pixels = calloc(s->width * 40, sizeof(lv_color_t));
    if (!display->draw_pixels) goto failure;
    lv_disp_draw_buf_init(&display->draw, display->draw_pixels, NULL, s->width * 40);
    lv_disp_drv_init(&display->driver);
    /* This SDK removed LVGL's software fallback from lv_disp_drv_init().
     * Select it explicitly; mainline currently has no vendor GE context. */
    display->driver.draw_ctx_init = lv_draw_sw_init_ctx;
    display->driver.draw_ctx_deinit = lv_draw_sw_deinit_ctx;
    display->driver.draw_ctx_size = sizeof(lv_draw_sw_ctx_t);
    display->driver.hor_res = (lv_coord_t)s->width;
    display->driver.ver_res = (lv_coord_t)s->height;
    display->driver.draw_buf = &display->draw;
    display->driver.flush_cb = flush;
    display->driver.user_data = display;
    display->display = lv_disp_drv_register(&display->driver);
    if (!display->display) goto failure;
    return 0;
failure:
    vf_display_close(display);
    return -1;
}

int vf_display_screenshot(const struct vf_display *display, const char *path)
{
    const struct vf_surface *s = &display->surface;
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    if (fprintf(f, "P6\n%u %u\n255\n", s->width, s->height) < 0) { fclose(f); return -1; }
    uint8_t *row = malloc((size_t)s->width * 3);
    if (!row) { fclose(f); return -1; }
    int result = 0;
    for (unsigned y = 0; y < s->height && !result; y++) {
        for (unsigned x = 0; x < s->width; x++) {
            uint32_t value;
            memcpy(&value, s->data + (y + s->yoffset) * s->stride + (x + s->xoffset) * 4, 4);
            row[x * 3] = (uint8_t)(value >> s->red);
            row[x * 3 + 1] = (uint8_t)(value >> s->green);
            row[x * 3 + 2] = (uint8_t)(value >> s->blue);
        }
        if (fwrite(row, 3, s->width, f) != s->width) result = -1;
    }
    free(row);
    if (fclose(f)) result = -1;
    return result;
}

void vf_display_close(struct vf_display *display)
{
    if (display->display) lv_disp_remove(display->display);
    /* SDK lv_disp_remove() leaves the caller-owned draw context allocated. */
    if (display->driver.draw_ctx) {
        display->driver.draw_ctx_deinit(&display->driver, display->driver.draw_ctx);
        lv_mem_free(display->driver.draw_ctx);
    }
    free(display->draw_pixels);
    if (display->mapped) munmap(display->surface.data, display->surface.length);
    else free(display->surface.data);
    if (display->fd >= 0) close(display->fd);
    memset(display, 0, sizeof(*display));
    display->fd = -1;
}
