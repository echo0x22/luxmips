/* Model PrepareForStore's permission to destroy every previous byte in the cache line. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned prepared;
static void prepare(void *p)
{
	memset((void *)((uintptr_t)p & ~(uintptr_t)31), 0, 32);
	prepared++;
}
#define STORE_LINE(p) prepare(p)
#include "../disp_common.c"

int gfx_plane = 1;
uint32_t *cv;
static rect dirty;
static uint8_t canvas_occ[(SW / 16) * (SH / 16)];
const uint8_t *gfx_tile_occ(void) { return canvas_occ; }
const rect *dirty_rects(void) { return &dirty; }
int dirty_count(void) { return 1; }

static uint32_t channel_ref(uint32_t c, uint32_t a)
{
	uint32_t k = ((255u << 16) + a / 2) / a;
	uint32_t value = (c * k + 0x8000) >> 16;
	return value > 255 ? 255 : value;
}

static uint32_t reference(uint32_t p)
{
	unsigned a = p >> 24;
	if (!a || a == 255) return a ? p : 0;
	return (a << 24) | (channel_ref(p >> 16 & 255, a) << 16) |
	       (channel_ref(p >> 8 & 255, a) << 8) | channel_ref(p & 255, a);
}

static void compare_spans(uint32_t *fb, uint32_t *expected)
{
	size_t lo, hi;
	present_rects(fb, &lo, &hi);
	for (int y = dirty.y0; y < dirty.y1; y++)
		for (int x = dirty.x0; x < dirty.x1; x++) {
			uint32_t p = cv[y * SW + x];
			expected[(SH - 1 - y) * SW + x] = gfx_plane ? reference(p) : p;
		}
	assert(!memcmp(fb, expected, (size_t)SW * SH * sizeof(*fb)));
	assert(lo == (size_t)(SH - dirty.y1) * SW * 4);
	assert(hi == (size_t)(SH - dirty.y0) * SW * 4);
}

static void reference_sequence(uint32_t *fb, uint32_t *expected)
{
	uint32_t seed = 17;
	memset(fb, 0, (size_t)SW * SH * 4);
	memset(expected, 0, (size_t)SW * SH * 4);
	memset(cv, 0, (size_t)SW * SH * 4);
	present_cleared();
	for (int i = 0; i < 40; i++) {
		int ox = (i / 10) % 2 ? SW - 72 : 0, oy = i >= 20 ? SH - 48 : 0;
		int mode = i % 5;
		gfx_plane = 1;
		dirty = (rect){ox + i % 15, oy + i % 7, ox + 72 - i % 13, oy + 48 - i % 9};
		memset(canvas_occ, 1, sizeof(canvas_occ));
		for (int y = dirty.y0; y < dirty.y1; y++)
			for (int x = dirty.x0; x < dirty.x1; x++) {
				seed = seed * 1664525u + 1013904223u;
				cv[y * SW + x] = mode == 0 ? seed : mode == 1 ? 0x40082030 :
					mode == 2 ? 0 : mode == 3 ? (x % 9 ? 0 : seed) : seed | 0xff000000u;
			}
		compare_spans(fb, expected);
	}
	dirty = (rect){0, 0, SW, SH};
	memset(cv, 0, (size_t)SW * SH * 4);
	memset(canvas_occ, 0, sizeof(canvas_occ));
	compare_spans(fb, expected);
	long before = fb_bytes;
	compare_spans(fb, expected);
	assert(fb_bytes == before);
	/* Boot overlay can populate a span behind the normal dirty tracker. */
	cv[19 * SW + 17] = 0x30201007;
	assert(disp_boot_prepare());
	size_t lo, hi;
	present_boot_overlay(fb, 128, 1, &lo, &hi);
	assert(fb[(SH - 20) * SW + 17] != 0);
	cv[19 * SW + 17] = 0;
	disp_boot_end();
	compare_spans(fb, expected);
	gfx_plane = 0;
	dirty = (rect){0, SH - 2, 37, SH};
	for (int i = 0; i < 37; i++) cv[(SH - 1) * SW + i] = seed += 2187;
	compare_spans(fb, expected);
	gfx_plane = 1;
}

int main(void)
{
	size_t count = SW * SH, lo, hi;
	uint32_t *base = NULL, mark = 0xff123456;
	assert(!posix_memalign((void **)&base, 64, count * 4 + 64));
	cv = malloc(count * 4);
	assert(cv);
	for (size_t i = 0; i < count; i++) cv[i] = mark;
	memset(canvas_occ, 1, sizeof(canvas_occ));
	disp_common_init();
	for (unsigned a = 0; a < 256; a++) for (unsigned c = 0; c < 256; c++) {
		uint32_t p = (a << 24) | (c << 16) | ((255-c) << 8) | ((97*c)&255);
		assert(unpremul(p) == reference(p));
	}
	for (int offset = 0; offset < 16; offset++) {
		uint32_t *fb = base + offset;
		memset(base, 0x73, count * 4 + 64);
		memset(occ, 0xff, sizeof(occ));
		prepared = 0;
		dirty = (rect){16, 0, 32, 1};
		present_rects(fb, &lo, &hi);
		uint32_t *row = fb + (SH - 1) * SW;
		for (int x = -1; x < SW; x++)
			assert(row[x] == (x >= 16 && x < 32 ? mark : 0x73737373u));
		assert(offset != 0 || prepared == 2);
	}
	uint32_t *expected = malloc(count * 4);
	assert(expected);
	for (int offset = 0; offset < 4; offset++) reference_sequence(base+offset, expected);
	free(expected);
	free(base);
	free(cv);
	puts("PASS reference RGBA for all channel/alpha pairs, sparse and overlapping dirty spans, framebuffer alignment, invalidation after boot");
	return 0;
}
