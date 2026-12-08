#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/serial.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* On-device only, invoked through vf320sh. Never opens the host adapter.
 * A pre-existing ttyS0 owner is mandatory, avoiding an intentional first-open
 * startup / last-close shutdown. The owner must stay alive for the operation.
 * No payload, termios write, modem ioctl, MMIO, flush, or drain is performed. */
static int snapshot(int fd, const char *label)
{
    struct serial_icounter_struct count;
    int queued;
    if (ioctl(fd, TIOCOUTQ, &queued) || ioctl(fd, TIOCGICOUNT, &count))
        return -1;
    if (queued < 0) {
        errno = EPROTO;
        return -1;
    }
    printf("%s queued=%d tx=%u rx=%u\n", label, queued,
           (unsigned)count.tx, (unsigned)count.rx);
    return 0;
}

static int verify_uart(int fd)
{
    struct serial_struct serial;
    if (ioctl(fd, TIOCGSERIAL, &serial))
        return -1;
    if (serial.line != 0 || serial.type != PORT_16550A || serial.irq != 0 ||
        serial.io_type != SERIAL_IO_MEM || serial.iomem_reg_shift != 0 ||
        (uintptr_t)serial.iomem_base != UINT32_C(0x18818300)) {
        errno = ENODEV;
        return -1;
    }
    puts("identity ttyS0 ns16550a mmio=0x18818300 irq=0");
    return 0;
}

static int kick_once(int fd)
{
    sigset_t block, saved;
    int failure = 0, resumed = 0;
    sigemptyset(&block);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGTERM);
    sigaddset(&block, SIGHUP);
    sigaddset(&block, SIGQUIT);
    if (sigprocmask(SIG_BLOCK, &block, &saved))
        return -1;
    /* No blocking wait or user code between STOP and START. Always attempt
     * START, including after a failed STOP. Bounded retries only for cleanup;
     * never repeat STOP or replay UART data. SIGKILL cannot be cleaned up. */
    if (ioctl(fd, TCXONC, TCOOFF))
        failure = errno;
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        if (!ioctl(fd, TCXONC, TCOON)) {
            resumed = 1;
            break;
        }
        if (!failure)
            failure = errno;
    }
    if (sigprocmask(SIG_SETMASK, &saved, NULL) && !failure)
        failure = errno;
    printf("kick stop_start_attempted=1 resumed=%d error=%d\n", resumed, failure);
    if (failure) {
        errno = failure;
        return -1;
    }
    return 0;
}

static int run_fd(int fd, bool kick)
{
    int failure = 0;
    if (verify_uart(fd) || snapshot(fd, "before"))
        return -1;
    if (kick && kick_once(fd))
        failure = errno;
    if (kick) {
        const struct timespec delay = { .tv_nsec = 500000000 };
        /* One bounded observation interval; interrupted sleeps are not retried. */
        if (nanosleep(&delay, NULL) && !failure)
            failure = errno;
        if (snapshot(fd, "after") && !failure)
            failure = errno;
    }
    if (failure) {
        errno = failure;
        return -1;
    }
    return 0;
}

static bool owner_holds_uart(pid_t owner, dev_t device)
{
    char path[80];
    struct stat st;
    for (int fd = 0; fd <= 2; ++fd) {
        snprintf(path, sizeof(path), "/proc/%ld/fd/%d", (long)owner, fd);
        if (!stat(path, &st) && S_ISCHR(st.st_mode) && st.st_rdev == device)
            return true;
    }
    return false;
}

int main(int argc, char **argv)
{
    struct stat path, opened;
    char *end;
    long owner;
    int fd, rc, saved;
    bool kick = argc == 4 && !strcmp(argv[3], "--kick-once");
    if ((argc != 3 && !kick) || strcmp(argv[1], "--owner-pid")) {
        fprintf(stderr, "usage: %s --owner-pid GETTY_PID [--kick-once]\n", argv[0]);
        return 2;
    }
    errno = 0;
    owner = strtol(argv[2], &end, 10);
    if (errno || *end || owner <= 1 || owner > INT_MAX || owner == getpid()) {
        fputs("invalid owner pid\n", stderr);
        return 2;
    }
    if (stat("/dev/ttyS0", &path) || !S_ISCHR(path.st_mode) ||
        major(path.st_rdev) != 4 || minor(path.st_rdev) != 64 ||
        !owner_holds_uart((pid_t)owner, path.st_rdev)) {
        fputs("refusing: ttyS0 identity / existing owner not verified\n", stderr);
        return 1;
    }
    fd = open("/dev/ttyS0", O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        perror("open ttyS0");
        return 1;
    }
    if (fstat(fd, &opened) || !S_ISCHR(opened.st_mode) ||
        opened.st_rdev != path.st_rdev ||
        !owner_holds_uart((pid_t)owner, path.st_rdev)) {
        fputs("refusing: ttyS0 / owner changed during open\n", stderr);
        close(fd);
        return 1;
    }
    rc = run_fd(fd, kick);
    saved = errno;
    if (close(fd) && !rc) {
        rc = -1;
        saved = errno;
    }
    if (rc) {
        errno = saved;
        perror("uart diagnostic");
    }
    return rc ? 1 : 0;
}
