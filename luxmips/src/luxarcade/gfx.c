/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxarcade drawing: luxchess/gfx.c (primitives, text, key chips) without the chess pieces and glyph
 * packs (the games speak English and Russian, both in the linked atlases), plus tiles and colours. */
/* luxchess drawing primitives and text (gfx.h). */
#include "gfx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint32_t *buf, bg_row[SH];
static int cx0, cy0, cx1 = SW, cy1 = SH;

/* sin(k * pi / 128) in Q14, k = 0..64 */
static const int16_t SINQ[65] = { 0, 402, 804, 1205, 1606, 2006, 2404, 2801, 3196, 3590, 3981, 4370, 4756, 5139, 5520, 5897, 6270, 6639, 7005, 7366, 7723, 8076, 8423, 8765, 9102, 9434, 9760, 10080, 10394, 10702, 11003, 11297, 11585, 11866, 12140, 12406, 12665, 12916, 13160, 13395, 13623, 13842, 14053, 14256, 14449, 14635, 14811, 14978, 15137, 15286, 15426, 15557, 15679, 15791, 15893, 15986, 16069, 16143, 16207, 16261, 16305, 16340, 16364, 16379, 16384 };

int sin_k(int k) /* k = 0..128 (0..pi) */
{
	return k <= 64 ? SINQ[k] : SINQ[128 - k];
}

int cos_k(int k)
{
	return k <= 64 ? SINQ[64 - k] : -SINQ[k - 64];
}

void set_clip(int x, int y, int w, int h)
{
	cx0 = x < 0 ? 0 : x;
	cy0 = y < 0 ? 0 : y;
	cx1 = x + w > SW ? SW : x + w;
	cy1 = y + h > SH ? SH : y + h;
}

void no_clip(void)
{
	cx0 = cy0 = 0;
	cx1 = SW;
	cy1 = SH;
}

static inline unsigned div255(unsigned x)
{
	return (x + 1 + (x >> 8)) >> 8;
}

/* d + (c - d) * a / 255, red and blue in one multiply, green in another (no divisions) */
static inline uint32_t mix(uint32_t d, uint32_t c, unsigned a)
{
	unsigned a8 = a + (a >> 7), ia = 256 - a8;
	uint32_t rb = ((c & 0xff00ffu) * a8 + (d & 0xff00ffu) * ia) >> 8;
	uint32_t g = ((c & 0x00ff00u) * a8 + (d & 0x00ff00u) * ia) >> 8;
	return 0xff000000u | (rb & 0xff00ffu) | (g & 0x00ff00u);
}

#if defined(__mips_dspr2)
typedef signed char v4i8 __attribute__((vector_size(4)));
typedef short v2i16 __attribute__((vector_size(4)));
#endif

/* mix() over a span with one colour and alpha (luxchess/gfx.c). With the DSP ASE: each byte of d
 * times 256 - a8 in two paired-halfword multiplies, plus c * a8 (made once), the high byte of each
 * sum: the same numbers (no sum exceeds 255 * 256) */
static void mix_span(uint32_t *d, int n, uint32_t c, unsigned a)
{
	unsigned a8 = a + (a >> 7), ia = 256 - a8;
#if defined(__mips_dspr2)
	v2i16 w = __builtin_mips_repl_ph((int)ia), ca = __builtin_mips_repl_ph((int)a8);
	v2i16 chi = __builtin_mips_muleu_s_ph_qbl((v4i8)c, ca), clo = __builtin_mips_muleu_s_ph_qbr((v4i8)c, ca);
	for (int i = 0; i < n; i++) {
		v4i8 p = (v4i8)d[i];
		d[i] = 0xff000000u | (uint32_t)__builtin_mips_precrq_qb_ph(__builtin_mips_addu_ph(__builtin_mips_muleu_s_ph_qbl(p, w), chi),
									     __builtin_mips_addu_ph(__builtin_mips_muleu_s_ph_qbr(p, w), clo));
	}
#else
	uint32_t crb = (c & 0xff00ffu) * a8, cg = (c & 0x00ff00u) * a8;
	for (int i = 0; i < n; i++)
		d[i] = 0xff000000u | (((crb + (d[i] & 0xff00ffu) * ia) >> 8) & 0xff00ffu) | (((cg + (d[i] & 0x00ff00u) * ia) >> 8) & 0x00ff00u);
#endif
}

/* Spans of whole cache lines. The D-cache allocates on write, so a plain store into a line that is
 * not cached reads that line from DRAM first; pref 30 (PrepareForStore) claims a 32-byte line
 * without reading it, right before all of it is written. Partial lines at the ends of a span are
 * written normally, so any alignment is safe. */
static void fill_px(uint32_t *d, uint32_t c, int n)
{
	uint32_t *end = d + n;
#if defined(__mips__)
	while (d < end && ((uintptr_t)d & 31))
		*d++ = c;
	for (; d + 8 <= end; d += 8) {
		__asm__ volatile("pref 30, 0(%0)" : : "r"(d) : "memory");
		d[0] = c, d[1] = c, d[2] = c, d[3] = c;
		d[4] = c, d[5] = c, d[6] = c, d[7] = c;
	}
#endif
	while (d < end)
		*d++ = c;
}

