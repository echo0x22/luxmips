/* AC6955F wire protocol: frame encoding and checking ("ac 69" header, length, checksum) and the
 * one-request-at-a-time transaction state (vfcp_*). No I/O; companion_fd.c drives a real fd. */
#include "vfcompanion.h"

#include <errno.h>
#include <limits.h>
#include <string.h>

static int active(const struct vfcp *c)
{
    return c->state == VFCP_SENDING || c->state == VFCP_WAITING;
}

static int fault(struct vfcp *c, int error)
{
    c->state = VFCP_FAULT;
    c->result = error;
    return error;
}

void vfcp_init(struct vfcp *c, vfcp_event_fn event, void *context)
{
    memset(c, 0, sizeof(*c));
    c->event = event;
    c->event_context = context;
}

void vfcp_init_passive(struct vfcp *c, vfcp_event_fn event, void *context)
{
    vfcp_init(c, event, context);
    c->state = VFCP_PASSIVE;
}

int vfcp_encode(uint8_t command, const uint8_t *payload, size_t length,
                uint8_t out[VFCP_FRAME_MAX])
{
    size_t i, size = length + 9;
    unsigned sum = 0;

    if (length > VFCP_PAYLOAD_MAX || (!payload && length) || !out)
        return -EINVAL;
    out[0] = 0xac;
    out[1] = 0x69;
    out[2] = (uint8_t)size;
    out[3] = (uint8_t)(size >> 8);
    out[4] = 0; /* Golden and device SDK use frame_id=0, not a sequence. */
    out[5] = command;
    out[6] = (uint8_t)length;
    if (length)
        memcpy(out + 7, payload, length);
    for (i = 0; i < size - 2; i++)
        sum += out[i];
    out[size - 2] = (uint8_t)sum;
    out[size - 1] = (uint8_t)(sum >> 8);
    return (int)size;
}

int vfcp_tick(struct vfcp *c, uint64_t now)
{
    if (!c)
        return -EINVAL;
    if (active(c) && now >= c->deadline_ms)
        return fault(c, -ETIMEDOUT);
    return c->state == VFCP_FAULT ? c->result : 0;
}

int vfcp_begin(struct vfcp *c, enum vfcp_action action, uint64_t id,
               uint64_t now, unsigned timeout)
{
    uint8_t command, value;
    int n;

    if (!c || !timeout || timeout > 2000 || now > UINT64_MAX - timeout)
        return -EINVAL;
    if (c->state == VFCP_FAULT)
        return -EPIPE;
    if (c->state == VFCP_PASSIVE)
        return -EACCES;
    if (active(c))
        return -EBUSY;
    if (c->rx_size)
        return -EAGAIN; /* Caller must finish a partial incoming frame first. */
    switch (action) {
    case VFCP_MUTE:   command = 0xc7; value = 1; break;
    case VFCP_UNMUTE: command = 0xc7; value = 0; break;
    case VFCP_AUX:    command = 0xc8; value = 0; break;
    case VFCP_FIBER:  command = 0xc8; value = 1; break;
    default: return -EINVAL;
    }
    n = vfcp_encode(command, &value, 1, c->tx);
    if (n < 0)
        return n;
    c->tx_size = (size_t)n;
    c->tx_sent = 0;
    c->request_id = id;
    c->deadline_ms = now + timeout;
    c->result = -EINPROGRESS;
    c->state = VFCP_SENDING;
    return 0;
}

int vfcp_tx_advance(struct vfcp *c, size_t bytes, uint64_t now)
{
    int ret = vfcp_tick(c, now);
    if (ret)
        return ret;
    if (c->state != VFCP_SENDING || bytes > c->tx_size - c->tx_sent)
        return -EINVAL;
    c->tx_sent += bytes;
    if (c->tx_sent == c->tx_size)
        c->state = VFCP_WAITING;
    return 0;
}

static void discard(struct vfcp *c, size_t count)
{
    c->rx_size -= count;
    memmove(c->rx, c->rx + count, c->rx_size);
}

int vfcp_frame_check(const uint8_t *b, size_t used)
{
    size_t i, total;
    unsigned sum = 0;

    if (b[0] != 0xac)
        return VFCP_FRAME_SKIP;
    if (used < 2)
        return 0;
    if (b[1] != 0x69)
        return VFCP_FRAME_SKIP;
    if (used < 7)
        return 0;
    total = b[2] | ((size_t)b[3] << 8);
    if (total < 9 || total > VFCP_FRAME_MAX || total != (size_t)b[6] + 9)
        return VFCP_FRAME_MALFORMED;
    if (used < total)
        return 0;
    for (i = 0; i < total - 2; i++)
        sum += b[i];
    if ((sum & 0xffff) != (unsigned)(b[total - 2] | (b[total - 1] << 8)))
        return VFCP_FRAME_MALFORMED;
    return (int)total;
}

static int parse(struct vfcp *c)
{
    while (c->rx_size) {
        int total = vfcp_frame_check(c->rx, c->rx_size);
        struct vfcp_packet p;

        if (!total)
            return 0;
        if (total < 0) {
            if (total == VFCP_FRAME_MALFORMED)
                c->malformed++;
            discard(c, 1);
            continue;
        }
        p.id = c->rx[4];
        p.command = c->rx[5];
        p.length = c->rx[6];
        memcpy(p.data, c->rx + 7, p.length);
        discard(c, (size_t)total);
        if (p.command == 0) {
            if (p.id != 0 || p.length != 1) {
                c->malformed++;
                continue;
            }
            if (c->state == VFCP_SENDING)
                return fault(c, -EPROTO); /* ACK cannot precede complete TX. */
            if (c->state != VFCP_WAITING) {
                c->unsolicited_acks++;
                continue;
            }
            if (p.data[0] != 0)
                return fault(c, -EREMOTEIO);
            c->state = VFCP_DONE;
            c->result = 0;
        } else if (c->event) {
            c->event(c->event_context, &p);
        }
    }
    return 0;
}

int vfcp_feed(struct vfcp *c, const void *bytes, size_t length, uint64_t now)
{
    const uint8_t *p = bytes;
    int ret = vfcp_tick(c, now);
    if (ret)
        return ret;
    if (!bytes && length)
        return -EINVAL;
    while (length--) {
        if (c->rx_size >= sizeof(c->rx))
            return fault(c, -EOVERFLOW);
        c->rx[c->rx_size++] = *p++;
        ret = parse(c);
        if (ret)
            return ret;
    }
    return 0;
}

void vfcp_transport_fault(struct vfcp *c, int error)
{
    if (c)
        fault(c, error < 0 ? error : -EIO);
}
