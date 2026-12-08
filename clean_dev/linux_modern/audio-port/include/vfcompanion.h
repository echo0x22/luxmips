/* AC6955F framing and single-owner transaction state, independent of UART I/O. */
#ifndef VF_COMPANION_H
#define VF_COMPANION_H

#include <stddef.h>
#include <stdint.h>

#define VFCP_PAYLOAD_MAX 128u
#define VFCP_FRAME_MAX (VFCP_PAYLOAD_MAX + 9u)

enum vfcp_state {
    VFCP_READY, VFCP_SENDING, VFCP_WAITING, VFCP_DONE, VFCP_FAULT, VFCP_PASSIVE
};

enum vfcp_action {
    VFCP_MUTE, VFCP_UNMUTE, VFCP_AUX, VFCP_FIBER
};

struct vfcp_packet {
    uint8_t id, command, length;
    uint8_t data[VFCP_PAYLOAD_MAX];
};

/* Called only for non-ACK packets. Must not block or initiate a transaction. */
typedef void (*vfcp_event_fn)(void *, const struct vfcp_packet *);

struct vfcp {
    enum vfcp_state state;
    int result;
    uint64_t request_id, deadline_ms;
    uint8_t tx[VFCP_FRAME_MAX], rx[VFCP_FRAME_MAX];
    size_t tx_size, tx_sent, rx_size;
    unsigned malformed, unsolicited_acks;
    vfcp_event_fn event;
    void *event_context;
};

/* Initialize only for a known fresh link epoch: no old command may still ACK.
 * Reinitializing after timeout without resetting the companion is not resync. */
void vfcp_init(struct vfcp *, vfcp_event_fn, void *);
/* Parse/counter-only startup with no epoch proof. begin() returns -EACCES. */
void vfcp_init_passive(struct vfcp *, vfcp_event_fn, void *);
int vfcp_encode(uint8_t command, const uint8_t *payload, size_t length,
                uint8_t out[VFCP_FRAME_MAX]);
/* Look for a frame at the start of a receive buffer holding used >= 1 bytes. Returns the
 * size of a complete frame with a valid header and checksum, 0 while the bytes may still
 * become one, or one of these: drop the first byte and look again. */
#define VFCP_FRAME_SKIP (-1)      /* byte 0 cannot start a frame */
#define VFCP_FRAME_MALFORMED (-2) /* a frame start with a bad length or checksum */
int vfcp_frame_check(const uint8_t *buffer, size_t used);
int vfcp_begin(struct vfcp *, enum vfcp_action, uint64_t request_id,
               uint64_t now_ms, unsigned timeout_ms);
int vfcp_tx_advance(struct vfcp *, size_t bytes, uint64_t now_ms);
int vfcp_feed(struct vfcp *, const void *, size_t, uint64_t now_ms);
int vfcp_tick(struct vfcp *, uint64_t now_ms);
void vfcp_transport_fault(struct vfcp *, int negative_errno);

/* Linux/POSIX adapter for an ALREADY configured, owned O_NONBLOCK fd.
 * Never opens UARTs, changes termios, DTR or RTS. The engine survives calls;
 * timeout/transport fault poisons it, so callers cannot reuse a late ACK.
 * Not a host device transport; live operations still run through vf320sh.py. */
int vfcp_exchange_fd(struct vfcp *, int fd, enum vfcp_action,
                     uint64_t request_id, unsigned timeout_ms);

#endif