void fill(int x, int y, int w, int h, uint32_t c)
{
	int x0 = x > cx0 ? x : cx0, x1 = x + w < cx1 ? x + w : cx1;
	int y0 = y > cy0 ? y : cy0, y1 = y + h < cy1 ? y + h : cy1;
	for (int yy = y0; yy < y1 && x0 < x1; yy++)
		fill_px(buf + yy * SW + x0, c, x1 - x0);
}

/* (darkening, c black, is the same mix: c * a8 = 0) */
void blend(int x, int y, int w, int h, uint32_t c, unsigned a)
{
	int x0 = x > cx0 ? x : cx0, x1 = x + w < cx1 ? x + w : cx1;
	int y0 = y > cy0 ? y : cy0, y1 = y + h < cy1 ? y + h : cy1;
	for (int yy = y0; yy < y1 && x0 < x1; yy++)
		mix_span(buf + yy * SW + x0, x1 - x0, c, a);
}

void clip_save(int *s)
{
	s[0] = cx0, s[1] = cy0, s[2] = cx1, s[3] = cy1;
}

void clip_restore(const int *s)
{
	cx0 = s[0], cy0 = s[1], cx1 = s[2], cy1 = s[3];
}

void clip_and(int x, int y, int w, int h)
{
	if (x > cx0)
		cx0 = x;
	if (y > cy0)
		cy0 = y;
	if (x + w < cx1)
		cx1 = x + w;
	if (y + h < cy1)
		cy1 = y + h;
}

void background(void)
{
	for (int yy = cy0; yy < cy1 && cx0 < cx1; yy++)
		fill_px(buf + yy * SW + cx0, bg_row[yy], cx1 - cx0);
}

/* coverage of the pixel at (dx, dy) from a corner's centre (dx, dy in -r .. r - 1), 4x4 samples */
static unsigned corner_cov(int dx, int dy, int r)
{
	int n = 0, rr = r * 8 * r * 8;
	for (int sy = 0; sy < 4; sy++)
		for (int sx = 0; sx < 4; sx++) {
			int fx = dx * 8 + sx * 2 + 1, fy = dy * 8 + sy * 2 + 1;
			n += fx * fx + fy * fy <= rr;
		}
	return (unsigned)(n * 255 / 16);
}

/* coverage (0..255) of pixel (px, py) by a rounded rectangle; 4x4 samples at the corners. The four
 * corners are mirror images (the samples sit symmetrically in a pixel), so the coverage of one
 * corner square per radius is made once and looked up (luxchess/gfx.c; r < 64) */
static uint8_t *cov_tabs[64];

static const uint8_t *cov_tab_make(int r)
{
	if (r <= 0 || r >= 64)
		return NULL;
	if ((cov_tabs[r] = malloc((size_t)(r * r))))
		for (int j = 0; j < r; j++)
			for (int i = 0; i < r; i++)
				cov_tabs[r][j * r + i] = (uint8_t)corner_cov(i, j, r);
	return cov_tabs[r];
}

/* the coverage table of one corner square for radius r (row j, column i: j * r + i), NULL: none */
static inline const uint8_t *cov_tab(int r)
{
	return r > 0 && r < 64 && cov_tabs[r] ? cov_tabs[r] : cov_tab_make(r);
}

static inline unsigned rr_cov(int px, int py, int x, int y, int w, int h, int r)
{
	int ccx, ccy;
	if (w <= 0 || h <= 0 || px < x || py < y || px >= x + w || py >= y + h)
		return 0;
	if (r <= 0)
		return 255;
	if (px < x + r)
		ccx = x + r;
	else if (px >= x + w - r)
		ccx = x + w - r;
	else
		return 255;
	if (py < y + r)
		ccy = y + r;
	else if (py >= y + h - r)
		ccy = y + h - r;
	else
		return 255;
	int dx = px - ccx, dy = py - ccy; /* -r .. r - 1 */
	const uint8_t *tab = cov_tab(r);
	if (tab)
		return tab[(dy < 0 ? -1 - dy : dy) * r + (dx < 0 ? -1 - dx : dx)];
	return corner_cov(dx, dy, r);
}

