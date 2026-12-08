/* Test-only platform: a newly-created PTY simulates the companion reset domain.
 * This executable is never installed or copied into the target addon. */
#define _GNU_SOURCE
#include "vfcompanion_owner.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
static int fake_mute(void *context) { return *(int *)context; }
int main(int argc, char **argv)
{
    if (argc != 5 || strncmp(argv[1], "/dev/pts/", 9)) return 2;
    int runtime = vfco_open_runtime(argv[2]);
    int lock = runtime < 0 ? runtime : vfco_lock_runtime(runtime);
    if (lock < 0) { fprintf(stderr, "runtime-lock: %d\n", lock); return 3; }
    int fd = open(argv[1], O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0 || ioctl(fd, TIOCEXCL) || vfco_configure_uart(fd)) return 4;
    char socket_path[108];
    if (snprintf(socket_path, sizeof(socket_path), "%s/control.sock", argv[2]) >= (int)sizeof(socket_path)) return 5;
    int mute_result = atoi(argv[4]);
    struct vfco_server_config config = {
        .uart_fd=fd, .runtime_fd=runtime, .fresh_hardware_epoch=atoi(argv[3]),
        .allowed_uid=geteuid(), .socket_path=socket_path,
        .local_mute=fake_mute, .local_context=&mute_result,
    };
    int result = vfco_server_run(&config);
    (void)ioctl(fd, TIOCNXCL); close(fd); close(lock); close(runtime);
    if (result) fprintf(stderr, "server: %d\n", result);
    return !!result;
}
