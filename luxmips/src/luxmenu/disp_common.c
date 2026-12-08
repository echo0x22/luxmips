/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMenu display code shared by the projector and the host simulation: copying dirty
 * rectangles to the framebuffer, and writing the soft frame in the video plane's tile layout. */
#include <stdlib.h>
#include <string.h>
#include "lm.h"
#include "disp.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../luxcast/vplane.h"
#pragma GCC diagnostic pop

long fb_bytes, plane_bytes;
/* 1 KiB reciprocal table stays L1-resident (replacing a 64 KiB 2D LUT that thrashed the 32 KiB D-cache). */
static uint32_t recip[256];

void disp_common_init(void)
{
	recip[0] = 0;
	for (unsigned a = 1; a < 256; a++)
		recip[a] = ((255u << 16) + a / 2) / a;
}

/* premultiplied 0xAARRGGBB -> straight alpha, which is what the graphics layer blends with
 * (measured on the device: out = a*C + (1-a)*video, not premultiplied) */
static inline uint32_t unpremul(uint32_t p)
{
	unsigned a = p >> 24;
	if (!a || a == 255)
		return a ? p : 0;
	unsigned rcp = recip[a];
	unsigned r = (((p >> 16) & 255) * rcp + 0x8000u) >> 16;
	unsigned g = (((p >> 8) & 255) * rcp + 0x8000u) >> 16;
	unsigned b = ((p & 255) * rcp + 0x8000u) >> 16;
	if (r > 255) r = 255;
	if (g > 255) g = 255;
	if (b > 255) b = 255;
	return a << 24 | r << 16 | g << 8 | b;
}

/* Plane mode: most of the graphics layer is transparent (1.5-15 % covered on menu screens), so
 * unoccupied canvas tiles that are already transparent can be skipped entirely. */
#define TS 16
/* "pref 30" (PrepareForStore): claim a 32-byte cache line that will be written completely,
 * without reading it from DRAM first (the framebuffer mapping is cached) */
#ifndef STORE_LINE
#if defined(__mips__)
#define STORE_LINE(p) __asm__ __volatile__("pref 30, 0(%0)" : : "r"(p) : "memory")
#else
#define STORE_LINE(p) ((void)(p))
#endif
#endif
/* One bit per eight-pixel framebuffer span: two cache lines per tile row.
 * A partial clear leaves its bit set, since adjacent pixels may still be visible. */
#define NTILES ((SH / TS) * (SW / TS))
static uint16_t occ[NTILES][2];
static int occ_init;

static int span_empty(const uint32_t *s, int n)
{
	if (n == 8)
		return !(s[0] | s[1] | s[2] | s[3] | s[4] | s[5] | s[6] | s[7]);
	while (n--)
		if (*s++) return 0;
	return 1;
}

static inline void put_span(uint32_t *d, const uint32_t *s, int n, int empty)
{
	if (n == 8) {
		if (!((uintptr_t)d & 31)) STORE_LINE(d);
		/* Flat fills, including transparent rows, need at most one conversion. */
		if (empty || (s[1] == s[0] && s[2] == s[0] && s[3] == s[0] &&
		    s[4] == s[0] && s[5] == s[0] && s[6] == s[0] && s[7] == s[0])) {
			uint32_t v = empty ? 0 : unpremul(s[0]);
			for (int i = 0; i < 8; i++) d[i] = v;
			return;
		}
	}
	if (empty)
		memset(d, 0, (size_t)n * sizeof(*d));
	else
		for (int i = 0; i < n; i++) d[i] = unpremul(s[i]);
}

/* cv dirty rectangles -> fb (rows bottom-up: the panel is mounted upside down).
 * Row-major traversal within each tile row streams cv and fb sequentially without 80 KiB vertical thrash.
 * Returns the range of framebuffer bytes touched, for the cache flush. */
