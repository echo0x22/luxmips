#define _POSIX_C_SOURCE 200809L
#include "vfui.h"
#include <errno.h>
#include <ifaddrs.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *const sources[] = { "Local media", "HDMI", "Miracast", "AirPlay",
                                      "DLNA", "USB mirror", "Settings", "Network" };

int vf_app_save(struct vf_app *app)
{
    if (!app->dirty) return 0;
    if (vf_settings_save(&app->settings, app->settings_path, app->message, sizeof(app->message))) return -1;
    app->dirty = 0;
    return 0;
}

static void network(struct vf_app *app)
{
    struct ifaddrs *addresses;
    size_t used = 0;
    app->text[0] = 0;
    if (getifaddrs(&addresses)) { snprintf(app->text, sizeof(app->text), "Network information unavailable"); return; }
    for (struct ifaddrs *p = addresses; p; p = p->ifa_next) {
        if (!p->ifa_addr || (p->ifa_addr->sa_family != AF_INET && p->ifa_addr->sa_family != AF_INET6)) continue;
        char host[128];
        socklen_t length = p->ifa_addr->sa_family == AF_INET ? sizeof(struct sockaddr_in) : sizeof(struct sockaddr_in6);
        if (getnameinfo(p->ifa_addr, length, host, sizeof(host), NULL, 0, NI_NUMERICHOST)) continue;
        int n = snprintf(app->text + used, sizeof(app->text) - used, "%s    %s\n", p->ifa_name, host);
        if (n < 0 || (size_t)n >= sizeof(app->text) - used) break;
        used += (size_t)n;
    }
    freeifaddrs(addresses);
    if (!used) snprintf(app->text, sizeof(app->text), "No network addresses assigned");
}

int vf_app_init(struct vf_app *app, const char *root, const char *settings_path)
{
    memset(app, 0, sizeof(*app));
    vf_settings_default(&app->settings);
    app->settings_path = settings_path;
    app->running = 1;
    if (vf_browser_open(&app->browser, root, app->message, sizeof(app->message))) return -1;
    if (access(settings_path, F_OK) == 0)
        vf_settings_load(&app->settings, settings_path, app->message, sizeof(app->message));
    return 0;
}

static void open_file(struct vf_app *app)
{
    if (app->selection >= app->browser.count) return;
    struct vf_entry entry = app->browser.entries[app->selection];
    if (entry.kind == VF_DIRECTORY) {
        if (!vf_browser_enter(&app->browser, app->selection, app->message, sizeof(app->message))) app->selection = 0;
        return;
    }
    if (entry.kind != VF_IMAGE && entry.kind != VF_TEXT) {
        snprintf(app->message, sizeof(app->message), "%s playback is unavailable in this build",
                 entry.kind == VF_VIDEO ? "Video" : entry.kind == VF_AUDIO ? "Audio" : "This file's");
        return;
    }
    int fd = vf_browser_file(&app->browser, app->selection, app->message, sizeof(app->message));
    if (fd < 0) return;
    app->browser_selection = app->selection;
    snprintf(app->title, sizeof(app->title), "%s", entry.name);
    if (entry.kind == VF_IMAGE) {
        if (!vf_photo_load(&app->photo, fd, app->message, sizeof(app->message))) app->screen = VF_SCREEN_PHOTO;
    } else {
        ssize_t bytes;
        do bytes = read(fd, app->text, sizeof(app->text) - 1); while (bytes < 0 && errno == EINTR);
        if (bytes < 0) snprintf(app->message, sizeof(app->message), "Cannot read text file");
        else {
            app->text[bytes] = 0;
            for (ssize_t i = 0; i < bytes; i++)
                if ((unsigned char)app->text[i] < 32 && app->text[i] != '\n' && app->text[i] != '\t') app->text[i] = ' ';
            app->screen = VF_SCREEN_TEXT;
            app->selection = 0;
        }
    }
    close(fd);
}

