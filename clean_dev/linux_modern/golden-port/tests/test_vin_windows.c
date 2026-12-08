#include "vfvin.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

static const struct vf_hdmi_measure_result hd = {
    .h_total = 2200, .h_sync = 44, .h_start = 192, .h_active = 1920,
    .v_total = 1125, .v_sync = 5, .v_start = 41, .v_active = 1080, .transport_depth_bits = 8
};
struct bank {
    uint32_t values[0x90/4];
    unsigned reads, writes, fail_read, fail_write, enable_at_commit;
    unsigned offsets[19]; uint32_t written[19];
};
static int read_register(void *context, unsigned offset, uint32_t *value)
{
    struct bank *b = context;
    assert(offset < sizeof(b->values) && !(offset & 3));
    if (++b->reads == b->fail_read) return -EIO;
    if (b->reads == 21 && b->enable_at_commit) b->values[0] |= 1;
    *value = b->values[offset/4];
    return 0;
}
static int write_register(void *context, unsigned offset, uint32_t value)
{
    struct bank *b = context;
    assert(offset < sizeof(b->values) && !(offset & 3) && b->writes < 19);
    b->offsets[b->writes] = offset; b->written[b->writes] = value;
    b->values[offset/4] = value;
    return ++b->writes == b->fail_write ? -EIO : 0;
}
static struct bank initialized_bank(void)
{
    struct bank b = {0};
    for (unsigned i = 0; i < sizeof(b.values)/sizeof(*b.values); ++i) b.values[i] = 0xffffffffU;
    b.values[0] = 0x12345678; b.values[2] = 0x12345678;
    return b;
}
static void geometry(void)
{
    struct vf_vin_plan memory;
    assert(!vf_vin_memory_plan(1920,1080,2,VF_VIN_TWO_EQUAL_PLANES,16U<<20,&memory));
    struct vf_vin_window_plan plan;
    assert(!vf_vin_window_plan_make(&hd,&memory,&plan));
    assert(plan.stride_units == 60 && plan.vertical_total == 1125);
    assert(plan.horizontal_sync_end == 44 && plan.horizontal_active_start == 192 && plan.horizontal_active_end == 2112);
    assert(plan.vertical_sync_end == 5 && plan.vertical_active_start == 41 && plan.vertical_active_end == 1121);
    assert(!vf_vin_memory_plan(1920,1080,2,VF_VIN_PACKED_REFERENCE,16U<<20,&memory));
    assert(!vf_vin_window_plan_make(&hd,&memory,&plan) && plan.stride_units == 240);
    for (unsigned width = 1; width <= 1920; ++width) {
        struct vf_hdmi_measure_result timing = hd; timing.h_active = width;
        assert(!vf_vin_memory_plan(width,1080,2,VF_VIN_TWO_EQUAL_PLANES,16U<<20,&memory));
        assert(!vf_vin_window_plan_make(&timing,&memory,&plan));
        assert(plan.horizontal_active_end - plan.horizontal_active_start == ((width+7U)&~7U));
        assert(plan.stride_units*32 >= width && plan.stride_units*32 - width < 32);
    }
    const struct vf_vin_window_plan before = plan;
    for (unsigned fault = 0; fault < 11; ++fault) {
        struct vf_hdmi_measure_result timing = hd;
        struct vf_vin_plan m = memory;
        switch (fault) {
        case 0: timing.interlaced = 1; break;
        case 1: timing.h_sync = 0; break;
        case 2: timing.h_sync = 193; break;
        case 3: timing.v_total = 4096; break;
        case 4: timing.h_total = 8192; break;
        case 5: timing.v_sync = 42; break;
        case 6: timing.v_start = 46; break;
        case 7: timing.h_active = UINT32_MAX; break;
        case 8: ++m.plane_bytes; break;
        case 9: timing.transport_depth_bits = 9; break;
        case 10:
            timing.h_active = 1919; timing.h_total = timing.h_start+timing.h_active;
            assert(!vf_vin_memory_plan(1919,1080,2,VF_VIN_TWO_EQUAL_PLANES,16U<<20,&m));
            break;
        }
        assert(vf_vin_window_plan_make(&timing,&m,&plan) < 0);
        assert(!memcmp(&plan,&before,sizeof(plan)));
    }
}
static void programming_and_faults(void)
{
    const struct vf_vin_ops ops = {read_register,write_register};
    struct vf_vin_plan memory;
    assert(!vf_vin_memory_plan(1920,1080,2,VF_VIN_TWO_EQUAL_PLANES,16U<<20,&memory));
    for (unsigned fault = 0; fault <= 43; ++fault) {
        struct bank b = initialized_bank(); struct vf_vin_window_result result;
        if (fault >= 1 && fault <= 21) b.fail_read = fault;
        if (fault >= 22 && fault <= 40) b.fail_write = fault-21;
        if (fault == 41) b.values[0] |= 1;
        if (fault == 42) b.values[2] |= 0x80000000U;
        if (fault == 43) b.enable_at_commit = 1;
        int status = vf_vin_configure_windows(&ops,&b,&hd,&memory,&result);
        assert(status == (!fault ? 0 : fault >= 41 ? -EBUSY : -EIO));
        assert(result.writes_attempted == b.writes && result.writes_completed == !fault);
        assert(b.reads <= 21 && b.writes <= 19);
        if (fault == 41 || fault == 42) assert(!b.writes);
        if (fault == 43) assert(b.writes == 18);
        if (!fault) {
            assert(b.reads == 21 && b.writes == 19 && b.values[0] == 0x92345678);
            assert(b.values[0x14/4] == 0x9465f03c); /* Original unused bits and storage flag preserved. */
            assert(b.values[0x10/4] == 0xf3ffffff);
            assert(b.values[0x70/4] == 0xe02ce000 && b.values[0x7c/4] == 0xe840e0c0);
            assert(b.values[0x74/4] == 0xe005e000 && b.values[0x78/4] == 0xefffefff);
            assert(b.values[0x80/4] == 0xe461e029 && b.values[0x84/4] == 0xefffefff);
            const unsigned offsets[] = {0x14,0x10,0x10,0x14,0x70,0x70,0x7c,0x7c,0x74,0x74,
                0x78,0x78,0x80,0x80,0x84,0x84,0x14,0x14,0};
            assert(!memcmp(b.offsets,offsets,sizeof(offsets)));
            assert(b.written[4] == 0xffffe000 && b.written[5] == b.values[0x70/4]);
        }
    }
    struct bank b = initialized_bank(); struct vf_vin_window_result result = {.writes_attempted = 77};
    struct vf_hdmi_measure_result timing = hd; timing.h_active = 1;
    assert(vf_vin_configure_windows(&ops,&b,&timing,&memory,&result) < 0);
    assert(!b.reads && !b.writes && result.writes_attempted == 77);
}
int main(void)
{
    geometry(); programming_and_faults();
    puts("VIN windows: measured geometry, rounded width, two-write fields and every I/O failure passed");
    return 0;
}