/* [xa, xb) of row yy of a rounded rectangle: in a corner square pixel by pixel, else covered whole */
static void rr_span(int xa, int xb, int yy, int corner, int x, int y, int w, int h, int r, uint32_t c, unsigned a, unsigned full)
{
	uint32_t *row = buf + yy * SW;
	if (xa >= xb)
		return;
	if (!corner) {
		if (full >= 255)
			fill_px(row + xa, c, xb - xa);
		else if (full)
			mix_span(row + xa, xb - xa, c, full);
		return;
	}
	const uint8_t *tab = cov_tab(r);
	if (tab) { /* rr_cov() of a corner square, by table: this row of it, the columns mirrored on the left */
		const uint8_t *t = tab + (yy < y + r ? y + r - 1 - yy : yy - (y + h - r)) * r;
		for (int xx = xa; xx < xb; xx++) {
			unsigned aa = div255(a * t[xx < x + r ? x + r - 1 - xx : xx - (x + w - r)] + 127);
			if (aa)
				row[xx] = aa >= 255 ? c : mix(row[xx], c, aa);
		}
		return;
	}
	for (int xx = xa; xx < xb; xx++) {
		unsigned aa = div255(a * rr_cov(xx, yy, x, y, w, h, r) + 127);
		if (aa)
			row[xx] = aa >= 255 ? c : mix(row[xx], c, aa);
	}
}

/* only the pixels in the corner squares are sampled; between them every pixel is covered. Pixels in
 * [kx0, kx1) x [ky0, ky1) are left alone (round_rect_under: something opaque covers them next). */
static void rr_draw(int x, int y, int w, int h, int r, uint32_t c, unsigned a, int kx0, int ky0, int kx1, int ky1)
{
	int x0 = x > cx0 ? x : cx0, x1 = x + w < cx1 ? x + w : cx1;
	int y0 = y > cy0 ? y : cy0, y1 = y + h < cy1 ? y + h : cy1;
	unsigned full = div255(a * 255 + 127);
	for (int yy = y0; yy < y1 && x0 < x1; yy++) {
		int corner_row = yy < y + r || yy >= y + h - r;
		int lz = x0, rz = x1; /* [x0, lz) and [rz, x1): in a corner square */
		if (corner_row) {
			lz = x + r < x0 ? x0 : x + r > x1 ? x1 : x + r;
			rz = x + w - r < lz ? lz : x + w - r > x1 ? x1 : x + w - r;
		}
		int k0 = x1, k1 = x1; /* [k0, k1): kept */
		if (yy >= ky0 && yy < ky1 && kx0 < kx1) {
			k0 = kx0 < x0 ? x0 : kx0 > x1 ? x1 : kx0;
			k1 = kx1 < k0 ? k0 : kx1 > x1 ? x1 : kx1;
		}
		const int seg[3][2] = { { x0, lz }, { lz, rz }, { rz, x1 } };
		for (int i = 0; i < 3; i++) {
			int sa = seg[i][0], sb = seg[i][1];
			rr_span(sa, sb < k0 ? sb : k0, yy, i != 1, x, y, w, h, r, c, a, full);
			rr_span(sa > k1 ? sa : k1, sb, yy, i != 1, x, y, w, h, r, c, a, full);
		}
	}
}

void round_rect(int x, int y, int w, int h, int r, uint32_t c, unsigned a)
{
	rr_draw(x, y, w, h, r, c, a, 0, 0, 0, 0);
}

/* round_rect() without the pixels an opaque rounded rectangle (ix, iy, iw, ih, ir) drawn next covers
 * whole (its cross between the corner squares): a shadow under a card */
void round_rect_under(int x, int y, int w, int h, int r, uint32_t c, unsigned a, int ix, int iy, int iw, int ih, int ir)
{
	int s[4];
	clip_save(s);
	if (ir < 0)
		ir = 0;
	clip_and(0, 0, SW, iy + ir); /* above the cross's middle band: only its upright bar is covered */
	rr_draw(x, y, w, h, r, c, a, ix + ir, iy, ix + iw - ir, iy + ih);
	clip_restore(s);
	clip_and(0, iy + ir, SW, ih - 2 * ir > 0 ? ih - 2 * ir : 0);
	rr_draw(x, y, w, h, r, c, a, ix, iy + ir, ix + iw, iy + ih - ir);
	clip_restore(s);
	clip_and(0, iy + ih - ir > iy + ir ? iy + ih - ir : iy + ir, SW, SH);
	rr_draw(x, y, w, h, r, c, a, ix + ir, iy, ix + iw - ir, iy + ih);
	clip_restore(s);
}

/* a rounded rectangle outside an inner rectangle that something opaque covers next (shadows) */
void round_rect_ring(int x, int y, int w, int h, int r, uint32_t c, unsigned a, int ix, int iy, int iw, int ih)
{
	int s[4];
	const int st[4][4] = { { x, y, w, iy - y }, { x, iy + ih, w, y + h - (iy + ih) }, { x, iy, ix - x, ih },
			       { ix + iw, iy, x + w - (ix + iw), ih } };
	clip_save(s);
	for (int i = 0; i < 4; i++) {
		if (st[i][2] <= 0 || st[i][3] <= 0)
			continue;
		clip_restore(s);
		clip_and(st[i][0], st[i][1], st[i][2], st[i][3]);
		round_rect(x, y, w, h, r, c, a);
	}
	clip_restore(s);
}

/* a translucent box drawn straight on the background gradient: one colour per row, filled between
 * the corner squares */