void present_rects_list(uint32_t *fb, const rect *D, int n, size_t *lo, size_t *hi)
{
	int i, y;
	_Static_assert(SW % TS == 0 && SH % TS == 0, "whole framebuffer tiles");

	*lo = (size_t)SW * SH * 4;
	*hi = 0;
	if (!occ_init) {
		memset(occ, 0xff, sizeof(occ));
		occ_init = 1;
	}
	for (i = 0; i < n; i++) {
		rect r = D[i];
		size_t a = (size_t)(SH - r.y1) * SW * 4, b = (size_t)(SH - r.y0) * SW * 4;

		if (!gfx_plane) {
			for (y = r.y0; y < r.y1; y++)
				memcpy(fb + (size_t)(SH - 1 - y) * SW + r.x0, cv + (size_t)y * SW + r.x0, (size_t)(r.x1 - r.x0) * 4);
			fb_bytes += (long)(r.x1 - r.x0) * (r.y1 - r.y0) * 4;
		} else {
			const uint8_t *cocc = gfx_tile_occ();
			int ty, tx, tx0 = r.x0 / TS, tx1 = (r.x1 + TS - 1) / TS;

			for (ty = r.y0 / TS; ty * TS < r.y1; ty++) {
				int y0 = ty * TS > r.y0 ? ty * TS : r.y0;
				int y1 = ty * TS + TS < r.y1 ? ty * TS + TS : r.y1;
				int tile_row = ty * (SW / TS);
				for (y = y0; y < y1; y++) {
					const uint32_t *srow = cv + (size_t)y * SW;
					uint32_t *drow = fb + (size_t)(SH - 1 - y) * SW;
					unsigned bit = 1u << (y & (TS - 1));
					for (tx = tx0; tx < tx1; tx++) {
						int tile = tile_row + tx;
						int has_c = cocc[tile];
						if (!has_c && !(occ[tile][0] | occ[tile][1]))
							continue;
						for (int half = 0; half < 2; half++) {
							int left = tx * TS + half * 8;
							int x0 = left > r.x0 ? left : r.x0;
							int x1 = left + 8 < r.x1 ? left + 8 : r.x1;
							int len = x1 - x0;
							uint16_t occupied = occ[tile][half];
							if (len <= 0 || (!has_c && !(occupied & bit)))
								continue;
							const uint32_t *s = srow + x0;
							int empty = !has_c || span_empty(s, len);
							if (!empty || (occupied & bit)) {
								put_span(drow + x0, s, len, empty);
								fb_bytes += len * 4;
								if (!empty) occ[tile][half] = (uint16_t)(occupied | bit);
								else if (len == 8) occ[tile][half] = (uint16_t)(occupied & ~bit);
							}
						}
					}
				}
			}
		}
		if (a < *lo) *lo = a;
		if (b > *hi) *hi = b;
	}
}

void present_rects(uint32_t *fb, size_t *lo, size_t *hi)
{
	present_rects_list(fb, dirty_rects(), dirty_count(), lo, hi);
}

/* Home is stationary during the boot dissolve. Convert each painted OSD pixel to the
 * framebuffer format once, then vary only its alpha as the video picture changes behind it. */
struct boot_pixel {
	uint32_t offset, color;
};
static struct boot_pixel *boot_pixels;
static size_t boot_count;
static int boot_alpha;
static uint8_t boot_tiles[NTILES];

int disp_boot_prepare(void)
{
	size_t n = 0;

	for (int i = 0; i < SW * SH; i++)
		n += (cv[i] >> 24) != 0;
	if (!n)
		return 0;
	boot_pixels = malloc(n * sizeof(*boot_pixels));
	if (!boot_pixels)
		return 0;
	boot_count = 0;
	for (int y = SH - 1; y >= 0; y--)
		for (int x = 0; x < SW; x++) {
			uint32_t c = cv[y * SW + x];

			if (!(c >> 24))
				continue;
			boot_pixels[boot_count++] = (struct boot_pixel){
				(uint32_t)((SH - 1 - y) * SW + x), unpremul(c)
			};
			boot_tiles[y / TS * (SW / TS) + x / TS] = 1;
		}
	boot_alpha = 0;
	return 1;
}

void disp_boot_end(void)
{
	free(boot_pixels);
	boot_pixels = NULL;
	boot_count = 0;
}

