#include "vfhdmi_measure.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

struct hardware {
    uint32_t hctrl, vctrl;
    unsigned reads, writes, fail_read, fail_write;
    unsigned changed, interlaced, malformed, depth;
};
static int read_register(void *context, unsigned offset, unsigned width, uint32_t *value)
{
    struct hardware *h = context; ++h->reads;
    if (h->fail_read && h->reads == h->fail_read) return -EIO;
    unsigned numerator = h->depth == 10 ? 5 : h->depth == 12 ? 3 : h->depth == 16 ? 2 : 1;
    unsigned denominator = h->depth == 10 ? 4 : h->depth == 12 ? 2 : 1;
    if (offset == 0x140) { assert(width == 4); *value = h->hctrl; }
    else if (offset == 0x158) { assert(width == 4); *value = h->vctrl; }
    else if (offset == 0x180) { assert(width == 4); *value = h->interlaced ? 8 : 0; }
    else {
        assert(width == 2);
        if (offset == 0x14e) *value = (2200 + h->changed) * numerator / denominator;
        else if (offset == 0x14c) {
            /* Golden reads active-start after sync settling, before clearing
             * HCTRL.bit5. Do not assume selector-independent sampling. */
            assert(h->hctrl & 0x20);
            *value = 192 * numerator / denominator;
        }
        else if (offset == 0x150) *value = ((h->hctrl & 0x20) ? 44 : h->malformed ? 2300 : 1920) * numerator / denominator;
        else if (offset == 0x16c) *value = 1125;
        else if (offset == 0x168) *value = 1080;
        else if (offset == 0x164) *value = h->vctrl & 0x10 ? 4 : 40;
        else { assert(!"unexpected read register"); return -EINVAL; }
    }
    return 0;
}
static int write_register(void *context, unsigned offset, uint32_t value)
{
    struct hardware *h = context; ++h->writes;
    assert(offset == 0x140 || offset == 0x158);
    if (offset == 0x140) h->hctrl = value;
    else h->vctrl = value;
    /* A failed bus write may still have changed the hardware. */
    return h->fail_write && h->writes == h->fail_write ? -EIO : 0;
}
static void initialize(struct vf_hdmi_measure *m, struct hardware *h)
{
    const struct vf_hdmi_measure_ops ops = {read_register, write_register};
    *h = (struct hardware){.hctrl = 0xa5a50000, .vctrl = 0x5a5a0012, .depth = 8};
    assert(!vf_hdmi_measure_init(m, &ops, h, 0));
}
static void measurement_order_and_depth(void)
{
    const unsigned depths[] = {8,10,12,16};
    for (unsigned d = 0; d < 4; ++d) {
        struct vf_hdmi_measure m; struct hardware h; initialize(&m, &h); h.depth = depths[d];
        uint32_t original_h = h.hctrl, original_v = h.vctrl;
        assert(!vf_hdmi_measure_start(&m, 1, depths[d], 1, 0, 1000));
        assert(m.phase == VF_HDMI_MEASURE_HSYNC && (h.hctrl & 0x20));
        unsigned reads = h.reads, writes = h.writes;
        assert(!vf_hdmi_measure_step(&m, 1, 1, 99)); assert(h.reads == reads && h.writes == writes);
        assert(!vf_hdmi_measure_step(&m, 1, 1, 100)); assert(!(h.hctrl & 0x20));
        assert(!vf_hdmi_measure_step(&m, 1, 1, 200)); assert((h.vctrl & 0x12) == 0x10);
        assert(!vf_hdmi_measure_step(&m, 1, 1, 300)); assert(!(h.vctrl & 0x12));
        assert(vf_hdmi_measure_step(&m, 1, 1, 400) == 1);
        assert(m.phase == VF_HDMI_MEASURE_READY && !vf_hdmi_measure_needs_restore(&m));
        assert(h.hctrl == original_h && h.vctrl == original_v);
        const struct vf_hdmi_measure_result *r = &m.result;
        assert(r->h_total == 2200 && r->h_start == 192 && r->h_sync == 44 && r->h_active == 1920);
        assert(r->v_total == 1125 && r->v_sync == 5 && r->v_start == 41 && r->v_active == 1080 && !r->interlaced);
        assert(vf_hdmi_measure_start(&m, 2, depths[d], 0, 401, 1401) == -ENOLINK);
        assert(m.phase == VF_HDMI_MEASURE_FAILED && m.generation == 2);
    }
}
static void interruption_and_restoration(void)
{
    for (unsigned reason = 0; reason < 4; ++reason) {
        struct vf_hdmi_measure m; struct hardware h; initialize(&m, &h);
        assert(!vf_hdmi_measure_start(&m, 4, 8, 1, 0, 350));
        assert(!vf_hdmi_measure_step(&m, 4, 1, 100)); assert(!vf_hdmi_measure_step(&m, 4, 1, 200));
        h.hctrl |= 0x800; h.vctrl |= 0x800; /* Preserve unrelated updates while restoring only owned bits. */
        int result = reason == 0 ? vf_hdmi_measure_step(&m, 5, 1, 201) :
                     reason == 1 ? vf_hdmi_measure_step(&m, 4, 0, 201) :
                     reason == 2 ? vf_hdmi_measure_step(&m, 4, 1, 350) : vf_hdmi_measure_cancel(&m, 201);
        assert(result == (reason == 0 ? -ESTALE : reason == 1 ? -ENOLINK : reason == 2 ? -ETIMEDOUT : -ECANCELED));
        assert(m.phase == VF_HDMI_MEASURE_FAILED && !vf_hdmi_measure_needs_restore(&m));
        assert(h.hctrl == 0xa5a50800 && h.vctrl == 0x5a5a0812);
    }
}
static void failed_restoration_retains_owner(void)
{
    struct vf_hdmi_measure m; struct hardware h; initialize(&m, &h);
    assert(!vf_hdmi_measure_start(&m, 1, 8, 1, 0, 1000));
    h.fail_write = h.writes + 1;
    assert(vf_hdmi_measure_cancel(&m, 1) == -ECANCELED);
    assert(m.error == -ECANCELED && m.restore_error == -EIO && vf_hdmi_measure_needs_restore(&m));
    unsigned writes = h.writes;
    assert(vf_hdmi_measure_step(&m, 1, 1, 2) == -ECANCELED && h.writes == writes);
    assert(vf_hdmi_measure_start(&m, 2, 8, 1, 2, 1000) == -EBUSY);
    h.fail_write = 0;
    assert(vf_hdmi_measure_cancel(&m, 3) == -ECANCELED && !vf_hdmi_measure_needs_restore(&m));
    assert(!vf_hdmi_measure_start(&m, 2, 8, 1, 4, 1000));
    h.fail_read = h.reads + 1;
    assert(vf_hdmi_measure_cancel(&m, 5) == -ECANCELED && vf_hdmi_measure_needs_restore(&m));
    writes = h.writes; assert(!vf_hdmi_measure_owner_reset(&m, 6));
    assert(h.writes == writes && !vf_hdmi_measure_needs_restore(&m) && m.phase == VF_HDMI_MEASURE_IDLE);
}
static void coherence_and_unsupported_modes(void)
{
    for (unsigned kind = 0; kind < 3; ++kind) {
        struct vf_hdmi_measure m; struct hardware h; initialize(&m, &h); h.interlaced = kind == 1; h.malformed = kind == 2;
        assert(!vf_hdmi_measure_start(&m, 1, 8, 1, 0, 1000));
        for (unsigned now = 100; now <= 300; now += 100) assert(!vf_hdmi_measure_step(&m, 1, 1, now));
        h.changed = kind == 0;
        int result = vf_hdmi_measure_step(&m, 1, 1, 400);
        assert(result == (kind == 0 ? -EAGAIN : kind == 1 ? -ENOTSUP : -ERANGE));
        assert(m.phase == VF_HDMI_MEASURE_FAILED && !vf_hdmi_measure_needs_restore(&m));
    }
}
static void arguments_and_failed_initial_write(void)
{
    struct vf_hdmi_measure m; struct hardware h; initialize(&m, &h);
    assert(vf_hdmi_measure_start(&m, 1, 9, 1, 0, 1000) == -EINVAL);
    assert(vf_hdmi_measure_start(&m, 1, 8, 0, 0, 1000) == -ENOLINK && !h.writes);
    h.fail_write = 1;
    assert(vf_hdmi_measure_start(&m, 1, 8, 1, 1, 1000) == -EIO);
    assert(!vf_hdmi_measure_needs_restore(&m) && !(h.hctrl & 0x20));
    assert(vf_hdmi_measure_step(&m, 1, 1, 0) == -EINVAL);
}
static void every_io_failure_is_bounded(void)
{
    struct vf_hdmi_measure m; struct hardware h; initialize(&m, &h);
    assert(!vf_hdmi_measure_start(&m, 1, 8, 1, 0, 1000));
    for (unsigned now = 100; now <= 400; now += 100) assert(vf_hdmi_measure_step(&m, 1, 1, now) >= 0);
    unsigned reads = h.reads, writes = h.writes;
    for (unsigned write = 0; write < 2; ++write) for (unsigned ordinal = 1; ordinal <= (write ? writes : reads); ++ordinal) {
        initialize(&m, &h);
        if (write) h.fail_write = ordinal; else h.fail_read = ordinal;
        int result = vf_hdmi_measure_start(&m, 1, 8, 1, 0, 1000);
        for (unsigned now = 100; result >= 0 && now <= 400; now += 100) result = vf_hdmi_measure_step(&m, 1, 1, now);
        assert(result == -EIO && m.phase == VF_HDMI_MEASURE_FAILED);
        assert(h.reads < 40 && h.writes < 12);
        if (vf_hdmi_measure_needs_restore(&m)) assert(vf_hdmi_measure_cancel(&m, 500) == -EIO);
        assert(!vf_hdmi_measure_needs_restore(&m) && h.hctrl == 0xa5a50000 && h.vctrl == 0x5a5a0012);
    }
}
int main(void)
{
    measurement_order_and_depth(); interruption_and_restoration(); failed_restoration_retains_owner();
    coherence_and_unsupported_modes(); arguments_and_failed_initial_write(); every_io_failure_is_bounded();
    puts("HDMI timing: finite nonblocking measurement, generation/lock/deadline cancellation, restoration and mode bounds passed");
    return 0;
}