void bg_box(int x, int y, int w, int h, int r, uint32_t c, unsigned a)
{
	int x0 = x > cx0 ? x : cx0, x1 = x + w < cx1 ? x + w : cx1;
	int y0 = y > cy0 ? y : cy0, y1 = y + h < cy1 ? y + h : cy1;
	for (int yy = y0; yy < y1 && x0 < x1; yy++) {
		uint32_t *row = buf + yy * SW, solid = mix(bg_row[yy], c, a);
		int corner_row = yy < y + r || yy >= y + h - r;
		int lz = x0, rz = x1; /* [x0, lz) and [rz, x1): in a corner square */
		if (corner_row) {
			lz = x + r < x0 ? x0 : x + r > x1 ? x1 : x + r;
			rz = x + w - r < lz ? lz : x + w - r > x1 ? x1 : x + w - r;
		}
		for (int xx = x0; xx < lz; xx++)
			row[xx] = mix(bg_row[yy], c, div255(a * rr_cov(xx, yy, x, y, w, h, r) + 127));
		fill_px(row + lz, solid, rz - lz);
		for (int xx = rz; xx < x1; xx++)
			row[xx] = mix(bg_row[yy], c, div255(a * rr_cov(xx, yy, x, y, w, h, r) + 127));
	}
}

/* Per row: the inner rectangle's core is skipped, rr_cov() runs only for pixels in a corner square
 * of the outer or the inner rectangle, and the runs between them are covered by the outer one alone
 * (255): filled or mixed as one span (luxchess/gfx.c). */
void round_frame(int x, int y, int w, int h, int r, int t, uint32_t c, unsigned a)
{
	int ri = r - t > 0 ? r - t : 0;
	int x0 = x > cx0 ? x : cx0, x1 = x + w < cx1 ? x + w : cx1;
	int y0 = y > cy0 ? y : cy0, y1 = y + h < cy1 ? y + h : cy1;
	int ix0 = x + t, ix1 = x + w - t; /* the inner rectangle's columns */
	unsigned full = div255(a * 255 + 127);
	for (int yy = y0; yy < y1; yy++) {
		int co_row = yy < y + r || yy >= y + h - r;
		int in_row = w - 2 * t > 0 && h - 2 * t > 0 && yy >= y + t && yy < y + h - t;
		int ci_row = in_row && (yy < y + t + ri || yy >= y + h - t - ri);
		int e0 = ci_row ? ix0 + ri : ix0, e1 = !in_row ? e0 : ci_row ? ix1 - ri : ix1; /* [e0, e1): covered twice */
		const uint8_t *ot = co_row ? cov_tab(r) : NULL, *it = ci_row ? cov_tab(ri) : NULL; /* this row of their corners */
		if (ot)
			ot += (yy < y + r ? y + r - 1 - yy : yy - (y + h - r)) * r;
		if (it)
			it += (yy < y + t + ri ? y + t + ri - 1 - yy : yy - (y + h - t - ri)) * ri;
		uint32_t *row = buf + yy * SW;
		for (int xx = x0; xx < x1;) {
			if (xx >= e0 && xx < e1) {
				xx = e1;
				continue;
			}
			int oc = co_row && (xx < x + r || xx >= x + w - r), ic = in_row && xx >= ix0 && xx < ix1;
			if (!oc && !ic) {
				int end = x1;
				if (co_row && x + w - r > xx && x + w - r < end)
					end = x + w - r;
				if (in_row && ix0 > xx && ix0 < end)
					end = ix0;
				if (e0 < e1 && e0 > xx && e0 < end)
					end = e0;
				if (full >= 255)
					fill_px(row + xx, c, end - xx);
				else if (full)
					mix_span(row + xx, end - xx, c, full);
				xx = end;
				continue;
			}
			int cov = !oc ? 255 : ot ? ot[xx < x + r ? x + r - 1 - xx : xx - (x + w - r)] : (int)rr_cov(xx, yy, x, y, w, h, r);
			if (ic) /* (only an inner corner square's pixels get here) */
				cov -= it ? it[xx < ix0 + ri ? ix0 + ri - 1 - xx : xx - (ix1 - ri)]
					  : (int)rr_cov(xx, yy, ix0, y + t, w - 2 * t, h - 2 * t, ri);
			if (cov > 0) {
				unsigned aa = div255(a * (unsigned)cov + 127);
				if (aa)
					row[xx] = aa >= 255 ? c : mix(row[xx], c, aa);
			}
			xx++;
		}
	}
}

/* disc coverage; centre and radius in 1/8 pixel */
static unsigned disc_cov(int px, int py, int cx8, int cy8, int r8)
{
	int x0 = px * 8 - cx8, x1 = x0 + 8, y0 = py * 8 - cy8, y1 = y0 + 8;
	int nx = x0 > 0 ? x0 : x1 < 0 ? x1 : 0, ny = y0 > 0 ? y0 : y1 < 0 ? y1 : 0;
	int fx = abs(x0) > abs(x1) ? x0 : x1, fy = abs(y0) > abs(y1) ? y0 : y1;
	int rr = r8 * r8;
	if (nx * nx + ny * ny >= rr)
		return 0;
	if (fx * fx + fy * fy <= rr)
		return 255;
	int n = 0;
	for (int sy = 0; sy < 4; sy++)
		for (int sx = 0; sx < 4; sx++) {
			int dx = x0 + sx * 2 + 1, dy = y0 + sy * 2 + 1;
			n += dx * dx + dy * dy <= rr;
		}
	return (unsigned)(n * 255 / 16);
}

