#define _POSIX_C_SOURCE 200809L
#include "vfport.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SETTING(key, label, low, high, initial) \
    { #key, label, offsetof(struct vf_settings, key), low, high, initial }

/* Linux defaults, not claimed as the factory image's defaults. Exact recovered
 * settings are imported separately after validating the golden journal. */
const struct vf_setting_spec vf_setting_specs[VF_SETTING_COUNT] = {
    SETTING(volume, "Volume", 0, 100, 20),
    SETTING(mute, "Mute", 0, 1, 1),
    SETTING(brightness, "Brightness", 0, 100, 50),
    SETTING(contrast, "Contrast", 0, 100, 50),
    SETTING(saturation, "Saturation", 0, 100, 50),
    SETTING(sharpness, "Sharpness", 0, 100, 50),
    SETTING(hue, "Hue", 0, 100, 50),
    SETTING(flip, "Projection flip", 0, 3, 0),
    SETTING(aspect, "Aspect ratio", 0, 4, 0),
    SETTING(language, "Language index", 0, 31, 0),
    SETTING(source, "Last source", 0, 7, 0),
    SETTING(sleep_minutes, "Sleep minutes", 0, 240, 0),
};

static int *field(struct vf_settings *s, size_t index)
{
    return (int *)((char *)s + vf_setting_specs[index].offset);
}

int vf_settings_get(const struct vf_settings *s, size_t index)
{
    if (index >= VF_SETTING_COUNT) return -1;
    return *(const int *)((const char *)s + vf_setting_specs[index].offset);
}

void vf_settings_default(struct vf_settings *s)
{
    memset(s, 0, sizeof(*s));
    for (size_t i = 0; i < VF_SETTING_COUNT; i++) *field(s, i) = vf_setting_specs[i].initial;
}

int vf_settings_adjust(struct vf_settings *s, size_t index, int delta)
{
    if (index >= VF_SETTING_COUNT) return -1;
    int64_t value = (int64_t)vf_settings_get(s, index) + delta;
    const struct vf_setting_spec *spec = &vf_setting_specs[index];
    if (value < spec->minimum) value = spec->minimum;
    if (value > spec->maximum) value = spec->maximum;
    *field(s, index) = (int)value;
    return 0;
}

int vf_settings_set(struct vf_settings *s, const char *key, const char *value)
{
    char *end;
    if (!*value || *value == ' ' || *value == '\t') return -1;
    errno = 0;
    long n = strtol(value, &end, 10);
    if (errno || *end) return -1;
    for (size_t i = 0; i < VF_SETTING_COUNT; i++) {
        const struct vf_setting_spec *spec = &vf_setting_specs[i];
        if (strcmp(key, spec->key)) continue;
        if (n < spec->minimum || n > spec->maximum) return -1;
        *field(s, i) = (int)n;
        return 0;
    }
    return -1;
}

static int failure(char *error, size_t size, const char *message)
{
    if (size) snprintf(error, size, "%s", message);
    return -1;
}

int vf_settings_load(struct vf_settings *s, const char *path, char *error, size_t size)
{
    char line[256];
    unsigned seen = 0;
    struct stat st;
    struct vf_settings candidate = *s;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return failure(error, size, strerror(errno));
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size > 8192) {
        close(fd);
        return failure(error, size, "settings must be a regular file of at most 8192 bytes");
    }
    FILE *f = fdopen(fd, "r");
    if (!f) { close(fd); return failure(error, size, strerror(errno)); }
    const char *message = "invalid settings header";
    if (!fgets(line, sizeof(line), f) || strcmp(line, "VF320_SETTINGS 1\n")) goto invalid;
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        message = "invalid settings line";
        if (!len || line[len - 1] != '\n') goto invalid;
        line[--len] = 0;
        if (!len || line[0] == '#') continue;
        char *separator = strchr(line, '=');
        if (!separator) goto invalid;
        *separator++ = 0;
        size_t i;
        for (i = 0; i < VF_SETTING_COUNT; i++)
            if (!strcmp(line, vf_setting_specs[i].key)) break;
        if (i == VF_SETTING_COUNT || (seen & (1U << i)) ||
            vf_settings_set(&candidate, line, separator)) goto invalid;
        seen |= 1U << i;
    }
    if (ferror(f)) { message = "settings read failed"; goto invalid; }
    if (fclose(f)) return failure(error, size, "settings close failed");
    *s = candidate;
    return 0;
invalid:
    fclose(f);
    return failure(error, size, message);
}

int vf_settings_save(const struct vf_settings *s, const char *path, char *error, size_t size)
{
    char temporary[VF_PATH_MAX], directory[VF_PATH_MAX];
    struct stat st;
    int fd = -1, dirfd = -1, status = -1, saved_errno = 0;
    FILE *f = NULL;
    for (size_t i = 0; i < VF_SETTING_COUNT; i++) {
        int value = vf_settings_get(s, i);
        if (value < vf_setting_specs[i].minimum || value > vf_setting_specs[i].maximum)
            return failure(error, size, "settings value outside supported range");
    }
    if (snprintf(temporary, sizeof(temporary), "%s.tmp.XXXXXX", path) >= (int)sizeof(temporary) ||
        snprintf(directory, sizeof(directory), "%s", path) >= (int)sizeof(directory))
        return failure(error, size, "settings path too long");
    if (lstat(path, &st) == 0 && !S_ISREG(st.st_mode))
        return failure(error, size, "refusing to replace non-regular settings path");
    char *slash = strrchr(directory, '/');
    if (!slash) strcpy(directory, ".");
    else if (slash == directory) slash[1] = 0;
    else *slash = 0;
    dirfd = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dirfd < 0) goto done;
    fd = mkstemp(temporary);
    if (fd < 0) goto done;
    if (fchmod(fd, 0600)) goto done;
    f = fdopen(fd, "w");
    if (!f) goto done;
    fd = -1;
    if (fputs("VF320_SETTINGS 1\n", f) < 0) goto done;
    for (size_t i = 0; i < VF_SETTING_COUNT; i++)
        if (fprintf(f, "%s=%d\n", vf_setting_specs[i].key, vf_settings_get(s, i)) < 0) goto done;
    if (fflush(f) || fsync(fileno(f))) goto done;
    if (fclose(f)) { f = NULL; goto done; }
    f = NULL;
    if (rename(temporary, path) || fsync(dirfd)) goto done;
    status = 0;
done:
    saved_errno = errno;
    if (f) fclose(f);
    if (fd >= 0) close(fd);
    if (dirfd >= 0) close(dirfd);
    if (status) {
        unlink(temporary);
        return failure(error, size, strerror(saved_errno ? saved_errno : EIO));
    }
    return 0;
}
