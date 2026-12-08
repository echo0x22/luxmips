/* The vfco owner state: what the daemon knows about the companion and when it may send. */
#include "vfcompanion_owner.h"
#include <errno.h>
#include <string.h>

static void event(void *context, const struct vfcp_packet *packet)
{
    struct vfco *owner = context;
    owner->events++;
    owner->last_command = packet->command;
    owner->last_length = packet->length;
    /* No payload logging: events may contain identities/names. No callback TX. */
}
void vfco_init(struct vfco *owner, int fd, int fresh,
               int (*local_mute)(void *), void *context)
{
    memset(owner, 0, sizeof(*owner));
    owner->uart_fd = fd;
    owner->fresh_epoch = !!fresh;
    owner->companion_muted = -1;
    owner->local_mute_result = -EAGAIN;
    owner->local_mute = local_mute;
    owner->local_context = context;
    if (fresh) vfcp_init(&owner->link, event, owner);
    else vfcp_init_passive(&owner->link, event, owner);
}
int vfco_local_mute(struct vfco *owner)
{
    owner->local_mute_result = owner->local_mute ?
        owner->local_mute(owner->local_context) : -ENOSYS;
    return owner->local_mute_result;
}
void vfco_fault(struct vfco *owner, int error)
{
    vfcp_transport_fault(&owner->link, error);
    owner->companion_muted = -1;
    owner->source = VFCO_UNKNOWN;
    (void)vfco_local_mute(owner);
}
int vfco_feed(struct vfco *owner, const void *bytes, size_t count, uint64_t now)
{
    int result;
    owner->received_bytes += count;
    result = vfcp_feed(&owner->link, bytes, count, now);
    if (result && owner->link.state == VFCP_FAULT) {
        owner->companion_muted = -1;
        owner->source = VFCO_UNKNOWN;
    }
    return result;
}
int vfco_control(struct vfco *owner, enum vfcp_action action, vfco_exchange_fn exchange)
{
    int result, local;
    if (action < VFCP_MUTE || action > VFCP_FIBER || !exchange) return -EINVAL;
    /* Also run fallback on rejected commands; never pretend companion mute ACK. */
    local = vfco_local_mute(owner);
    if (owner->link.state == VFCP_FAULT) return -EPIPE;
    if (!owner->fresh_epoch) return -EUCLEAN;
    if (action != VFCP_MUTE && local) return local;
    if (action != VFCP_MUTE && owner->companion_muted != 1) return -EPERM;
    if (action == VFCP_UNMUTE && owner->source == VFCO_UNKNOWN) return -EPERM;
    result = exchange(&owner->link, owner->uart_fd, action, ++owner->requests, 500);
    if (result) {
        if (owner->link.state == VFCP_FAULT) {
            owner->companion_muted = -1;
            owner->source = VFCO_UNKNOWN;
        }
        (void)vfco_local_mute(owner);
        return result;
    }
    if (action == VFCP_MUTE) owner->companion_muted = 1;
    if (action == VFCP_UNMUTE) owner->companion_muted = 0;
    if (action == VFCP_AUX) owner->source = VFCO_AUX;
    if (action == VFCP_FIBER) owner->source = VFCO_FIBER;
    return local;
}
const char *vfco_epoch_state(const struct vfco *owner)
{
    if (owner->link.state == VFCP_FAULT) return "poisoned";
    return owner->fresh_epoch ? "verified" : "unresolved-hardware-epoch";
}
