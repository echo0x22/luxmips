#ifndef VFRESOURCES_H
#define VFRESOURCES_H
#include "lvgl.h"
#include <stddef.h>
struct vf_font;
struct vf_font *vf_font_load(const char *path, char *error, size_t size);
lv_font_t *vf_font_lvgl(struct vf_font *font);
void vf_font_free(struct vf_font *font);
#endif