void present_boot_overlay(uint32_t *fb, int alpha, int force, size_t *lo, size_t *hi)
{
	*lo = *hi = 0;
	if (!boot_count || (alpha == boot_alpha && !force))
		return;
	boot_alpha = alpha;
	for (size_t i = 0; i < boot_count; i++) {
		uint32_t c = boot_pixels[i].color, a = ((c >> 24) * alpha + 128) >> 8;
		fb[boot_pixels[i].offset] = (c & 0xffffff) | a << 24;
	}
	for (size_t i = 0; i < NTILES; i++)
		if (boot_tiles[i]) occ[i][0] = occ[i][1] = 0xffff;
	*lo = boot_pixels[0].offset * sizeof(*fb);
	*hi = (boot_pixels[boot_count - 1].offset + 1) * sizeof(*fb);
	fb_bytes += (long)boot_count * sizeof(*fb);
}

/* the framebuffer was just cleared to transparent black */
void present_cleared(void) { memset(occ, 0, sizeof(occ)); occ_init = 1; }

/* Plane writers, one picture row at a time (rows top-first as in the soft frame; stored
 * bottom-up: the panel is upside down). The plane memory is uncached (above high_memory, via
 * /dev/mem): every store is a bus write, so callers write only the macroblocks [mb0, mb1) of
 * a row that changed (soft.c keeps track per buffer). src = the row's bytes from mb0 on. */
void plane_put_y(uint8_t *yp, int r, int mb0, int mb1, const uint8_t *src)
{
	unsigned wmb = vp_wmb(PW), py = PH - 1 - (unsigned)r;
	uint32_t *d = (uint32_t *)(yp + ((size_t)wmb * (py >> 5) + (unsigned)mb0) * 512 + vp_swz(py & 31) * 16);
	const uint32_t *s = (const uint32_t *)src;
	int mb;

	for (mb = mb0; mb < mb1; mb++, d += 128, s += 4) {
		d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = s[3];
	}
	plane_bytes += (long)(mb1 - mb0) * 16;
}

/* One chroma macroblock row: Cb words p0 p1, Cr words q0 q1 -> u0 v0 u1 v1 ... (16 bytes). With
 * the DSP ASE preceu.ph.qbr/qbl widen two bytes each: half the instructions of the shifts. */
#if defined(__mips_dsp)
typedef short v2i16 __attribute__((vector_size(4)));
static inline uint32_t ph_word(v2i16 v) { uint32_t r; memcpy(&r, &v, 4); return r; }
static inline uint32_t il_lo(uint32_t p, uint32_t q)
{
	return ph_word(__builtin_mips_preceu_ph_qbr(vq(p))) | ph_word(__builtin_mips_preceu_ph_qbr(vq(q))) << 8;
}
static inline uint32_t il_hi(uint32_t p, uint32_t q)
{
	return ph_word(__builtin_mips_preceu_ph_qbl(vq(p))) | ph_word(__builtin_mips_preceu_ph_qbl(vq(q))) << 8;
}
#else
static inline uint32_t il_lo(uint32_t p, uint32_t q)
{
	return (p & 0xff) | ((q & 0xff) << 8) | ((p & 0xff00) << 8) | ((q & 0xff00) << 16);
}
static inline uint32_t il_hi(uint32_t p, uint32_t q)
{
	return ((p >> 16) & 0xff) | ((q >> 8) & 0xff00) | ((p >> 8) & 0xff0000) | (q & 0xff000000);
}
#endif
static inline void il16(uint32_t *d, uint32_t p0, uint32_t p1, uint32_t q0, uint32_t q1)
{
	d[0] = il_lo(p0, q0); d[1] = il_hi(p0, q0);
	d[2] = il_lo(p1, q1); d[3] = il_hi(p1, q1);
}

