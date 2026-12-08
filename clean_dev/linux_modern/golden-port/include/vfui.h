#ifndef VFUI_H
#define VFUI_H

#include "vfport.h"
#include "vfphoto.h"
#include "lvgl.h"

enum vf_screen { VF_SCREEN_HOME, VF_SCREEN_BROWSER, VF_SCREEN_SETTINGS,
                 VF_SCREEN_PHOTO, VF_SCREEN_TEXT, VF_SCREEN_NETWORK, VF_SCREEN_UNAVAILABLE };
struct vf_app {
    struct vf_settings settings;
    struct vf_browser browser;
    enum vf_screen screen;
    size_t selection, browser_selection;
    const char *settings_path;
    char message[256], title[VF_NAME_MAX + 1];
    char text[8192];
    struct vf_photo photo;
    int dirty, running;
};
struct vf_display {
    struct vf_surface surface;
    int fd, mapped;
    lv_disp_draw_buf_t draw;
    lv_disp_drv_t driver;
    lv_color_t *draw_pixels;
    lv_disp_t *display;
    lv_img_dsc_t photo_descriptor;
    const lv_font_t *content_font;
    uint64_t flushes, pixels;
};
int vf_app_init(struct vf_app *app, const char *root, const char *settings_path);
int vf_app_save(struct vf_app *app);
void vf_app_action(struct vf_app *app, enum vf_action action);
void vf_app_close(struct vf_app *app);
void vf_app_state(const struct vf_app *app);
int vf_display_open(struct vf_display *display, const char *framebuffer, int flip_x, int flip_y);
int vf_display_screenshot(const struct vf_display *display, const char *path);
void vf_display_close(struct vf_display *display);
void vf_ui_render(struct vf_app *app, struct vf_display *display);

#endif