void ring(int cx, int cy, int ro, int ri, uint32_t c, unsigned a)
{
	int x0 = cx - ro - 1 > cx0 ? cx - ro - 1 : cx0, x1 = cx + ro + 1 < cx1 ? cx + ro + 1 : cx1;
	int y0 = cy - ro - 1 > cy0 ? cy - ro - 1 : cy0, y1 = cy + ro + 1 < cy1 ? cy + ro + 1 : cy1;
	for (int yy = y0; yy < y1; yy++)
		for (int xx = x0; xx < x1; xx++) {
			int cov = (int)disc_cov(xx, yy, cx * 8, cy * 8, ro * 8) - (ri > 0 ? (int)disc_cov(xx, yy, cx * 8, cy * 8, ri * 8) : 0);
			if (cov <= 0)
				continue;
			unsigned aa = div255(a * (unsigned)cov + 127);
			if (aa)
				buf[yy * SW + xx] = aa >= 255 ? c : mix(buf[yy * SW + xx], c, aa);
		}
}

static unsigned isqrt(unsigned v) /* floor(sqrt(v)) */
{
	unsigned r = 0, b = 1u << 30;
	while (b > v)
		b >>= 2;
	while (b) {
		if (v >= r + b) {
			v -= r + b;
			r = (r >> 1) + b;
		} else {
			r >>= 1;
		}
		b >>= 2;
	}
	return r;
}

/* amax * (r2 - d2) / r2 per pixel, row by row; the left half of a row is the mirror image of its
 * right half about cx (the same d2). A wide row with few alpha steps (the background's lights:
 * amax 10..16 over hundreds of pixels) is cut into runs of one alpha, alpha >= t exactly where
 * d2 <= r2 - ceil(t * r2 / amax) (an integer square root per step), mixed as spans. Otherwise the
 * alphas of the right half are worked out once by a multiply with the reciprocal of r2 and at most
 * two corrections. Both need (amax + 1) * r2 to fit in 32 bits (every glow here); no 64-bit
 * division (__divdi3 was a third of the start-up). */
void glow(int cx, int cy, int r, uint32_t c, unsigned amax)
{
	static uint8_t al[1024];
	static uint32_t dt[256];
	int r2 = r * r * 4;
	int x0 = cx - r > cx0 ? cx - r : cx0, x1 = cx + r < cx1 ? cx + r : cx1;
	int y0 = cy - r > cy0 ? cy - r : cy0, y1 = cy + r < cy1 ? cy + r : cy1;
	int small = r2 > 0 && r <= 1024 && amax <= 255 && (uint64_t)(amax + 1) * (uint32_t)r2 < 0xffffffffull;
	uint32_t inv = r2 > 0 ? 0xffffffffu / (uint32_t)r2 : 0;
	for (unsigned t = 1; small && t <= amax; t++) /* alpha >= t: d2 <= dt[t] */
		dt[t] = (uint32_t)r2 - (t * (uint32_t)r2 + amax - 1) / amax;
	for (int yy = y0; yy < y1 && x0 < x1; yy++) {
		uint32_t *row = buf + yy * SW;
		int dy = 2 * (yy - cy) + 1, lim = r2 - dy * dy;
		if (lim <= 0)
			continue;
		int n = ((int)isqrt((unsigned)lim - 1) + 1) / 2; /* the pixels cx + k, k < n, have dx * dx < lim (dx = 2k + 1) */
		if (!small) {
			for (int xx = cx - n > x0 ? cx - n : x0, e = cx + n < x1 ? cx + n : x1; xx < e; xx++) {
				int dx = 2 * (xx - cx) + 1, d2 = dx * dx + dy * dy;
				row[xx] = mix(row[xx], c, (unsigned)((long long)amax * (r2 - d2) / r2));
			}
			continue;
		}
		int kr = x1 - cx < n ? x1 - cx : n, kl = cx - x0 < n ? cx - x0 : n, kn = kr > kl ? kr : kl;
		if ((int)amax * 4 < kn) { /* runs: alpha t for k in [K(t + 1), K(t)), K(t) = how many k have alpha >= t */
			int kb = 0;
			for (int t = (int)amax; t >= 0 && kb < kn; t--) {
				int ke = n;
				if (t) {
					int64_t l = (int64_t)dt[t] - (int64_t)dy * dy;
					ke = l < 1 ? 0 : ((int)isqrt((unsigned)l) + 1) / 2;
					ke = ke > n ? n : ke;
				}
				if (ke <= kb)
					continue;
				int a = cx + kb > x0 ? cx + kb : x0, b = cx + (ke < kr ? ke : kr); /* right: cx + k */
				if (a < b)
					mix_span(row + a, b - a, c, (unsigned)t);
				a = cx - (ke < kl ? ke : kl), b = cx - kb < x1 ? cx - kb : x1; /* left: cx - 1 - k */
				if (a < b)
					mix_span(row + a, b - a, c, (unsigned)t);
				kb = ke;
			}
			continue;
		}
		uint32_t rest = (uint32_t)(r2 - 1 - dy * dy); /* r2 - d2 at k = 0 */
		for (int k = 0; k < kn; k++) {
			uint32_t num = amax * rest, q = (uint32_t)(((uint64_t)num * inv) >> 32);
			while ((q + 1) * (uint32_t)r2 <= num)
				q++;
			al[k] = (uint8_t)q;
			rest -= 8 * (uint32_t)k + 8; /* (2k + 3)^2 - (2k + 1)^2 */
		}
		for (int xx = cx > x0 ? cx : x0; xx < cx + kr; xx++)
			row[xx] = mix(row[xx], c, al[xx - cx]);
		for (int xx = cx - kl; xx < (cx < x1 ? cx : x1); xx++)
			row[xx] = mix(row[xx], c, al[cx - 1 - xx]);
	}
}

