#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <linux/serial.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>

static int test_ioctl(int, unsigned long, ...);
static int test_sigprocmask(int, const sigset_t *, sigset_t *);
static int test_nanosleep(const struct timespec *, struct timespec *);
#define ioctl test_ioctl
#define sigprocmask test_sigprocmask
#define nanosleep test_nanosleep
#define main vf_uart_tx_main
#include "vf-uart-tx.c"
#undef main
#undef ioctl
#undef sigprocmask
#undef nanosleep

static int stop_calls, start_calls, sleep_calls, block_calls, restore_calls;
static int bad_identity, fail_before, fail_after, fail_stop, fail_start, fail_block;
static int queue_reads, in_block;

static int test_ioctl(int fd, unsigned long request, ...)
{
    va_list ap;
    assert(fd == 99);
    va_start(ap, request);
    if (request == TIOCGSERIAL) {
        struct serial_struct *s = va_arg(ap, struct serial_struct *);
        memset(s, 0, sizeof(*s));
        s->line = bad_identity ? 1 : 0;
        s->type = PORT_16550A;
        s->io_type = SERIAL_IO_MEM;
        s->iomem_base = (void *)(uintptr_t)0x18818300;
    } else if (request == TIOCOUTQ) {
        int *out = va_arg(ap, int *);
        ++queue_reads;
        if ((queue_reads == 1 && fail_before) || (queue_reads == 2 && fail_after)) {
            errno = EIO;
            va_end(ap);
            return -1;
        }
        *out = start_calls ? 32 : 48;
    } else if (request == TIOCGICOUNT) {
        struct serial_icounter_struct *count = va_arg(ap, struct serial_icounter_struct *);
        memset(count, 0, sizeof(*count));
        count->tx = start_calls ? 104 : 88;
    } else if (request == TCXONC) {
        int action = va_arg(ap, int);
        assert(in_block);
        if (action == TCOOFF) {
            ++stop_calls;
            if (fail_stop) {
                errno = EIO;
                va_end(ap);
                return -1;
            }
        } else {
            assert(action == TCOON);
            ++start_calls;
            if (start_calls <= fail_start) {
                errno = EINTR;
                va_end(ap);
                return -1;
            }
        }
    } else {
        assert(!"unexpected ioctl: modem/termios/data operations forbidden");
    }
    va_end(ap);
    return 0;
}

static int test_sigprocmask(int how, const sigset_t *set, sigset_t *old)
{
    assert(set);
    if (how == SIG_BLOCK) {
        ++block_calls;
        assert(sigismember(set, SIGINT) && sigismember(set, SIGTERM));
        assert(sigismember(set, SIGHUP) && sigismember(set, SIGQUIT));
        if (fail_block) {
            errno = EINVAL;
            return -1;
        }
        sigemptyset(old);
        in_block = 1;
    } else {
        assert(how == SIG_SETMASK && in_block);
        ++restore_calls;
        in_block = 0;
    }
    return 0;
}

static int test_nanosleep(const struct timespec *delay, struct timespec *remaining)
{
    assert(!in_block && !remaining);
    assert(delay->tv_sec == 0 && delay->tv_nsec == 500000000);
    ++sleep_calls;
    return 0;
}

static void reset(void)
{
    stop_calls = start_calls = sleep_calls = block_calls = restore_calls = 0;
    bad_identity = fail_before = fail_after = fail_stop = fail_start = fail_block = 0;
    queue_reads = in_block = 0;
}

int main(void)
{
    reset();
    assert(!run_fd(99, false));
    assert(queue_reads == 1 && !stop_calls && !start_calls && !block_calls && !sleep_calls);
    reset(); bad_identity = 1;
    assert(run_fd(99, true) == -1 && errno == ENODEV);
    assert(!queue_reads && !block_calls && !stop_calls);
    reset(); fail_before = 1;
    assert(run_fd(99, true) == -1 && !stop_calls && !block_calls);
    reset();
    assert(!run_fd(99, true));
    assert(stop_calls == 1 && start_calls == 1 && queue_reads == 2);
    assert(sleep_calls == 1 && block_calls == 1 && restore_calls == 1);
    reset(); fail_stop = 1;
    assert(run_fd(99, true) == -1 && errno == EIO);
    assert(stop_calls == 1 && start_calls == 1 && restore_calls == 1 && queue_reads == 2);
    reset(); fail_start = 1;
    assert(run_fd(99, true) == -1 && errno == EINTR);
    assert(stop_calls == 1 && start_calls == 2 && restore_calls == 1);
    reset(); fail_start = 10;
    assert(run_fd(99, true) == -1 && start_calls == 3 && restore_calls == 1);
    reset(); fail_block = 1;
    assert(run_fd(99, true) == -1 && !stop_calls && !start_calls);
    reset(); fail_after = 1;
    assert(run_fd(99, true) == -1 && start_calls == 1 && restore_calls == 1);
    puts("PASS 9 UART helper cases: inspect, identity, precheck, kick, STOP failure, START retry, bounded failure, signal guard, postcheck");
    return 0;
}
