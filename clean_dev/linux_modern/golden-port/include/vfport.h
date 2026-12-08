#ifndef VFPORT_H
#define VFPORT_H

#include <stddef.h>
#include <stdint.h>

#define VF_PATH_MAX 4096
#define VF_NAME_MAX 255
#define VF_FILE_LIMIT 2048
#define VF_SETTING_COUNT 12

struct vf_settings {
    int volume, mute, brightness, contrast, saturation, sharpness, hue;
    int flip, aspect, language, source, sleep_minutes;
};

struct vf_setting_spec {
    const char *key, *label;
    size_t offset;
    int minimum, maximum, initial;
};

extern const struct vf_setting_spec vf_setting_specs[VF_SETTING_COUNT];
void vf_settings_default(struct vf_settings *settings);
int vf_settings_set(struct vf_settings *settings, const char *key, const char *value);
int vf_settings_load(struct vf_settings *settings, const char *path, char *error, size_t size);
int vf_settings_save(const struct vf_settings *settings, const char *path, char *error, size_t size);
int vf_settings_get(const struct vf_settings *settings, size_t index);
int vf_settings_adjust(struct vf_settings *settings, size_t index, int delta);

enum vf_action {
    VF_NONE, VF_UP, VF_DOWN, VF_LEFT, VF_RIGHT, VF_ENTER, VF_BACK,
    VF_HOME, VF_MENU, VF_VOLUME_UP, VF_VOLUME_DOWN, VF_MUTE, VF_POWER,
    VF_PLAY_PAUSE, VF_STOP, VF_NEXT, VF_PREVIOUS
};
enum vf_action vf_input_action(unsigned type, unsigned code, int value);
enum vf_action vf_input_name(const char *name);

enum vf_kind { VF_OTHER, VF_DIRECTORY, VF_VIDEO, VF_AUDIO, VF_IMAGE, VF_TEXT };
struct vf_entry { char name[VF_NAME_MAX + 1]; enum vf_kind kind; uint64_t bytes; };
struct vf_browser {
    int root_fd, current_fd;
    char root[VF_PATH_MAX], relative[VF_PATH_MAX];
    struct vf_entry *entries;
    size_t count;
    int truncated;
};
enum vf_kind vf_media_kind(const char *name);
const char *vf_kind_name(enum vf_kind kind);
int vf_browser_open(struct vf_browser *browser, const char *root, char *error, size_t size);
int vf_browser_refresh(struct vf_browser *browser, char *error, size_t size);
int vf_browser_enter(struct vf_browser *browser, size_t index, char *error, size_t size);
int vf_browser_parent(struct vf_browser *browser, char *error, size_t size);
int vf_browser_file(const struct vf_browser *browser, size_t index, char *error, size_t size);
void vf_browser_close(struct vf_browser *browser);

/* The same checked pixel writer serves file-backed host rendering and fbdev. */
struct vf_surface {
    uint8_t *data;
    size_t length, stride;
    unsigned width, height, xoffset, yoffset;
    unsigned red, green, blue, alpha;
    int flip_x, flip_y;
};
int vf_surface_validate(const struct vf_surface *surface);
int vf_surface_blit(struct vf_surface *surface, int x, int y, unsigned width,
                    unsigned height, const uint32_t *argb);

#endif