/* ---------------------------------------------------------------- text */
/* the glyph of cp in f: the linked atlas first, then the language's glyph pack; *bits gets its bitmaps */
static const struct lc_glyph *glyph(const struct lc_font *f, uint32_t cp, const uint8_t **bits)
{
	const struct lc_glyph *g = f->g;
	int lo = 0, hi = f->n - 1;
	for (int pass = 0; pass < 2; pass++) {
		while (lo <= hi) {
			int m = (lo + hi) / 2;
			if (g[m].cp == cp) {
				if (bits)
					*bits = pass ? f->xbits : f->bits;
				return &g[m];
			}
			if (g[m].cp < cp)
				lo = m + 1;
			else
				hi = m - 1;
		}
		g = f->xg;
		lo = 0;
		hi = f->xn - 1;
	}
	return NULL;
}

static uint32_t utf8_next(const char **s)
{
	const unsigned char *p = (const unsigned char *)*s;
	uint32_t c = *p++;
	if (c >= 0xf0 && p[0] && p[1] && p[2]) {
		c = (c & 7) << 18 | (uint32_t)(p[0] & 63) << 12 | (uint32_t)(p[1] & 63) << 6 | (p[2] & 63);
		p += 3;
	} else if (c >= 0xe0 && p[0] && p[1]) {
		c = (c & 15) << 12 | (uint32_t)(p[0] & 63) << 6 | (p[1] & 63);
		p += 2;
	} else if (c >= 0xc0 && p[0]) {
		c = (c & 31) << 6 | (p[0] & 63);
		p += 1;
	}
	*s = (const char *)p;
	return c;
}

int text_w(const struct lc_font *f, const char *s)
{
	int adv = 0;
	while (*s) {
		const struct lc_glyph *g = glyph(f, utf8_next(&s), NULL);
		if (g)
			adv += g->adv64;
	}
	return (adv + 32) >> 6;
}

/* the clip cut once per glyph; at full alpha div255(cov * 255 + 127) is cov itself */
static void glyph_draw(const struct lc_glyph *g, const uint8_t *bits, int gx, int gy, uint32_t c, unsigned a)
{
	const uint8_t *bm = bits + g->off;
	int i0 = cx0 - gx > 0 ? cx0 - gx : 0, i1 = cx1 - gx < g->w ? cx1 - gx : g->w;
	int j0 = cy0 - gy > 0 ? cy0 - gy : 0, j1 = cy1 - gy < g->h ? cy1 - gy : g->h;
	for (int j = j0; j < j1 && i0 < i1; j++) {
		uint32_t *row = buf + (gy + j) * SW + gx;
		const uint8_t *b = bm + j * g->w;
		for (int i = i0; i < i1; i++) {
			unsigned cov = b[i];
			if (!cov)
				continue;
			unsigned aa = a >= 255 ? cov : div255(cov * a + 127);
			row[i] = aa >= 255 ? c : mix(row[i], c, aa);
		}
	}
}

/* y = baseline; returns the x after the text */
int text(const struct lc_font *f, int x, int y, const char *s, uint32_t c, unsigned a)
{
	int pen = x << 6;
	const char *all = s;
	while (*s) {
		const uint8_t *bits;
		const struct lc_glyph *g = glyph(f, utf8_next(&s), &bits);
		if (!g) {
			fit_note("a character without a glyph", all);
			continue;
		}
		glyph_draw(g, bits, ((pen + 32) >> 6) + g->bx, y + g->by, c, a);
		pen += g->adv64;
	}
	return (pen + 32) >> 6;
}

