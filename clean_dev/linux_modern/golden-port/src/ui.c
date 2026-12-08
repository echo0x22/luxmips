#include "vfui.h"
#include <stdio.h>
#include <string.h>

static lv_obj_t *label(lv_obj_t *parent, const char *text, int x, int y, int width,
                       const lv_font_t *font, uint32_t color)
{
    lv_obj_t *object = lv_label_create(parent);
    lv_obj_set_pos(object, (lv_coord_t)x, (lv_coord_t)y);
    lv_obj_set_width(object, (lv_coord_t)width);
    lv_label_set_text(object, text);
    lv_obj_set_style_text_font(object, font, 0);
    lv_obj_set_style_text_color(object, lv_color_hex(color), 0);
    lv_label_set_long_mode(object, LV_LABEL_LONG_WRAP);
    return object;
}

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h, int selected)
{
    lv_obj_t *object = lv_obj_create(parent);
    lv_obj_remove_style_all(object);
    lv_obj_set_pos(object, (lv_coord_t)x, (lv_coord_t)y);
    lv_obj_set_size(object, (lv_coord_t)w, (lv_coord_t)h);
    lv_obj_set_style_bg_color(object, lv_color_hex(selected ? 0x174552 : 0x14222c), 0);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(object, 14, 0);
    lv_obj_set_style_border_color(object, lv_color_hex(selected ? 0x65dac6 : 0x2b3c46), 0);
    lv_obj_set_style_border_width(object, selected ? 2 : 1, 0);
    lv_obj_clear_flag(object, LV_OBJ_FLAG_SCROLLABLE);
    return object;
}

static void clean_name(char *out, size_t size, const char *in)
{
    snprintf(out, size, "%s", in);
    for (char *p = out; *p; p++) if ((unsigned char)*p < 32) *p = '?';
}

