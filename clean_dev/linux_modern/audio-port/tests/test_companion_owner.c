/* vfco owner rules with a fake exchange: no wire commands without a fresh epoch, mute before
 * source and unmute, poisoning after a timeout, and the local mute fallback. */
#include "vfcompanion_owner.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

static int mute_calls;
static int local_mute(void *context)
{
    int *result = context;
    mute_calls++;
    return *result;
}
static int exchange_calls, exchange_result;
static int exchange(struct vfcp *c, int fd, enum vfcp_action action,
                    uint64_t id, unsigned timeout)
{
    (void)fd; (void)action; (void)id; (void)timeout;
    exchange_calls++;
    if (exchange_result) vfcp_transport_fault(c, exchange_result);
    return exchange_result;
}
int main(void)
{
    struct vfco owner;
    int local_result = 0;
    unsigned char packet[VFCP_FRAME_MAX], zero = 0;
    int length = vfcp_encode(0, &zero, 1, packet);
    /* No production freshness provider exists. A stale ACK cannot promote it. */
    vfco_init(&owner, -1, 0, local_mute, &local_result);
    assert(owner.link.state == VFCP_PASSIVE);
    assert(vfcp_begin(&owner.link, VFCP_MUTE, 1, 0, 500) == -EACCES);
    assert(vfco_feed(&owner, packet, (size_t)length, 10) == 0);
    assert(owner.link.unsolicited_acks == 1);
    assert(vfco_control(&owner, VFCP_UNMUTE, exchange) == -EUCLEAN);
    assert(exchange_calls == 0 && mute_calls == 1 && owner.local_mute_result == 0);
    assert(owner.companion_muted == -1 && !owner.fresh_epoch);
    /* A fixture owns a simulated reset; only this trusted C boundary grants it. */
    vfco_init(&owner, 1, 1, local_mute, &local_result);
    assert(vfco_control(&owner, VFCP_UNMUTE, exchange) == -EPERM);
    assert(exchange_calls == 0);
    assert(vfco_control(&owner, VFCP_MUTE, exchange) == 0);
    assert(owner.companion_muted == 1);
    assert(vfco_control(&owner, VFCP_FIBER, exchange) == 0);
    assert(owner.source == VFCO_FIBER);
    assert(vfco_control(&owner, VFCP_UNMUTE, exchange) == 0);
    assert(owner.companion_muted == 0);
    assert(vfco_control(&owner, VFCP_AUX, exchange) == -EPERM);
    exchange_result = -ETIMEDOUT;
    assert(vfco_control(&owner, VFCP_MUTE, exchange) == -ETIMEDOUT);
    assert(owner.link.state == VFCP_FAULT && owner.companion_muted == -1);
    int calls = exchange_calls;
    assert(vfco_control(&owner, VFCP_MUTE, exchange) == -EPIPE);
    assert(exchange_calls == calls && owner.local_mute_result == 0);
    assert(vfco_feed(&owner, packet, (size_t)length, 100) == -ETIMEDOUT);
    assert(owner.companion_muted == -1);
    /* Mute failure is explicit; never claim ALSA fallback succeeded. */
    local_result = -ENODEV;
    vfco_init(&owner, -1, 0, local_mute, &local_result);
    assert(vfco_local_mute(&owner) == -ENODEV);
    assert(owner.local_mute_result == -ENODEV);
    puts("owner quarantine, source ordering, stale ACK, poison, fallback: PASS");
    return 0;
}
