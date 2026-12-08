#include "vftile.h"
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned char expected(unsigned x, unsigned y)
{
    return (unsigned char)(x * 37U + y * 71U + (x >> 4) * 19U + (y >> 4) * 29U);
}
static unsigned char *fixture(const struct vf_tile_plan *plan)
{
    unsigned char *bytes = malloc(plan->plane_bytes); assert(bytes);
    unsigned w = plan->kind == VF_TILE_32X16 ? 32 : 16;
    unsigned h = plan->kind == VF_TILE_32X16 ? 16 : 32;
    unsigned offset = 0;
    const unsigned rows[] = {0,2,1,3};
    /* Fill in physical tile order; the renderer is tested in logical row order. */
    for (unsigned by = 0; by < plan->padded_height; by += h)
        for (unsigned bx = 0; bx < plan->padded_width; bx += w)
            for (unsigned row = 0; row < h; ++row)
                for (unsigned col = 0; col < w; ++col)
                    bytes[offset++] = expected(bx+col,by+(plan->kind == VF_TILE_32X16 ? row : (row/4)*4+rows[row%4]));
    assert(offset == plan->plane_bytes);
    return bytes;
}
static void rows_and_edges(void)
{
    const unsigned widths[] = {1,15,16,17,31,32,33,63,64,65,1919,1920};
    const unsigned heights[] = {1,15,16,17,31,32,33,1079,1080};
    for (unsigned kind = 0; kind < 2; ++kind)
        for (unsigned wi = 0; wi < sizeof(widths)/sizeof(*widths); ++wi)
            for (unsigned hi = 0; hi < sizeof(heights)/sizeof(*heights); ++hi) {
                struct vf_tile_plan plan;
                assert(!vf_tile_plan_make((enum vf_tile_kind)kind,widths[wi],heights[hi],&plan));
                assert(!vf_tile_plan_validate(&plan));
                unsigned char *source = fixture(&plan), row[1920];
                for (unsigned y = 0; y < plan.height; ++y) {
                    assert(!vf_tile_read_line(&plan,source,plan.plane_bytes,0,y,plan.width,row,sizeof(row)));
                    for (unsigned x = 0; x < plan.width; ++x) {
                        assert(row[x] == expected(x,y));
                        uint32_t offset = vf_tile_sample_offset(&plan,x,y);
                        assert(offset < plan.plane_bytes && source[offset] == row[x]);
                    }
                }
                for (unsigned x = 0; x < plan.width; ++x) {
                    unsigned count = plan.width-x > 35 ? 35 : plan.width-x;
                    memset(row,0xa7,sizeof(row));
                    assert(!vf_tile_read_line(&plan,source,plan.plane_bytes,x,plan.height-1,count,row,sizeof(row)));
                    for (unsigned i = 0; i < count; ++i) assert(row[i] == expected(x+i,plan.height-1));
                    if (count < sizeof(row)) assert(row[count] == 0xa7);
                }
                free(source);
            }
}
static void malformed_is_transactional(void)
{
    struct vf_tile_plan plan;
    assert(!vf_tile_plan_make(VF_TILE_32X16,64,33,&plan));
    const struct vf_tile_plan before = plan;
    assert(vf_tile_plan_make((enum vf_tile_kind)2,64,33,&plan) == -EINVAL);
    assert(vf_tile_plan_make(VF_TILE_32X16,0,33,&plan) == -EINVAL);
    assert(vf_tile_plan_make(VF_TILE_32X16,UINT32_MAX,33,&plan) == -EINVAL);
    assert(vf_tile_plan_make(VF_TILE_32X16,64,1081,&plan) == -EINVAL);
    assert(!memcmp(&plan,&before,sizeof(plan)));
    unsigned char *source = fixture(&plan), output[65];
    memset(output,0x93,sizeof(output));
    assert(vf_tile_read_line(&plan,source,plan.plane_bytes-1,0,0,64,output,64) == -EMSGSIZE);
    assert(vf_tile_read_line(&plan,source,plan.plane_bytes,0,0,64,output,63) == -ENOSPC);
    assert(vf_tile_read_line(&plan,source,plan.plane_bytes,0,33,1,output,64) == -EINVAL);
    assert(vf_tile_read_line(&plan,source,plan.plane_bytes,64,0,1,output,64) == -EINVAL);
    assert(vf_tile_read_line(&plan,source,plan.plane_bytes,0,0,UINT32_MAX,output,64) == -EINVAL);
    assert(vf_tile_read_line(&plan,source,plan.plane_bytes,0,0,1,source+512,64) == -EINVAL);
    assert(vf_tile_read_line(&plan,source,SIZE_MAX,0,0,1,output,64) == -EINVAL);
    assert(vf_tile_read_line(NULL,source,plan.plane_bytes,0,0,1,output,64) == -EINVAL);
    assert(vf_tile_read_line(&plan,NULL,plan.plane_bytes,0,0,1,output,64) == -EINVAL);
    ++plan.columns;
    assert(vf_tile_read_line(&plan,source,plan.plane_bytes,0,0,1,output,64) == -EINVAL);
    for (unsigned i = 0; i < sizeof(output); ++i) assert(output[i] == 0x93);
    plan = before;
    assert(!vf_tile_read_line(&plan,source,plan.plane_bytes,64,32,0,output,64));
    free(source);
}
int main(void)
{
    rows_and_edges(); malformed_is_transactional();
    puts("tile: both golden layouts, full rows/subspans, swizzled edges and transactional extent checks passed");
    return 0;
}
