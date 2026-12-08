#include "vfresources.h"
#include <assert.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    char error[256];
    struct vf_font *loaded = vf_font_load(argv[1], error, sizeof(error));
    if (!loaded) { fprintf(stderr, "%s\n", error); return 1; }
    lv_font_t *font = vf_font_lvgl(loaded);
    lv_font_glyph_dsc_t dsc = {0};
    assert(!font->get_glyph_dsc(font, &dsc, 0x10ffff, 0));
    int present = font->get_glyph_dsc(font, &dsc, 'A', 0);
    if (present && dsc.box_w && dsc.box_h) assert(font->get_glyph_bitmap(font, 'A'));
    unsigned width = dsc.box_w, advance = dsc.adv_w;
    font->get_glyph_dsc(font, &dsc, 'A', 'A');
    printf("{\"height\":%d,\"A_present\":%d,\"A_width\":%u,\"A_advance\":%u,\"AA_advance\":%u}\n",
           font->line_height, present, width, advance, dsc.adv_w);
    vf_font_free(loaded);
    return 0;
}
