/* One AC6955F request/ACK exchange over a nonblocking UART fd, bounded by a deadline. */
#define _POSIX_C_SOURCE 200809L
#include "vfcompanion.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>

static int now_ms(uint64_t *out)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts))
        return -errno;
    *out = (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
    return 0;
}

int vfcp_exchange_fd(struct vfcp *c, int fd, enum vfcp_action action,
                     uint64_t id, unsigned timeout)
{
    uint8_t bytes[256];
    uint64_t now = 0, deadline;
    int ret, flags;
    size_t drained = 0;

    if (!c || fd < 0 || !timeout || timeout > 2000 ||
        action < VFCP_MUTE || action > VFCP_FIBER)
        return -EINVAL;
    flags = fcntl(fd, F_GETFL);
    if (flags < 0)
        return -errno;
    if (!(flags & O_NONBLOCK))
        return -EINVAL;
    if (c->state == VFCP_FAULT)
        return -EPIPE;
    if (c->state == VFCP_SENDING || c->state == VFCP_WAITING)
        return -EBUSY;
    if ((ret = now_ms(&now)))
        goto failed;
    deadline = now + timeout;
    /* Consume old input BEFORE sending. The protocol has no request sequence.
     * This is not a substitute for a fresh epoch after a previous timeout. */
    for (;;) {
        ssize_t n;
        if ((ret = now_ms(&now)))
            goto failed;
        if (now >= deadline)
            return -EAGAIN;
        n = read(fd, bytes, sizeof(bytes));
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            break;
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            ret = n == 0 ? -ECONNRESET : -errno;
            goto failed;
        }
        if ((ret = now_ms(&now)) || (ret = vfcp_feed(c, bytes, (size_t)n, now)))
            goto failed;
        drained += (size_t)n;
        if (drained >= 4096)
            return -EAGAIN;
    }
    if ((ret = now_ms(&now)))
        goto failed;
    if (now >= deadline)
        return -EAGAIN;
    ret = vfcp_begin(c, action, id, now, (unsigned)(deadline - now));
    if (ret)
        return ret;
    while (c->state != VFCP_DONE) {
        struct pollfd p = { .fd = fd, .events = POLLIN };
        if ((ret = now_ms(&now)) || (ret = vfcp_tick(c, now)))
            goto failed;
        if (c->state == VFCP_SENDING)
            p.events |= POLLOUT;
        ret = poll(&p, 1, (int)(c->deadline_ms - now));
        if (ret < 0 && errno == EINTR)
            continue;
        if (ret < 0) {
            ret = -errno;
            goto failed;
        }
        if ((ret = now_ms(&now)) || (ret = vfcp_tick(c, now)))
            goto failed;
        /* Read first: a preexisting ACK during partial TX is ambiguous. */
        if (p.revents & POLLIN) {
            ssize_t n = read(fd, bytes, sizeof(bytes));
            if (n > 0) {
                if ((ret = vfcp_feed(c, bytes, (size_t)n, now)))
                    goto failed;
            } else if (n == 0) {
                ret = -ECONNRESET;
                goto failed;
            } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                ret = -errno;
                goto failed;
            }
        }
        if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            ret = -ECONNRESET;
            goto failed;
        }
        if ((p.revents & POLLOUT) && c->state == VFCP_SENDING) {
            ssize_t n = write(fd, c->tx + c->tx_sent, c->tx_size - c->tx_sent);
            if (n > 0) {
                if ((ret = vfcp_tx_advance(c, (size_t)n, now)))
                    goto failed;
            } else if (n == 0) {
                ret = -EIO;
                goto failed;
            } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                ret = -errno;
                goto failed;
            }
        }
    }
    return 0;
failed:
    vfcp_transport_fault(c, ret);
    return ret;
}