void vf_app_action(struct vf_app *app, enum vf_action action)
{
    if (action == VF_NONE) return;
    app->message[0] = 0;
    if (action == VF_HOME || action == VF_MENU) {
        vf_app_save(app);
        app->screen = action == VF_HOME ? VF_SCREEN_HOME : VF_SCREEN_SETTINGS;
        app->selection = 0;
        return;
    }
    if (action == VF_VOLUME_UP || action == VF_VOLUME_DOWN || action == VF_MUTE) {
        if (action == VF_MUTE) app->settings.mute = !app->settings.mute;
        else vf_settings_adjust(&app->settings, 0, action == VF_VOLUME_UP ? 1 : -1);
        app->dirty = 1;
        snprintf(app->message, sizeof(app->message), "Volume preference saved; audio output unavailable");
        vf_app_save(app);
        return;
    }
    if (action == VF_POWER) {
        snprintf(app->message, sizeof(app->message), "Power control unavailable in this build");
        return;
    }
    if (action == VF_BACK) {
        if (app->screen == VF_SCREEN_PHOTO || app->screen == VF_SCREEN_TEXT) {
            app->screen = VF_SCREEN_BROWSER;
            app->selection = app->browser_selection;
        } else if (app->screen == VF_SCREEN_BROWSER && *app->browser.relative) {
            if (!vf_browser_parent(&app->browser, app->message, sizeof(app->message))) app->selection = 0;
        } else {
            vf_app_save(app);
            app->screen = VF_SCREEN_HOME;
            app->selection = 0;
        }
        return;
    }
    if (app->screen == VF_SCREEN_HOME) {
        if (action == VF_LEFT && app->selection) app->selection--;
        else if (action == VF_RIGHT && app->selection < 7) app->selection++;
        else if (action == VF_UP && app->selection >= 4) app->selection -= 4;
        else if (action == VF_DOWN && app->selection < 4) app->selection += 4;
        else if (action == VF_ENTER) {
            if (app->selection == 0) {
                app->screen = VF_SCREEN_BROWSER;
                vf_browser_refresh(&app->browser, app->message, sizeof(app->message));
            } else if (app->selection == 6) app->screen = VF_SCREEN_SETTINGS;
            else if (app->selection == 7) { app->screen = VF_SCREEN_NETWORK; network(app); }
            else {
                snprintf(app->title, sizeof(app->title), "%s", sources[app->selection]);
                snprintf(app->message, sizeof(app->message), "%s is unavailable in this build", sources[app->selection]);
                app->screen = VF_SCREEN_UNAVAILABLE;
            }
            app->selection = 0;
        }
    } else if (app->screen == VF_SCREEN_BROWSER) {
        if (action == VF_UP && app->selection) app->selection--;
        else if (action == VF_DOWN && app->selection + 1 < app->browser.count) app->selection++;
        else if (action == VF_ENTER) open_file(app);
    } else if (app->screen == VF_SCREEN_SETTINGS) {
        if (action == VF_UP && app->selection) app->selection--;
        else if (action == VF_DOWN && app->selection + 1 < VF_SETTING_COUNT) app->selection++;
        else if (action == VF_LEFT || action == VF_RIGHT) {
            vf_settings_adjust(&app->settings, app->selection, action == VF_RIGHT ? 1 : -1);
            app->dirty = 1;
        }
    } else if (app->screen == VF_SCREEN_TEXT) {
        size_t lines = 1;
        for (const char *p = app->text; *p; p++) if (*p == '\n') lines++;
        if (action == VF_DOWN && app->selection + 1 < lines) app->selection++;
        if (action == VF_UP && app->selection) app->selection--;
    } else if (app->screen == VF_SCREEN_NETWORK && action == VF_ENTER) network(app);
}

static void json_string(const char *text)
{
    putchar('"');
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if (*p == '"' || *p == '\\') printf("\\%c", *p);
        else if (*p < 32) printf("\\u%04x", *p);
        else putchar(*p);
    }
    putchar('"');
}

void vf_app_state(const struct vf_app *app)
{
    static const char *const screens[] = { "home", "browser", "settings", "photo", "text", "network", "unavailable" };
    printf("{\"screen\":\"%s\",\"selection\":%zu,\"files\":%zu,\"volume\":%d,\"mute\":%d,\"message\":",
           screens[app->screen], app->selection, app->browser.count, app->settings.volume, app->settings.mute);
    json_string(app->message);
    printf(",\"path\":"); json_string(app->browser.relative);
    printf(",\"capabilities\":{\"photos\":true,\"text\":true,\"audio\":false,\"video\":false,\"hdmi\":false,\"casting\":false}}\n");
}

void vf_app_close(struct vf_app *app)
{
    vf_photo_free(&app->photo);
    vf_browser_close(&app->browser);
}