/* the rectangle text(f, x, y, s) touches: bb = x0, y0, x1, y1 (x1 <= x0: none) */
void text_ext(const struct lc_font *f, int x, int y, const char *s, int *bb)
{
	int pen = x << 6;
	bb[0] = bb[1] = 1 << 30;
	bb[2] = bb[3] = -(1 << 30);
	while (*s) {
		const struct lc_glyph *g = glyph(f, utf8_next(&s), NULL);
		if (!g)
			continue;
		int gx = ((pen + 32) >> 6) + g->bx, gy = y + g->by;
		if (g->w && g->h) {
			bb[0] = gx < bb[0] ? gx : bb[0];
			bb[1] = gy < bb[1] ? gy : bb[1];
			bb[2] = gx + g->w > bb[2] ? gx + g->w : bb[2];
			bb[3] = gy + g->h > bb[3] ? gy + g->h : bb[3];
		}
		pen += g->adv64;
	}
}

void text_c(const struct lc_font *f, int cx, int y, const char *s, uint32_t c)
{
	text(f, cx - text_w(f, s) / 2, y, s, c, 255);
}

void text_r(const struct lc_font *f, int rx, int y, const char *s, uint32_t c)
{
	text(f, rx - text_w(f, s), y, s, c, 255);
}

/* LUXCHESS_FIT=1: say on stderr which texts had to be made smaller or cut, or miss a glyph
 * (translation checks) */
void fit_note(const char *what, const char *s)
{
	static int on = -1;
	if (on < 0)
		on = getenv("LUXCHESS_FIT") != NULL;
	if (on)
		fprintf(stderr, "luxchess: %s: %s\n", what, s);
}

/* the first of fonts (largest first) in which s is at most maxw wide, else the last */
const struct lc_font *fit_font(const struct lc_font *const *fonts, int n, const char *s, int maxw)
{
	for (int i = 0; i < n; i++)
		if (text_w(fonts[i], s) <= maxw) {
			if (i)
				fit_note("smaller", s);
			return fonts[i];
		}
	return fonts[n - 1];
}

/* s itself when it is at most maxw wide in f, else s cut with an ellipsis to fit (in out). keep_end keeps
 * the end: right-to-left text is stored in visual order, so its first words are at the end.
 * Zero-width marks (Thai vowels and tones) stay with their letter. */
const char *fit_text(const struct lc_font *f, const char *s, int maxw, int keep_end, char *out, int cap)
{
	static const char ell[] = "\xe2\x80\xa6";
	int off[257], adv[256], n = 0;
	if (text_w(f, s) <= maxw)
		return s;
	fit_note("cut", s);
	off[0] = 0;
	for (const char *p = s; *p && n < 256; n++) {
		off[n] = (int)(p - s);
		const struct lc_glyph *g = glyph(f, utf8_next(&p), NULL);
		adv[n] = g ? g->adv64 : 0;
		off[n + 1] = (int)(p - s);
	}
	int room = (maxw - text_w(f, ell)) << 6, pen = 0, a = 0, b = n;
	if (!keep_end) {
		while (a < n && (!adv[a] || pen + adv[a] <= room))
			pen += adv[a++];
		while (a > 0 && s[off[a] - 1] == ' ')
			a--;
		snprintf(out, (size_t)cap, "%.*s%s", off[a], s, ell);
	} else {
		while (b > 0 && pen + adv[b - 1] <= room)
			pen += adv[--b];
		while (b < n && s[off[b]] == ' ')
			b++;
		snprintf(out, (size_t)cap, "%s%.*s", ell, off[n] - off[b], s + off[b]);
	}
	return out;
}

static int closing_punct(uint32_t c) /* never at the start of a line */
{
	return c == 0x3001 || c == 0x3002 || c == 0xFF0C || c == 0xFF01 || c == 0xFF1F || c == 0xFF09 || c == 0x300D;
}

/* s broken into two lines for maxw: at a space, or between CJK characters. 0 when s fits on one
 * line or has no place to break (first = s), else 1. keep_end (right-to-left, visual order): the
 * first line is the end of s. A rest that is still too long is the caller's (fit_text). */
int wrap_text(const struct lc_font *f, const char *s, int maxw, int keep_end, char *first, char *rest, int cap)
{
	int off[257], adv[256], n = 0, best = -1;
	uint32_t cps[256];
	long total = 0, pre = 0;
	off[0] = 0;
	for (const char *p = s; *p && n < 256; n++) {
		off[n] = (int)(p - s);
		cps[n] = utf8_next(&p);
		const struct lc_glyph *g = glyph(f, cps[n], NULL);
		adv[n] = g ? g->adv64 : 0;
		total += adv[n];
		off[n + 1] = (int)(p - s);
	}
	snprintf(first, (size_t)cap, "%s", s);
	rest[0] = 0;
	if (((total + 32) >> 6) <= maxw)
		return 0;
	for (int i = 1; i < n; i++) {
		int space = cps[i - 1] == ' ';
		pre += adv[i - 1];
		if (!space && !((cps[i] >= 0x3040 || cps[i - 1] >= 0x3040) && adv[i] && !closing_punct(cps[i])))
			continue;
		if (!keep_end && ((pre - (space ? adv[i - 1] : 0) + 32) >> 6) <= maxw)
			best = i;
		if (keep_end && ((total - pre + 32) >> 6) <= maxw) {
			best = i;
			break;
		}
	}
	if (best < 0)
		return 0;
	int left = off[best] - (cps[best - 1] == ' ' ? 1 : 0);
	if (!keep_end) {
		snprintf(first, (size_t)cap, "%.*s", left, s);
		snprintf(rest, (size_t)cap, "%s", s + off[best]);
	} else {
		snprintf(first, (size_t)cap, "%s", s + off[best]);
		snprintf(rest, (size_t)cap, "%.*s", left, s);
	}
	return 1;
}