/* chroma row r of 180: u, v = the row's Cb and Cr bytes from mb0 * 8 on (8 each per macroblock) */
void plane_put_c(uint8_t *cp, int r, int mb0, int mb1, const uint8_t *u, const uint8_t *v)
{
	unsigned wmb = vp_wmb(PW), py = PH / 2 - 1 - (unsigned)r;
	uint32_t *d = (uint32_t *)(cp + ((size_t)wmb * (py >> 5) + (unsigned)mb0) * 512 + vp_swz(py & 31) * 16);
	const uint32_t *a = (const uint32_t *)u, *b = (const uint32_t *)v;
	int mb;

	for (mb = mb0; mb < mb1; mb++, d += 128, a += 2, b += 2)
		il16(d, a[0], a[1], b[0], b[1]);
	plane_bytes += (long)(mb1 - mb0) * 16;
}

/* the drift at rest: plane_put_y/c with the light added on the way (disp.h) */
void plane_put_y_drift(uint8_t *yp, int r, int mb0, int mb1, const uint8_t *src, const uint32_t *f, uint32_t dw)
{
	unsigned wmb = vp_wmb(PW), py = PH - 1 - (unsigned)r;
	uint32_t *d = (uint32_t *)(yp + ((size_t)wmb * (py >> 5) + (unsigned)mb0) * 512 + vp_swz(py & 31) * 16);
	const uint32_t *s = (const uint32_t *)src + mb0 * 4;
	int mb;

	for (f += mb0 * 4, mb = mb0; mb < mb1; mb++, d += 128, s += 4, f += 4) {
		d[0] = add_field(s[0], f[0], dw); d[1] = add_field(s[1], f[1], dw);
		d[2] = add_field(s[2], f[2], dw); d[3] = add_field(s[3], f[3], dw);
	}
	plane_bytes += (long)(mb1 - mb0) * 16;
}

void plane_put_c_drift(uint8_t *cp, int r, int mb0, int mb1, const uint8_t *u, const uint8_t *v,
		       const uint32_t *const f[4], uint32_t dw)
{
	unsigned wmb = vp_wmb(PW), py = PH / 2 - 1 - (unsigned)r;
	uint32_t *d = (uint32_t *)(cp + ((size_t)wmb * (py >> 5) + (unsigned)mb0) * 512 + vp_swz(py & 31) * 16);
	const uint32_t *a = (const uint32_t *)u + mb0 * 2, *b = (const uint32_t *)v + mb0 * 2;
	const uint32_t *up = f[0] + mb0 * 2, *un = f[1] + mb0 * 2, *vp = f[2] + mb0 * 2, *vn = f[3] + mb0 * 2;
	int mb;

	for (mb = mb0; mb < mb1; mb++, d += 128, a += 2, b += 2, up += 2, un += 2, vp += 2, vn += 2)
		il16(d, sub_field(add_field(a[0], up[0], dw), un[0], dw), sub_field(add_field(a[1], up[1], dw), un[1], dw),
		     sub_field(add_field(b[0], vp[0], dw), vn[0], dw), sub_field(add_field(b[1], vp[1], dw), vn[1], dw));
	plane_bytes += (long)(mb1 - mb0) * 16;
}

/* inverse of the writers (simulation: what the engine would fetch) */
void plane_untile(const uint8_t *yp, const uint8_t *cp, uint8_t *y, uint8_t *u, uint8_t *v)
{
	unsigned wmb = vp_wmb(PW), r, x;

	for (r = 0; r < PH; r++) {
		unsigned py = PH - 1 - r;

		for (x = 0; x < PW; x++)
			y[r * PW + x] = yp[(wmb * (py >> 5) + (x >> 4)) * 512 + vp_swz(py & 31) * 16 + (x & 15)];
	}
	for (r = 0; r < PH / 2; r++) {
		unsigned py = PH / 2 - 1 - r;

		for (x = 0; x < PW / 2; x++) {
			unsigned bx = 2 * x;
			const uint8_t *p = cp + (wmb * (py >> 5) + (bx >> 4)) * 512 + vp_swz(py & 31) * 16 + (bx & 15);

			u[r * (PW / 2) + x] = p[0];
			v[r * (PW / 2) + x] = p[1];
		}
	}
}

long disp_bytes(void) { return fb_bytes; }
long disp_plane_bytes(void) { return plane_bytes; }
