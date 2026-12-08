#include "vfvin.h"
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void layouts_and_extents(void)
{
    struct vf_vin_plan plan; struct vf_vin_buffer buffer;
    assert(!vf_vin_memory_plan(1920,1080,4,VF_VIN_TWO_EQUAL_PLANES,16U<<20,&plan));
    assert(plan.padded_width == 1920 && plan.padded_height == 1088 && plan.plane_bytes == 2088960);
    assert(plan.frame_bytes == 4177920 && plan.total_bytes == 16711680);
    for (unsigned index = 0; index < 4; ++index) {
        assert(!vf_vin_buffer_bind(&plan,0x01000000,plan.total_bytes,index,&buffer));
        assert(buffer.first_dma == 0x01000000 + plan.frame_bytes * index);
        assert(buffer.second_dma == buffer.first_dma + plan.plane_bytes);
        assert(buffer.first_bytes == plan.plane_bytes && buffer.second_bytes == plan.plane_bytes);
    }
    assert(!vf_vin_memory_plan(640,480,2,VF_VIN_PACKED_REFERENCE,16U<<20,&plan));
    assert(plan.padded_width == 1920 && plan.padded_height == 1088 && plan.frame_bytes == 8355840);
    assert(!vf_vin_buffer_bind(&plan,0x1000000,plan.total_bytes,1,&buffer));
    assert(buffer.first_dma == buffer.second_dma && buffer.first_bytes == 8355840 && buffer.second_bytes == 8355840);
    assert(vf_vin_memory_plan(640,480,3,VF_VIN_PACKED_REFERENCE,16U<<20,&plan) == -ENOSPC);
    for (unsigned width = 1; width <= 1920; ++width) {
        assert(!vf_vin_memory_plan(width,1079,2,VF_VIN_TWO_EQUAL_PLANES,16U<<20,&plan));
        assert(plan.padded_width >= width && plan.padded_width - width < 32 && !(plan.padded_width & 31));
        assert(plan.padded_height == 1088 && plan.total_bytes <= 16U<<20);
    }
    for (unsigned height = 1; height <= 1080; ++height) {
        assert(!vf_vin_memory_plan(1919,height,2,VF_VIN_TWO_EQUAL_PLANES,16U<<20,&plan));
        assert(plan.padded_height >= height && plan.padded_height - height < 16 && !(plan.padded_height & 15));
    }
    const struct vf_vin_plan before = plan;
    assert(vf_vin_memory_plan(0,1,2,VF_VIN_TWO_EQUAL_PLANES,16U<<20,&plan) == -EINVAL);
    assert(vf_vin_memory_plan(UINT32_MAX,1,2,VF_VIN_TWO_EQUAL_PLANES,16U<<20,&plan) == -EINVAL);
    assert(vf_vin_memory_plan(1,1,5,VF_VIN_TWO_EQUAL_PLANES,16U<<20,&plan) == -EINVAL);
    assert(vf_vin_memory_plan(1,1,2,(enum vf_vin_storage)2,16U<<20,&plan) == -EINVAL);
    assert(vf_vin_memory_plan(1,1,2,VF_VIN_TWO_EQUAL_PLANES,32U<<20,&plan) == -EINVAL);
    assert(!memcmp(&plan,&before,sizeof(plan)));
    buffer.first_dma = 71;
    assert(vf_vin_buffer_bind(&plan,0x1000020,plan.total_bytes,0,&buffer) == -EINVAL);
    assert(vf_vin_buffer_bind(&plan,0xa1000000,plan.total_bytes,0,&buffer) == -ERANGE);
    assert(vf_vin_buffer_bind(&plan,0x1fffff00,plan.total_bytes,0,&buffer) == -ERANGE);
    assert(vf_vin_buffer_bind(&plan,0x1000000,UINT64_MAX,0,&buffer) == -ERANGE);
    assert(vf_vin_buffer_bind(&plan,0x1000000,plan.total_bytes-1,0,&buffer) == -ENOSPC);
    assert(vf_vin_buffer_bind(&plan,0x1000000,plan.total_bytes,2,&buffer) == -EINVAL);
    ++plan.plane_bytes;
    assert(vf_vin_buffer_bind(&plan,0x1000000,plan.total_bytes,0,&buffer) == -EINVAL);
    assert(buffer.first_dma == 71);
}
struct hardware {
    uint32_t control, status, values[5];
    unsigned offsets[5], reads, writes, fail_read, fail_write, enable_at_commit, positive_error;
};
static int read_register(void *context, unsigned offset, uint32_t *value)
{
    struct hardware *h = context; ++h->reads;
    assert(offset == 0 || offset == 8);
    if (h->reads == h->fail_read) return h->positive_error ? 1 : -EIO;
    if (h->reads == 3 && h->enable_at_commit) h->control |= 1;
    *value = offset == 0 ? h->control : h->status;
    return 0;
}
static int write_register(void *context, unsigned offset, uint32_t value)
{
    struct hardware *h = context; assert(h->writes < 5);
    h->offsets[h->writes] = offset; h->values[h->writes] = value; ++h->writes;
    if (!offset) h->control = value;
    return h->writes == h->fail_write ? (h->positive_error ? 1 : -EIO) : 0;
}
static void idle_programming_and_faults(void)
{
    const struct vf_vin_ops ops = {read_register,write_register};
    struct vf_vin_plan plan;
    assert(!vf_vin_memory_plan(1280,720,3,VF_VIN_TWO_EQUAL_PLANES,16U<<20,&plan));
    for (unsigned fault = 0; fault < 11; ++fault) {
        struct hardware h = {.control = 0x12345678}; struct vf_vin_program_result result = {0};
        if (fault == 1) h.control |= 1;
        if (fault == 2) h.status |= 0x80000000U;
        if (fault >= 3 && fault <= 5) h.fail_read = fault - 2;
        if (fault >= 6) h.fail_write = fault - 5;
        int status = vf_vin_program_idle(&ops,&h,&plan,0x01000000,plan.total_bytes,1,&result);
        assert(status == (!fault ? 0 : fault <= 2 ? -EBUSY : -EIO));
        assert(result.writes_attempted == h.writes && result.writes_completed == (!fault));
        assert(result.buffer.first_dma == 0x01000000 + plan.frame_bytes);
        assert(h.reads <= 3 && h.writes <= 5);
        if (!fault) {
            const unsigned offsets[] = {0x50,0x58,0x54,0x5c,0};
            assert(!memcmp(h.offsets,offsets,sizeof(offsets)));
            assert(h.values[0] == result.buffer.first_dma && h.values[1] == result.buffer.first_dma);
            assert(h.values[2] == result.buffer.second_dma && h.values[3] == result.buffer.second_dma);
            assert(h.values[4] == 0x92345678 && !(h.control & 1));
        }
        if (fault <= 4 && fault) assert(!h.writes);
        if (fault == 5) assert(h.writes == 4); /* Commit-control read failed after addresses changed. */
    }
    struct hardware h = {0}; struct vf_vin_program_result result = {.writes_attempted = 91};
    assert(vf_vin_program_idle(&ops,&h,&plan,0xa1000000,plan.total_bytes,0,&result) == -ERANGE);
    assert(!h.reads && !h.writes && result.writes_attempted == 91);
    h = (struct hardware){.enable_at_commit = 1};
    assert(vf_vin_program_idle(&ops,&h,&plan,0x1000000,plan.total_bytes,0,&result) == -EBUSY);
    assert(h.writes == 4 && result.writes_attempted == 4 && !result.writes_completed);
    for (unsigned write_fault = 0; write_fault < 2; ++write_fault) {
        h = (struct hardware){.fail_read = !write_fault, .fail_write = write_fault, .positive_error = 1};
        assert(vf_vin_program_idle(&ops,&h,&plan,0x1000000,plan.total_bytes,0,&result) == -EIO);
        assert(result.writes_attempted == write_fault && !result.writes_completed);
    }
    assert(vf_vin_memory_plan(1,1,2,VF_VIN_TWO_EQUAL_PLANES,16U<<20,NULL) == -EINVAL);
    assert(vf_vin_buffer_bind(NULL,0,0,0,&result.buffer) == -EINVAL);
    assert(vf_vin_buffer_bind(&plan,0,plan.total_bytes,0,NULL) == -EINVAL);
    assert(vf_vin_program_idle(NULL,&h,&plan,0,plan.total_bytes,0,&result) == -EINVAL);
}
int main(void)
{
    layouts_and_extents(); idle_programming_and_faults();
    puts("VIN: bounded capacities, canonical DMA extents, idle-only address order and partial-write outcomes passed");
    return 0;
}
