#ifndef VFCAPTURE_OPS_H
#define VFCAPTURE_OPS_H
#include "vfcapture.h"
#include <sys/types.h>
/* Injection boundary for host validation. Return values/errno match POSIX. */
struct vf_capture_ops {
    void *context;
    int (*open)(void *context, const char *path, int flags);
    int (*close)(void *context, int fd);
    int (*ioctl)(void *context, int fd, unsigned long request, void *argument);
    void *(*map)(void *context, int fd, size_t size, off_t offset);
    int (*unmap)(void *context, void *address, size_t size);
    int (*poll)(void *context, int fd, short events, int timeout_ms, short *returned);
};
int vf_capture_open_with_ops(struct vf_capture **capture, const char *path, const struct vf_capture_ops *ops);
#endif
