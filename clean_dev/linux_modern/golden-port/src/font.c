#define _POSIX_C_SOURCE 200809L
#include "vfresources.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Portable records preserve the golden bitmaps without depending on its MIPS
 * pointer layout. All offsets are validated before any LVGL callback runs. */
struct vf_font {
    lv_font_t font;
    uint8_t *data;
    const uint8_t *glyphs, *mapping, *kerning, *bitmap;
    uint32_t glyph_count, map_count, kern_count;
    uint16_t kern_scale;
    uint8_t bpp;
};

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (uint16_t)p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return le16(p) | (uint32_t)le16(p + 2) << 16; }

static uint32_t crc32(const uint8_t *data, size_t size)
{
    uint32_t table[256];
    for (unsigned i = 0; i < 256; i++) {
        uint32_t value = i;
        for (unsigned bit = 0; bit < 8; bit++) value = (value >> 1) ^ (0xedb88320u & (0u - (value & 1)));
        table[i] = value;
    }
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < size; i++) crc = table[(crc ^ data[i]) & 255] ^ (crc >> 8);
    return ~crc;
}

static uint32_t glyph_id(const struct vf_font *loaded, uint32_t codepoint)
{
    uint32_t low = 0, high = loaded->map_count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        const uint8_t *entry = loaded->mapping + (size_t)middle * 8;
        uint32_t value = le32(entry);
        if (value < codepoint) low = middle + 1;
        else if (value > codepoint) high = middle;
        else return le32(entry + 4);
    }
    return 0;
}

static int kerning(const struct vf_font *loaded, uint32_t left, uint32_t right)
{
    uint32_t wanted = (left << 16) | right;
    uint32_t low = 0, high = loaded->kern_count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        const uint8_t *entry = loaded->kerning + (size_t)middle * 8;
        uint32_t key = (uint32_t)le16(entry) << 16 | le16(entry + 2);
        if (key < wanted) low = middle + 1;
        else if (key > wanted) high = middle;
        else return (int8_t)entry[4];
    }
    return 0;
}

static bool get_descriptor(const lv_font_t *font, lv_font_glyph_dsc_t *dsc, uint32_t letter, uint32_t next)
{
    const struct vf_font *loaded = font->dsc;
    int tab = letter == '\t';
    if (tab) letter = ' ';
    uint32_t id = glyph_id(loaded, letter);
    if (!id) return false;
    const uint8_t *glyph = loaded->glyphs + (size_t)id * 12;
    int advance = le16(glyph + 4);
    uint32_t next_id = glyph_id(loaded, next == '\t' ? ' ' : next);
    if (next_id && loaded->kern_count) {
        int adjusted = kerning(loaded, id, next_id) * (int)loaded->kern_scale;
        /* Match the original arithmetic right shift for negative kerning. */
        advance += adjusted >= 0 ? adjusted / 16 : -((-adjusted + 15) / 16);
    }
    if (advance < 0) advance = 0;
    advance = (advance + 8) / 16;
    if (tab) advance *= 2;
    if (advance > UINT16_MAX) advance = UINT16_MAX;
    memset(dsc, 0, sizeof(*dsc));
    dsc->resolved_font = font;
    dsc->adv_w = (uint16_t)advance;
    dsc->box_w = glyph[6]; dsc->box_h = glyph[7];
    dsc->ofs_x = (int8_t)glyph[8]; dsc->ofs_y = (int8_t)glyph[9];
    dsc->bpp = loaded->bpp;
    return true;
}

static const uint8_t *get_bitmap(const lv_font_t *font, uint32_t letter)
{
    const struct vf_font *loaded = font->dsc;
    uint32_t id = glyph_id(loaded, letter == '\t' ? ' ' : letter);
    return id ? loaded->bitmap + le32(loaded->glyphs + (size_t)id * 12) : NULL;
}

