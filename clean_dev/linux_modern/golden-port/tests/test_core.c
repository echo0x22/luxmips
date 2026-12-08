#define _POSIX_C_SOURCE 200809L
#include "vfport.h"
#include <assert.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    assert(f);
    assert(fputs(text, f) >= 0);
    assert(fclose(f) == 0);
}

static void test_settings(const char *dir)
{
    char path[VF_PATH_MAX], error[256];
    struct vf_settings a, b;
    struct stat st;
    snprintf(path, sizeof(path), "%s/settings", dir);
    vf_settings_default(&a);
    assert(vf_settings_set(&a, "volume", "27") == 0);
    assert(vf_settings_set(&a, "volume", "101") < 0);
    assert(vf_settings_set(&a, "volume", "2x") < 0);
    assert(vf_settings_set(&a, "unknown", "1") < 0);
    assert(vf_settings_save(&a, path, error, sizeof(error)) == 0);
    assert(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);
    vf_settings_default(&b);
    assert(vf_settings_load(&b, path, error, sizeof(error)) == 0);
    assert(memcmp(&a, &b, sizeof(a)) == 0);
    write_file(path, "VF320_SETTINGS 1\nvolume=51\ncontrast=bad\n");
    assert(vf_settings_load(&b, path, error, sizeof(error)) < 0);
    assert(memcmp(&a, &b, sizeof(a)) == 0);
    write_file(path, "VF320_SETTINGS 1\nvolume=51\nvolume=33\n");
    assert(vf_settings_load(&b, path, error, sizeof(error)) < 0);
    write_file(path, "VF320_SETTINGS 8\nvolume=51\n");
    assert(vf_settings_load(&b, path, error, sizeof(error)) < 0);
    unlink(path);
    assert(symlink("missing", path) == 0);
    assert(vf_settings_load(&b, path, error, sizeof(error)) < 0);
    assert(vf_settings_save(&a, path, error, sizeof(error)) < 0);
    unlink(path);
}

static void test_input(void)
{
    assert(vf_input_action(EV_KEY, KEY_UP, 1) == VF_UP);
    assert(vf_input_action(EV_KEY, KEY_UP, 2) == VF_UP);
    assert(vf_input_action(EV_KEY, KEY_UP, 0) == VF_NONE);
    assert(vf_input_action(EV_KEY, KEY_MUTE, 1) == VF_MUTE);
    assert(vf_input_action(EV_KEY, KEY_MUTE, 2) == VF_NONE);
    assert(vf_input_action(EV_KEY, KEY_POWER, 1) == VF_POWER);
    assert(vf_input_action(EV_KEY, KEY_POWER, 2) == VF_NONE);
    assert(vf_input_action(EV_KEY, KEY_OK, 1) == VF_ENTER);
    assert(vf_input_action(EV_KEY, KEY_EXIT, 1) == VF_BACK);
    assert(vf_input_action(EV_KEY, KEY_VOLUMEDOWN, 2) == VF_VOLUME_DOWN);
    assert(vf_input_action(EV_SYN, KEY_UP, 1) == VF_NONE);
    assert(vf_input_action(EV_KEY, KEY_UP, 100) == VF_NONE);
}

static void test_browser(const char *dir)
{
    char path[VF_PATH_MAX], error[256];
    struct vf_browser b;
    snprintf(path, sizeof(path), "%s/Albums", dir);
    assert(mkdir(path, 0700) == 0);
    snprintf(path, sizeof(path), "%s/z.MP4", dir); write_file(path, "video");
    snprintf(path, sizeof(path), "%s/A.jpg", dir); write_file(path, "image");
    snprintf(path, sizeof(path), "%s/a.txt", dir); write_file(path, "text");
    snprintf(path, sizeof(path), "%s/.hidden.mp3", dir); write_file(path, "hidden");
    snprintf(path, sizeof(path), "%s/outside", dir); assert(symlink("/", path) == 0);
    assert(vf_browser_open(&b, dir, error, sizeof(error)) == 0);
    assert(b.count == 4 && b.entries[0].kind == VF_DIRECTORY);
    assert(!strcmp(b.entries[0].name, "Albums"));
    assert(!strcmp(b.entries[1].name, "A.jpg"));
    assert(b.entries[1].kind == VF_IMAGE && b.entries[3].kind == VF_VIDEO);
    assert(vf_browser_enter(&b, 0, error, sizeof(error)) == 0 && b.count == 0);
    assert(vf_browser_parent(&b, error, sizeof(error)) == 0 && b.count == 4);
    assert(vf_browser_parent(&b, error, sizeof(error)) == 0 && b.count == 4);
    snprintf(path, sizeof(path), "%s/Albums", dir);
    assert(rmdir(path) == 0 && symlink("/", path) == 0);
    assert(vf_browser_enter(&b, 0, error, sizeof(error)) < 0);
    assert(!strcmp(b.relative, ""));
    vf_browser_close(&b);
    assert(vf_media_kind("test.MKV") == VF_VIDEO);
    assert(vf_media_kind(".png") == VF_OTHER);
    assert(vf_media_kind("song.flac") == VF_AUDIO);
    assert(vf_media_kind("photo.webp") == VF_IMAGE);
}

int main(void)
{
    char temporary[] = "/tmp/vfport-test-XXXXXX";
    char *dir = mkdtemp(temporary);
    assert(dir);
    test_settings(dir);
    test_input();
    test_browser(dir);
    puts("core: settings transactions, key events and confined file browser passed");
    return 0;
}
