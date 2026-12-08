#define _XOPEN_SOURCE 700
#include "vfport.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* Canonical SDK file_mgr.c lists. These classify a file, not assert decoder
 * support. Exact list provenance is recorded in the behavior report. */
static const char *const extensions[] = {
    "",
    "",
    "mov mp4 3gp 3g2 dmskm skm k3g qt mj2 psp m4b ism ismv f4v iso asf wmv avi avs amv duk flv kux mkv mk3d mks webm mpeg mpg dat vob dvd dv m1v pss pmf ts m2t m2ts mts rm rmvb ram ogm swf nuv gxf mxf mpc h264 vc1 m4v pva tp trp evo asx mtv m2v 264",
    "dsf m4a isma wma fla mka aob ra ogg spx mp3 aa act aif aiff wav ape aac adts flac ac3 eac3 amr au caf gsm htk ircam mlp nist pvf paf rso voc fap qcp tak oma w64 wv tta mp2 mid",
    "jpg jpe jpeg bmp gif png tga ico webp tiff tif targa",
    "txt lrc"
};

enum vf_kind vf_media_kind(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name || !dot[1]) return VF_OTHER;
    const char *ext = dot + 1;
    size_t len = strlen(ext);
    for (unsigned kind = VF_VIDEO; kind <= VF_TEXT; kind++) {
        const char *p = extensions[kind];
        while (*p) {
            const char *end = strchr(p, ' ');
            size_t n = end ? (size_t)(end - p) : strlen(p);
            if (n == len && !strncasecmp(p, ext, len)) return (enum vf_kind)kind;
            p += n;
            if (*p) p++;
        }
    }
    return VF_OTHER;
}

const char *vf_kind_name(enum vf_kind kind)
{
    static const char *const names[] = { "file", "folder", "video", "audio", "image", "text" };
    return kind >= VF_OTHER && kind <= VF_TEXT ? names[kind] : "unknown";
}

static int fail(char *error, size_t size, const char *message)
{
    if (size) snprintf(error, size, "%s", message);
    return -1;
}

static int compare(const void *aa, const void *bb)
{
    const struct vf_entry *a = aa, *b = bb;
    if ((a->kind == VF_DIRECTORY) != (b->kind == VF_DIRECTORY))
        return a->kind == VF_DIRECTORY ? -1 : 1;
    int result = strcasecmp(a->name, b->name);
    return result ? result : strcmp(a->name, b->name);
}

static int scan(struct vf_browser *b, int fd, const char *relative, char *error, size_t size)
{
    struct vf_entry *entries = calloc(VF_FILE_LIMIT, sizeof(*entries));
    if (!entries) return fail(error, size, "out of memory listing directory");
    int scan_fd = openat(fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *dir = scan_fd >= 0 ? fdopendir(scan_fd) : NULL;
    if (!dir) {
        if (scan_fd >= 0) close(scan_fd);
        free(entries);
        return fail(error, size, strerror(errno));
    }
    size_t count = 0;
    int truncated = 0, read_error = 0;
    struct dirent *entry;
    for (;;) {
        errno = 0;
        entry = readdir(dir);
        if (!entry) { read_error = errno; break; }
        struct stat st;
        if (entry->d_name[0] == '.' || strlen(entry->d_name) > VF_NAME_MAX) continue;
        if (fstatat(fd, entry->d_name, &st, AT_SYMLINK_NOFOLLOW)) continue;
        if (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode)) continue;
        if (count == VF_FILE_LIMIT) { truncated = 1; break; }
        snprintf(entries[count].name, sizeof(entries[count].name), "%s", entry->d_name);
        entries[count].kind = S_ISDIR(st.st_mode) ? VF_DIRECTORY : vf_media_kind(entry->d_name);
        entries[count].bytes = st.st_size < 0 ? 0 : (uint64_t)st.st_size;
        count++;
    }
    closedir(dir);
    if (read_error) { free(entries); return fail(error, size, strerror(read_error)); }
    qsort(entries, count, sizeof(*entries), compare);
    free(b->entries);
    b->entries = entries;
    b->count = count;
    b->truncated = truncated;
    if (fd != b->current_fd) {
        if (b->current_fd >= 0) close(b->current_fd);
        b->current_fd = fd;
    }
    if (relative != b->relative) snprintf(b->relative, sizeof(b->relative), "%s", relative);
    return 0;
}

int vf_browser_open(struct vf_browser *b, const char *root, char *error, size_t size)
{
    memset(b, 0, sizeof(*b));
    b->root_fd = b->current_fd = -1;
    if (!realpath(root, b->root)) return fail(error, size, strerror(errno));
    b->root_fd = open(b->root, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (b->root_fd < 0) return fail(error, size, strerror(errno));
    int fd = openat(b->root_fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0 && scan(b, fd, "", error, size) == 0) return 0;
    if (fd >= 0) close(fd);
    close(b->root_fd);
    b->root_fd = -1;
    return -1;
}

int vf_browser_refresh(struct vf_browser *b, char *error, size_t size)
{
    return scan(b, b->current_fd, b->relative, error, size);
}

int vf_browser_enter(struct vf_browser *b, size_t index, char *error, size_t size)
{
    char relative[VF_PATH_MAX];
    if (index >= b->count || b->entries[index].kind != VF_DIRECTORY)
        return fail(error, size, "not a directory");
    if (snprintf(relative, sizeof(relative), "%s%s%s", b->relative,
                 *b->relative ? "/" : "", b->entries[index].name) >= (int)sizeof(relative))
        return fail(error, size, "directory path too long");
    int fd = openat(b->current_fd, b->entries[index].name,
                    O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return fail(error, size, strerror(errno));
    if (scan(b, fd, relative, error, size)) { close(fd); return -1; }
    return 0;
}

int vf_browser_parent(struct vf_browser *b, char *error, size_t size)
{
    char relative[VF_PATH_MAX], walk[VF_PATH_MAX], *save;
    snprintf(relative, sizeof(relative), "%s", b->relative);
    char *slash = strrchr(relative, '/');
    if (slash) *slash = 0;
    else relative[0] = 0;
    snprintf(walk, sizeof(walk), "%s", relative);
    int fd = openat(b->root_fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return fail(error, size, strerror(errno));
    for (char *part = strtok_r(walk, "/", &save); part; part = strtok_r(NULL, "/", &save)) {
        int next = openat(fd, part, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        close(fd);
        if (next < 0) return fail(error, size, strerror(errno));
        fd = next;
    }
    if (scan(b, fd, relative, error, size)) { close(fd); return -1; }
    return 0;
}

int vf_browser_file(const struct vf_browser *b, size_t index, char *error, size_t size)
{
    struct stat st;
    if (index >= b->count || b->entries[index].kind == VF_DIRECTORY)
        return fail(error, size, "not a regular file");
    int fd = openat(b->current_fd, b->entries[index].name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return fail(error, size, strerror(errno));
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) {
        close(fd);
        return fail(error, size, "not a regular file");
    }
    return fd;
}

void vf_browser_close(struct vf_browser *b)
{
    free(b->entries);
    b->entries = NULL;
    if (b->current_fd >= 0) close(b->current_fd);
    if (b->root_fd >= 0) close(b->root_fd);
    b->root_fd = b->current_fd = -1;
    b->count = 0;
}
