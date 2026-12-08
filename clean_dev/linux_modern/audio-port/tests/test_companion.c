/* AC6955F framing and transaction state (src/companion.c): wire vectors, corrupt and split
 * input, timeouts, stale ACKs and NACKs. Pure memory; no fd. */
#include "vfcompanion.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

static const uint8_t mute[] = {0xac,0x69,0x0a,0,0,0xc7,1,1,0xe8,1};
static const uint8_t unmute[] = {0xac,0x69,0x0a,0,0,0xc7,1,0,0xe7,1};
static const uint8_t ack[] = {0xac,0x69,0x0a,0,0,0,1,0,0x20,1};
static unsigned events;
static void event(void *ctx, const struct vfcp_packet *p)
{
    assert(ctx == &events);
    assert(p->command == 0x45 || p->command == 0x7f);
    events++;
}

static void begin(struct vfcp *c)
{
    vfcp_init(c, event, &events);
    assert(vfcp_begin(c, VFCP_MUTE, 123, 1000, 420) == 0);
    assert(c->request_id == 123);
    assert(c->tx_size == sizeof(mute) && !memcmp(c->tx, mute, sizeof(mute)));
}

static void test_wire(void)
{
    struct vfcp c;
    uint8_t out[VFCP_FRAME_MAX], payload[VFCP_PAYLOAD_MAX];
    size_t i;
    begin(&c);
    assert(vfcp_begin(&c, VFCP_UNMUTE, 124, 1001, 420) == -EBUSY);
    assert(vfcp_tx_advance(&c, 3, 1001) == 0 && c.state == VFCP_SENDING);
    assert(vfcp_tx_advance(&c, 8, 1001) == -EINVAL);
    assert(vfcp_tx_advance(&c, 7, 1002) == 0 && c.state == VFCP_WAITING);
    for (i = 0; i < sizeof(ack); i++)
        assert(vfcp_feed(&c, ack+i, 1, 1003+i) == 0);
    assert(c.state == VFCP_DONE && c.result == 0);
    assert(vfcp_begin(&c, VFCP_UNMUTE, 124, 1020, 420) == 0);
    assert(!memcmp(c.tx, unmute, sizeof(unmute)));
    assert(vfcp_encode(1, payload, VFCP_PAYLOAD_MAX+1, out) == -EINVAL);
    assert(vfcp_encode(1, NULL, 1, out) == -EINVAL);
    assert(vfcp_encode(1, NULL, 0, out) == 9);
    for (i=0; i<sizeof(payload); i++) payload[i] = (uint8_t)i;
    assert(vfcp_encode(0x7f, payload, sizeof(payload), out) == VFCP_FRAME_MAX);
    assert(vfcp_tx_advance(&c, c.tx_size, 1021) == 0);
    events=0;
    assert(vfcp_feed(&c, out, sizeof(out), 1022) == 0 && events==1);
    assert(c.state == VFCP_WAITING);
    puts("PASS wire vectors, partial TX/RX, maximum payload, unsolicited events");
}

static void test_corruption(void)
{
    struct vfcp c;
    uint8_t bad[sizeof(ack)], pkt[VFCP_FRAME_MAX], value=1;
    int n;
    begin(&c);
    assert(vfcp_tx_advance(&c, c.tx_size, 1001)==0);
    memcpy(bad, ack, sizeof(bad));bad[8]^=1;
    assert(vfcp_feed(&c,bad,sizeof(bad),1002)==0 && c.state==VFCP_WAITING);
    assert(c.malformed==1);
    memcpy(bad,ack,sizeof(bad));bad[3]=0xff;
    assert(vfcp_feed(&c,bad,sizeof(bad),1002)==0 && c.state==VFCP_WAITING);
    memcpy(bad,ack,sizeof(bad));bad[6]=2;
    assert(vfcp_feed(&c,bad,sizeof(bad),1002)==0 && c.state==VFCP_WAITING);
    n=vfcp_encode(0x45,&value,1,pkt);
    assert(n==10);
    memcpy(pkt+n,ack,sizeof(ack));
    events=0;
    assert(vfcp_feed(&c,pkt,n+sizeof(ack),1003)==0);
    assert(events==1 && c.state==VFCP_DONE && c.malformed==3);
    begin(&c);
    assert(vfcp_tx_advance(&c,c.tx_size,1001)==0);
    memcpy(bad,ack,sizeof(bad));bad[4]=1;bad[8]++;
    assert(vfcp_feed(&c,bad,sizeof(bad),1002)==0 && c.state==VFCP_WAITING);
    assert(vfcp_feed(&c,ack,sizeof(ack),1003)==0 && c.state==VFCP_DONE);
    puts("PASS checksum/length/id rejection and parser resynchronization");
}

static void test_epoch(void)
{
    struct vfcp c;
    uint8_t nack[VFCP_FRAME_MAX], value=1;
    begin(&c);
    assert(vfcp_feed(&c,ack,sizeof(ack),1001)==-EPROTO);
    assert(c.state==VFCP_FAULT);
    assert(vfcp_begin(&c,VFCP_UNMUTE,124,1002,420)==-EPIPE);
    begin(&c);
    assert(vfcp_tx_advance(&c,c.tx_size,1001)==0);
    assert(vfcp_tick(&c,1419)==0);
    assert(vfcp_feed(&c,ack,sizeof(ack),1420)==-ETIMEDOUT);
    assert(vfcp_begin(&c,VFCP_UNMUTE,124,1421,420)==-EPIPE);
    assert(vfcp_feed(&c,ack,sizeof(ack),1422)==-ETIMEDOUT);
    begin(&c);
    assert(vfcp_tx_advance(&c,c.tx_size,1001)==0);
    assert(vfcp_encode(0,&value,1,nack)==10);
    assert(vfcp_feed(&c,nack,10,1002)==-EREMOTEIO);
    assert(c.state==VFCP_FAULT);
    vfcp_init(&c,NULL,NULL);
    assert(vfcp_feed(&c,ack,sizeof(ack),0)==0 && c.unsolicited_acks==1);
    assert(vfcp_begin(&c,VFCP_MUTE,1,UINT64_MAX,420)==-EINVAL);
    assert(vfcp_begin(&c,VFCP_MUTE,1,0,0)==-EINVAL);
    assert(vfcp_begin(&c,VFCP_MUTE,1,0,2001)==-EINVAL);
    assert(vfcp_begin(&c,(enum vfcp_action)99,1,0,420)==-EINVAL);
    assert(vfcp_feed(&c,ack,3,1)==0);
    assert(vfcp_begin(&c,VFCP_MUTE,1,2,420)==-EAGAIN);
    assert(vfcp_feed(&c,ack+3,sizeof(ack)-3,3)==0);
    assert(vfcp_begin(&c,VFCP_MUTE,1,4,420)==0);
    vfcp_transport_fault(&c,-EIO);
    assert(vfcp_begin(&c,VFCP_UNMUTE,2,5,420)==-EPIPE);
    puts("PASS no ACK before TX, timeout poison, stale ACK isolation, NACK and invalid inputs");
}

int main(void)
{
    test_wire();test_corruption();test_epoch();
    return 0;
}