static int validate(struct vf_font *loaded, size_t size)
{
    const uint8_t *data = loaded->data;
    if (size < 64 || memcmp(data, "VFFONT1\0", 8) || le32(data + 8) != size) return -1;
    uint32_t glyphs = le32(data + 12), maps = le32(data + 16), bitmap_size = le32(data + 20);
    uint32_t pairs = le32(data + 24);
    uint64_t map_offset = 64 + (uint64_t)glyphs * 12;
    uint64_t kern_offset = map_offset + (uint64_t)maps * 8;
    uint64_t bitmap_offset = kern_offset + (uint64_t)pairs * 8;
    if (!glyphs || glyphs > 65536 || maps > 0x110000 || !maps || !bitmap_size ||
        le32(data + 28) != 64 || le32(data + 32) != map_offset || le32(data + 36) != kern_offset ||
        le32(data + 40) != bitmap_offset || bitmap_offset + bitmap_size != size ||
        le16(data + 44) == 0 || le16(data + 44) > 256 || data[49] > LV_FONT_SUBPX_BOTH ||
        (data[48] != 1 && data[48] != 2 && data[48] != 4 && data[48] != 8) ||
        le16(data + 62) || le32(data + 56) != crc32(data + 64, size - 64)) return -1;
    int baseline = (int16_t)le16(data + 46);
    if (baseline < -256 || baseline > 256) return -1;
    loaded->glyph_count = glyphs; loaded->map_count = maps; loaded->kern_count = pairs;
    loaded->glyphs = data + 64; loaded->mapping = data + map_offset;
    loaded->kerning = data + kern_offset; loaded->bitmap = data + bitmap_offset;
    loaded->bpp = data[48]; loaded->kern_scale = le16(data + 60);
    for (uint32_t i = 0; i < glyphs; i++) {
        const uint8_t *glyph = loaded->glyphs + (size_t)i * 12;
        uint32_t bytes = ((uint32_t)glyph[6] * glyph[7] * loaded->bpp + 7) / 8;
        if ((uint64_t)le32(glyph) + bytes > bitmap_size || le16(glyph + 10)) return -1;
    }
    uint32_t previous = 0;
    for (uint32_t i = 0; i < maps; i++) {
        const uint8_t *entry = loaded->mapping + (size_t)i * 8;
        uint32_t codepoint = le32(entry);
        if (codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff) ||
            (i && codepoint <= previous) || le32(entry + 4) >= glyphs) return -1;
        previous = codepoint;
    }
    previous = 0;
    for (uint32_t i = 0; i < pairs; i++) {
        const uint8_t *entry = loaded->kerning + (size_t)i * 8;
        uint32_t key = (uint32_t)le16(entry) << 16 | le16(entry + 2);
        if (le16(entry) >= glyphs || le16(entry + 2) >= glyphs || (i && key <= previous) ||
            entry[5] || entry[6] || entry[7]) return -1;
        previous = key;
    }
    loaded->font.get_glyph_dsc = get_descriptor;
    loaded->font.get_glyph_bitmap = get_bitmap;
    loaded->font.line_height = (lv_coord_t)le16(data + 44);
    loaded->font.base_line = (lv_coord_t)baseline;
    loaded->font.subpx = data[49];
    loaded->font.underline_position = (int8_t)data[50];
    loaded->font.underline_thickness = (int8_t)data[51];
    loaded->font.dsc = loaded;
    return 0;
}

struct vf_font *vf_font_load(const char *path, char *error, size_t size)
{
    struct vf_font *loaded = NULL;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) { snprintf(error, size, "Cannot open font: %s", strerror(errno)); return NULL; }
    struct stat status;
    if (fstat(fd, &status) || !S_ISREG(status.st_mode) || status.st_size < 64 || status.st_size > 8 * 1024 * 1024) {
        snprintf(error, size, "Font must be a regular file between 64 bytes and 8 MiB"); goto failure;
    }
    loaded = calloc(1, sizeof(*loaded));
    if (!loaded || !(loaded->data = malloc((size_t)status.st_size))) {
        snprintf(error, size, "Cannot allocate font buffer"); goto failure;
    }
    size_t received = 0;
    while (received < (size_t)status.st_size) {
        ssize_t count = read(fd, loaded->data + received, (size_t)status.st_size - received);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { snprintf(error, size, "Cannot read complete font"); goto failure; }
        received += (size_t)count;
    }
    if (validate(loaded, received)) { snprintf(error, size, "Invalid font structure, bounds or checksum"); goto failure; }
    close(fd);
    return loaded;
failure:
    close(fd);
    vf_font_free(loaded);
    return NULL;
}

lv_font_t *vf_font_lvgl(struct vf_font *loaded) { return loaded ? &loaded->font : NULL; }
void vf_font_free(struct vf_font *loaded)
{
    if (loaded) { free(loaded->data); free(loaded); }
}