void vf_ui_render(struct vf_app *app, struct vf_display *display)
{
    lv_obj_t *screen = lv_scr_act();
    lv_obj_clean(screen);
    lv_obj_set_style_bg_color(screen, lv_color_hex(0x0a141d), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    int width = (int)display->surface.width, height = (int)display->surface.height;
    const lv_font_t *body_font = display->content_font ? display->content_font : &lv_font_montserrat_20;
    const lv_font_t *title_font = display->content_font ? display->content_font : &lv_font_montserrat_40;
    const char *heading = "VF320";
    const char *subtitle = "Choose a source";
    switch (app->screen) {
    case VF_SCREEN_BROWSER: heading = "Local media"; subtitle = *app->browser.relative ? app->browser.relative : "Media folder"; break;
    case VF_SCREEN_SETTINGS: heading = "Preferences"; subtitle = "Saved preferences - picture and audio controls are pending"; break;
    case VF_SCREEN_PHOTO: case VF_SCREEN_TEXT: heading = app->title; subtitle = app->screen == VF_SCREEN_PHOTO ? "Photo" : "Text"; break;
    case VF_SCREEN_NETWORK: heading = "Network"; subtitle = "Current connections - OK to refresh"; break;
    case VF_SCREEN_UNAVAILABLE: heading = app->title; subtitle = "This source is not ready yet"; break;
    default: break;
    }
    char title[256]; clean_name(title, sizeof(title), heading);
    label(screen, title, 48, 34, width - 250, title_font, 0xf2f6f7);
    label(screen, subtitle, 48, 93, width - 96, body_font, 0x8fa6b5);
    label(screen, "LUXMIPS", width - 172, 48, 140, &lv_font_montserrat_20, 0x65dac6);
    if (app->screen == VF_SCREEN_HOME) {
        static const char *const names[] = { "Local media", "HDMI", "Miracast", "AirPlay", "DLNA", "USB mirror", "Preferences", "Network" };
        static const char *const details[] = { "Photos, text and files", "Video input", "Wireless display", "Apple devices", "Network media", "Phone via USB", "Picture and sound", "Connection status" };
        int gap = 18, tile_width = (width - 96 - gap * 3) / 4;
        int tile_height = (height - 265 - gap) / 2;
        for (size_t i = 0; i < 8; i++) {
            lv_obj_t *tile = box(screen, 48 + (int)(i % 4) * (tile_width + gap),
                                 160 + (int)(i / 4) * (tile_height + gap), tile_width, tile_height, app->selection == i);
            char number[12]; snprintf(number, sizeof(number), "%02u", (unsigned)i + 1);
            label(tile, number, 20, 20, 60, &lv_font_montserrat_20, app->selection == i ? 0x65dac6 : 0x718a9b);
            label(tile, names[i], 20, tile_height - 88, tile_width - 40, &lv_font_montserrat_28, 0xf2f6f7);
            label(tile, details[i], 20, tile_height - 46, tile_width - 35, &lv_font_montserrat_14, 0x91a9b7);
        }
    } else if (app->screen == VF_SCREEN_BROWSER || app->screen == VF_SCREEN_SETTINGS) {
        size_t count = app->screen == VF_SCREEN_BROWSER ? app->browser.count : VF_SETTING_COUNT;
        unsigned rows = (unsigned)(height - 230) / 57;
        size_t start = app->selection >= rows ? app->selection - rows + 1 : 0;
        for (size_t i = start; i < count && i < start + rows; i++) {
            lv_obj_t *row = box(screen, 48, 152 + (int)(i - start) * 57, width - 96, 49, app->selection == i);
            char name[256], value[96];
            if (app->screen == VF_SCREEN_BROWSER) {
                struct vf_entry *entry = &app->browser.entries[i];
                clean_name(name, sizeof(name), entry->name);
                snprintf(value, sizeof(value), "%s", vf_kind_name(entry->kind));
            } else {
                snprintf(name, sizeof(name), "%s", vf_setting_specs[i].label);
                snprintf(value, sizeof(value), "-   %d   +", vf_settings_get(&app->settings, i));
            }
            label(row, name, 18, 12, width - 340, body_font, 0xe6eff4);
            label(row, value, width - 285, 12, 170, &lv_font_montserrat_20, 0x8fb6c7);
        }
        if (!count) label(screen, "This folder is empty", 48, 175, width - 96, &lv_font_montserrat_28, 0x8fa6b5);
        if (app->browser.truncated && app->screen == VF_SCREEN_BROWSER)
            label(screen, "Showing the first 2048 entries", 48, height - 100, width - 96, &lv_font_montserrat_14, 0xf3c27e);
    } else if (app->screen == VF_SCREEN_PHOTO) {
        memset(&display->photo_descriptor, 0, sizeof(display->photo_descriptor));
        display->photo_descriptor.header.cf = LV_IMG_CF_TRUE_COLOR_ALPHA;
        display->photo_descriptor.header.w = app->photo.width;
        display->photo_descriptor.header.h = app->photo.height;
        display->photo_descriptor.data_size = app->photo.width * app->photo.height * 4;
        display->photo_descriptor.data = (const uint8_t *)app->photo.pixels;
        lv_obj_t *photo = lv_img_create(screen);
        lv_img_set_src(photo, &display->photo_descriptor);
        unsigned zoom_x = (unsigned)(width - 96) * 256 / app->photo.width;
        unsigned zoom_y = (unsigned)(height - 240) * 256 / app->photo.height;
        unsigned zoom = zoom_x < zoom_y ? zoom_x : zoom_y;
        if (zoom > 1024) zoom = 1024;
        lv_img_set_zoom(photo, (uint16_t)zoom);
        lv_obj_center(photo);
        lv_obj_set_y(photo, lv_obj_get_y(photo) + 25);
    } else if (app->screen == VF_SCREEN_TEXT || app->screen == VF_SCREEN_NETWORK) {
        const char *text = app->text;
        if (app->screen == VF_SCREEN_TEXT)
            for (size_t i = 0; i < app->selection; i++) { const char *next = strchr(text, '\n'); if (!next) break; text = next + 1; }
        lv_obj_t *panel = box(screen, 48, 150, width - 96, height - 255, 0);
        label(panel, text, 22, 22, width - 150, body_font, 0xd1dfe7);
    } else if (app->screen == VF_SCREEN_UNAVAILABLE) {
        label(screen, app->message, 48, 210, width - 96, &lv_font_montserrat_28, 0xf3c27e);
    }
    const char *footer = *app->message ? app->message :
        app->screen == VF_SCREEN_SETTINGS ? "Up / Down select     Left / Right adjust     Back saves" :
        app->screen == VF_SCREEN_HOME ? "Arrows select     OK opens     Menu preferences" : "OK opens     Back returns     Home sources";
    label(screen, footer, 48, height - 51, width - 96, body_font, *app->message ? 0xf3c27e : 0x8fa6b5);
    lv_refr_now(display->display);
}
