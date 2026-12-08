#include "vfport.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void)
{
    uint8_t bytes[80];
    uint32_t pixels[] = { 0xff112233, 0xff445566, 0xff778899, 0xffabcdef };
    memset(bytes, 0x55, sizeof(bytes));
    struct vf_surface s = { .data = bytes, .length = 80, .stride = 20,
        .width = 2, .height = 2, .xoffset = 1, .yoffset = 1,
        .red = 16, .green = 8, .blue = 0, .alpha = 24 };
    assert(vf_surface_validate(&s) == 0);
    assert(vf_surface_blit(&s, 0, 0, 2, 2, pixels) == 0);
    assert(bytes[24] == 0x33 && bytes[25] == 0x22 && bytes[26] == 0x11 && bytes[27] == 0xff);
    assert(bytes[44] == 0x99 && bytes[48] == 0xef);
    assert(bytes[23] == 0x55 && bytes[32] == 0x55 && bytes[52] == 0x55);
    s.flip_y = 1;
    s.flip_x = 1;
    assert(vf_surface_blit(&s, 0, 0, 2, 2, pixels) == 0);
    assert(bytes[24] == 0xef && bytes[48] == 0x33);
    s.flip_y = s.flip_x = 0;
    s.red = 0; s.blue = 16;
    assert(vf_surface_blit(&s, -1, -1, 2, 2, pixels) == 0);
    assert(bytes[24] == 0xab && bytes[25] == 0xcd && bytes[26] == 0xef);
    s.length = 51;
    assert(vf_surface_validate(&s) < 0);
    s.length = 80; s.stride = 8;
    assert(vf_surface_validate(&s) < 0);
    s.stride = 20; s.width = 0xffffffffU;
    assert(vf_surface_validate(&s) < 0);
    puts("surface: stride, offsets, channels, clipping, flips and bounds passed");
    return 0;
}