/* key cap + label, as in LuxMenu's footer; returns the x after it */
static int chip_f(int x, int y, const char *key, const char *label, const struct lc_font *lf)
{
	int w = text_w(&f16, key) + 18;
	round_frame(x, y - 21, w, 28, 7, 2, C_MUTE, 210);
	text_c(&f16, x + w / 2, y - 1, key, C_TEXT);
	x += w + 9;
	return text(lf, x, y, label, C_MUTE, 255) + 24;
}

int chip(int x, int y, const char *key, const char *label)
{
	return chip_f(x, y, key, label, &f20);
}


/* ---------------------------------------------------------------- colours */
uint32_t shade(uint32_t c, unsigned k)
{
	unsigned r = ((c >> 16 & 255) * k) >> 8, g = ((c >> 8 & 255) * k) >> 8, b = ((c & 255) * k) >> 8;
	return 0xff000000u | (r > 255 ? 255 : r) << 16 | (g > 255 ? 255 : g) << 8 | (b > 255 ? 255 : b);
}

uint32_t lerp_c(uint32_t a, uint32_t b, unsigned t)
{
	return mix(a, b, t >= 256 ? 255 : t);
}

uint32_t mix_c(uint32_t d, uint32_t c, unsigned a)
{
	return a >= 255 ? c : mix(d, c, a);
}

void rr_vgrad(int x, int y, int w, int h, int r, uint32_t top, uint32_t bottom)
{
	int s[4];
	clip_save(s);
	for (int yy = 0; yy < h; yy++) {
		clip_restore(s);
		clip_and(x, y + yy, w, 1);
		round_rect(x, y, w, h, r, lerp_c(top, bottom, h > 1 ? (unsigned)(yy * 256 / (h - 1)) : 0), 255);
	}
	clip_restore(s);
}

/* ---------------------------------------------------------------- copies */
/* n pixels from s to d. musl's memcpy (generic C) reads every destination line from DRAM before
 * overwriting it (the D-cache allocates on write) and waits for every source line: ~90 MB/s on the
 * 74Kc. Here the source is read 256 bytes ahead and each 32-byte destination line the span covers
 * completely is claimed with pref 30 (PrepareForStore: allocated, not read) right before all of it
 * is written: ~300 MB/s for the same copy (docs/perf/2026-11-23/system-hardware-acceleration.md
 * 3.5). Partial lines at the ends are written normally, so any alignment is safe. */
void copy_px(uint32_t *d, const uint32_t *s, int n)
{
	uint32_t *end = d + n;
#if defined(__mips__)
	while (d < end && ((uintptr_t)d & 31))
		*d++ = *s++;
	for (; d + 8 <= end; d += 8, s += 8) {
		__asm__ volatile("pref 0, 256(%0)" : : "r"(s));
		__asm__ volatile("pref 30, 0(%0)" : : "r"(d) : "memory");
		d[0] = s[0], d[1] = s[1], d[2] = s[2], d[3] = s[3];
		d[4] = s[4], d[5] = s[5], d[6] = s[6], d[7] = s[7];
	}
#endif
	while (d < end)
		*d++ = *s++;
}

/* ---------------------------------------------------------------- tiles */
static uint32_t *screen_buf, *canvas;
static int tile_w, tile_h;

void tile_begin(int w, int h)
{
	if (!canvas)
		canvas = calloc((size_t)SW * SH, 4);
	screen_buf = buf;
	buf = canvas;
	tile_w = w;
	tile_h = h;
	set_clip(0, 0, w, h);
}

struct tile tile_end(void)
{
	struct tile t = { tile_w, tile_h, malloc((size_t)tile_w * tile_h * 4) };
	for (int y = 0; y < tile_h; y++)
		memcpy(t.px + y * tile_w, canvas + y * SW, (size_t)tile_w * 4);
	buf = screen_buf;
	no_clip();
	return t;
}

void canvas_free(void)
{
	free(canvas);
	canvas = NULL;
}

void tile_draw(const struct tile *t, int x, int y)
{
	int x0 = x < cx0 ? cx0 : x, x1 = x + t->w > cx1 ? cx1 : x + t->w;
	if (x1 <= x0)
		return;
	for (int j = 0; j < t->h; j++) {
		int yy = y + j;
		if (yy < cy0 || yy >= cy1)
			continue;
		copy_px(buf + yy * SW + x0, t->px + j * t->w + (x0 - x), x1 - x0);
	}
}
