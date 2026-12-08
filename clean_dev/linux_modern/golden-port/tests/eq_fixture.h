#ifndef VF_EQ_FIXTURE_H
#define VF_EQ_FIXTURE_H
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
static const unsigned order[16] = {0,7,13,14,15,1,2,3,4,5,6,8,9,10,11,12};

struct hardware {
    uint32_t registers[0x180 / 4], integration[3];
    unsigned reads, writes, fail_read, fail_write, reads_in_call, writes_in_call;
    unsigned trigger_count, trigger_armed, all_zero, negative_counter;
    unsigned flush_armed[3], flush_count[3], final_phase;
};
static unsigned setting(const struct hardware *h, unsigned channel)
{
    const unsigned high[] = {20,12,4}, low[] = {16,20,8};
    return ((h->registers[0x1c / 4] >> high[channel]) & 1U) * 16 +
           ((h->registers[0x18 / 4] >> low[channel]) & 15U);
}
static int read_register(void *context, unsigned offset, uint32_t *value)
{
    struct hardware *h = context; ++h->reads; ++h->reads_in_call;
    assert(!(offset & 3) && offset < sizeof(h->registers));
    if (h->fail_read && h->reads == h->fail_read) return -EIO;
    if (offset >= 0x140) {
        unsigned channel = h->registers[0x100 / 4] & 3U; assert(channel < 3);
        unsigned index = setting(h, channel), bin = (offset - 0x140) / 4, logical = 0;
        while (order[logical] != bin) ++logical;
        unsigned window = index == channel + 2 ? 9 : 4;
        *value = h->all_zero || logical < window ? 0 : 11;
        if (h->negative_counter) *value = UINT32_MAX;
    } else *value = h->registers[offset / 4];
    return 0;
}
static int write_register(void *context, unsigned offset, uint32_t value)
{
    struct hardware *h = context; ++h->writes; ++h->writes_in_call;
    assert(!(offset & 3) && offset < 0x140);
    assert(offset == 0x18 || offset == 0x1c || offset == 0x34 || offset == 0xf0 ||
           offset == 0x100 || offset == 0x108 || offset == 0x130 ||
           offset == 0x08 || offset == 0x0c || offset == 0x10 || offset == 0x14 ||
           offset == 0x2c || offset == 0x30 || offset == 0x104 || offset == 0xa0 || offset == 0xac || offset == 0xb0);
    h->registers[offset / 4] = value;
    if (offset == 0xf0) {
        if (!(value & 0xe00)) h->trigger_armed = 1;
        else {
            assert(h->trigger_armed && (value & 0xe00) == 0xe00);
            h->trigger_armed = 0; ++h->trigger_count;
        }
    }
    if (offset == 0x108) {
        unsigned channel = h->registers[0x100 / 4] & 3U; assert(channel < 3);
        h->integration[channel] = value;
    }
    if (offset == 0x104) {
        unsigned channel = h->registers[0x100 / 4] & 3U; assert(channel < 3);
        if (value & 0x80000000U) h->flush_armed[channel] = 1;
        else { assert(h->flush_armed[channel]); h->flush_armed[channel] = 0; ++h->flush_count[channel]; }
    }
    if (offset == 0xa0) {
        if (value == 3) { assert(!h->final_phase); h->final_phase = 1; }
        else { assert(value == 0x83 && h->final_phase == 2); h->final_phase = 3; }
    }
    if (offset == 0xac) { assert(h->final_phase == 3 && (value & 0x11000000U) == 0x11000000U); h->final_phase = 4; }
    if (offset == 0xb0) {
        if (value == 0x80098) { assert(h->final_phase == 1); h->final_phase = 2; }
        else { assert(value == 0x380030 && h->final_phase == 4); h->final_phase = 5; }
    }
    return h->fail_write && h->writes == h->fail_write ? -EIO : 0;
}
static void hardware_initialize(struct hardware *h)
{
    memset(h, 0, sizeof(*h));
    for (unsigned i = 0; i < sizeof(h->registers) / sizeof(h->registers[0]); ++i) h->registers[i] = 0xabcdeff0;
}
#endif
