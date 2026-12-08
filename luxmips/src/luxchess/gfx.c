/* SPDX-License-Identifier: GPL-2.0-or-later */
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

/* mix() over a span with one colour and alpha. With the DSP ASE: each byte of d times 256 - a8 in
 * two paired-halfword multiplies, plus c * a8 (made once), the high byte of each sum: the same
 * numbers (no sum exceeds 255 * 256) */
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
 * written normally, so any alignment is safe. On the 74Kc: a fill 3.4x and a copy (source read
 * 256 bytes ahead) ~3.4x faster than musl's memset/memcpy, which use no hints
 * (docs/perf/2026-11-23/system-hardware-acceleration.md 3.5). */
#if defined(__mips__)
#define PREFETCH(p) __asm__ volatile("pref 0, 0(%0)" : : "r"(p))
#define CLAIM_LINE(p) __asm__ volatile("pref 30, 0(%0)" : : "r"(p) : "memory")
#endif

static void fill_px(uint32_t *d, uint32_t c, int n)
{
	uint32_t *end = d + n;
#if defined(__mips__)
	while (d < end && ((uintptr_t)d & 31))
		*d++ = c;
	for (; d + 8 <= end; d += 8) {
		CLAIM_LINE(d);
		d[0] = c, d[1] = c, d[2] = c, d[3] = c;
		d[4] = c, d[5] = c, d[6] = c, d[7] = c;
	}
#endif
	while (d < end)
		*d++ = c;
}

void copy_px(uint32_t *d, const uint32_t *s, int n)
{
	uint32_t *end = d + n;
#if defined(__mips__)
	while (d < end && ((uintptr_t)d & 31))
		*d++ = *s++;
	for (; d + 8 <= end; d += 8, s += 8) {
		PREFETCH(s + 64);
		CLAIM_LINE(d);
		d[0] = s[0], d[1] = s[1], d[2] = s[2], d[3] = s[3];
		d[4] = s[4], d[5] = s[5], d[6] = s[6], d[7] = s[7];
	}
#endif
	while (d < end)
		*d++ = *s++;
}

void fill(int x, int y, int w, int h, uint32_t c)
{
	int x0 = x > cx0 ? x : cx0, x1 = x + w < cx1 ? x + w : cx1;
	int y0 = y > cy0 ? y : cy0, y1 = y + h < cy1 ? y + h : cy1;
	for (int yy = y0; yy < y1; yy++)
		fill_px(buf + yy * SW + x0, c, x1 - x0);
}

/* n x n squares of s pixels from (x, y), the top left one c0, the others alternating with c1 (the
 * board under the turning pieces). Whole cache lines of whole rows: the squares in one go. */
void fill_board(int x, int y, int s, int n, uint32_t c0, uint32_t c1)
{
	int x0 = x > cx0 ? x : cx0, x1 = x + s * n < cx1 ? x + s * n : cx1;
	int y0 = y > cy0 ? y : cy0, y1 = y + s * n < cy1 ? y + s * n : cy1;
	for (int yy = y0, band = (y0 - y) / s, left = s - (y0 - y) % s; yy < y1 && x0 < x1; yy++) {
		uint32_t *row = buf + yy * SW;
		uint32_t c = band & 1 ? c1 : c0;
#if defined(__mips__)
		if (x0 == x && x1 == x + s * n && !(s & 7) && !((uintptr_t)(row + x) & 31)) {
			for (uint32_t *d = row + x, *e = d + s * n; d < e; c = c == c0 ? c1 : c0)
				for (uint32_t *se = d + s; d < se; d += 8) {
					CLAIM_LINE(d);
					d[0] = c, d[1] = c, d[2] = c, d[3] = c;
					d[4] = c, d[5] = c, d[6] = c, d[7] = c;
				}
		} else
#endif
			for (int i = 0; i < n; i++, c = c == c0 ? c1 : c0) {
				int a = x + i * s > x0 ? x + i * s : x0, b = x + i * s + s < x1 ? x + i * s + s : x1;
				if (a < b)
					fill_px(row + a, c, b - a);
			}
		if (!--left) {
			band++;
			left = s;
		}
	}
}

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
	for (int yy = cy0; yy < cy1; yy++)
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
 * corner square per radius is made once and looked up (r < 64: 1.3 KB for the radii used). */
static unsigned rr_cov(int px, int py, int x, int y, int w, int h, int r)
{
	static uint8_t *tab[64];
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
	if (r < 64 && !tab[r] && (tab[r] = malloc((size_t)(r * r))))
		for (int j = 0; j < r; j++)
			for (int i = 0; i < r; i++)
				tab[r][j * r + i] = (uint8_t)corner_cov(i, j, r);
	if (r < 64 && tab[r])
		return tab[r][(dy < 0 ? -1 - dy : dy) * r + (dx < 0 ? -1 - dx : dx)];
	return corner_cov(dx, dy, r);
}

/* only the pixels in the corner squares are sampled; between them every pixel is covered */
void round_rect(int x, int y, int w, int h, int r, uint32_t c, unsigned a)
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
		uint32_t *row = buf + yy * SW;
		for (int xx = x0; xx < x1; xx++) {
			if (xx == lz) {
				if (full >= 255)
					fill_px(row + lz, c, rz - lz);
				else if (full)
					mix_span(row + lz, rz - lz, c, full);
				xx = rz;
				if (xx >= x1)
					break;
			}
			unsigned aa = div255(a * rr_cov(xx, yy, x, y, w, h, r) + 127);
			if (aa)
				row[xx] = aa >= 255 ? c : mix(row[xx], c, aa);
		}
	}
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
 * (255): filled or mixed as one span. */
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
			int cov = oc ? (int)rr_cov(xx, yy, x, y, w, h, r) : 255;
			if (ic)
				cov -= (int)rr_cov(xx, yy, ix0, y + t, w - 2 * t, h - 2 * t, ri);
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

void glow(int cx, int cy, int r, uint32_t c, unsigned amax)
{
	int r2 = r * r * 4;
	int x0 = cx - r > cx0 ? cx - r : cx0, x1 = cx + r < cx1 ? cx + r : cx1;
	int y0 = cy - r > cy0 ? cy - r : cy0, y1 = cy + r < cy1 ? cy + r : cy1;
	for (int yy = y0; yy < y1; yy++)
		for (int xx = x0; xx < x1; xx++) {
			int dx = 2 * (xx - cx) + 1, dy = 2 * (yy - cy) + 1, d2 = dx * dx + dy * dy;
			if (d2 >= r2)
				continue;
			unsigned a = (unsigned)((long long)amax * (r2 - d2) / r2);
			buf[yy * SW + xx] = mix(buf[yy * SW + xx], c, a);
		}
}

/* a soft dark ellipse fading out from the centre: the shadow under a lifted piece */
void shadow_ellipse(int cx, int cy, int rx, int ry, unsigned amax)
{
	long long R = (long long)rx * rx * ry * ry;
	int x0 = cx - rx > cx0 ? cx - rx : cx0, x1 = cx + rx < cx1 ? cx + rx : cx1;
	int y0 = cy - ry > cy0 ? cy - ry : cy0, y1 = cy + ry < cy1 ? cy + ry : cy1;
	for (int yy = y0; yy < y1; yy++)
		for (int xx = x0; xx < x1; xx++) {
			long long dx = xx - cx, dy = yy - cy, d = dx * dx * ry * ry + dy * dy * rx * rx;
			if (d < R)
				buf[yy * SW + xx] = mix(buf[yy * SW + xx], C_BLACK, (unsigned)(amax * (R - d) / R));
		}
}

/* A sprite's rows as runs of opaque pixels and a list of its translucent pixels; the transparent
 * pixels are never visited (a piece is ~65 % transparent, ~30 % opaque in runs of ~23, ~5 %
 * antialiased edge, mostly single pixels). Built on a sprite's first use and kept: 12 pieces of 80
 * and 12 of 30 pixels, ~18 KB. */
struct sprite_runs {
	const uint32_t *src;
	int size;
	uint16_t *row, *trow; /* row j: runs row[j] .. row[j + 1] - 1, translucent trow[j] .. trow[j + 1] - 1 */
	uint8_t (*run)[2];    /* x, length */
	uint8_t *tx;
};

static const struct sprite_runs *sprite_runs(const uint32_t *src, int size)
{
	static struct sprite_runs sr[32];
	static int nsr;
	for (int i = 0; i < nsr; i++)
		if (sr[i].src == src && sr[i].size == size)
			return &sr[i];
	if (nsr == 32 || size > 255)
		return NULL;
	int n = 0, nt = 0;
	for (int j = 0; j < size; j++)
		for (int i = 0, prev = 0; i < size; i++) {
			unsigned a = src[j * size + i] >> 24;
			n += a == 255 && prev != 255;
			nt += a && a != 255;
			prev = (int)a;
		}
	struct sprite_runs *s = &sr[nsr];
	s->row = malloc((size_t)(size + 1) * sizeof(*s->row));
	s->trow = malloc((size_t)(size + 1) * sizeof(*s->trow));
	s->run = malloc((size_t)(n ? n : 1) * sizeof(*s->run));
	s->tx = malloc((size_t)(nt ? nt : 1));
	if (!s->row || !s->trow || !s->run || !s->tx || n > 65535 || nt > 65535) {
		free(s->row);
		free(s->trow);
		free(s->run);
		free(s->tx);
		return NULL;
	}
	n = nt = 0;
	for (int j = 0; j < size; j++) {
		const uint32_t *p = src + j * size;
		s->row[j] = (uint16_t)n;
		s->trow[j] = (uint16_t)nt;
		for (int i = 0; i < size; i++) {
			unsigned a = p[i] >> 24;
			if (a && a != 255)
				s->tx[nt++] = (uint8_t)i;
			if (a == 255 && (!i || p[i - 1] >> 24 != 255)) {
				int e = i;
				while (e < size && p[e] >> 24 == 255)
					e++;
				s->run[n][0] = (uint8_t)i;
				s->run[n++][1] = (uint8_t)(e - i);
			}
		}
	}
	s->row[size] = (uint16_t)n;
	s->trow[size] = (uint16_t)nt;
	s->src = src;
	s->size = size;
	nsr++;
	return s;
}

/* premultiplied ARGB sprite */
void blit(const uint32_t *src, int size, int x, int y)
{
	int y0 = y > cy0 ? y : cy0, y1 = y + size < cy1 ? y + size : cy1;
	int x0 = x > cx0 ? x : cx0, x1 = x + size < cx1 ? x + size : cx1;
	const struct sprite_runs *sr = x0 < x1 ? sprite_runs(src, size) : NULL;
	int lo = x0 - x, hi = x1 - x, clipped = lo > 0 || hi < size; /* the sprite's columns [lo, hi) */
	for (int yy = y0; yy < y1 && sr; yy++) {
		uint32_t *row = buf + yy * SW + x;
		const uint32_t *s = src + (yy - y) * size;
		for (int r = sr->row[yy - y], re = sr->row[yy - y + 1]; r < re; r++) {
			int a = sr->run[r][0], b = a + sr->run[r][1];
			if (clipped) {
				a = a < lo ? lo : a;
				b = b > hi ? hi : b;
			}
			for (; a + 4 <= b; a += 4)
				row[a] = s[a], row[a + 1] = s[a + 1], row[a + 2] = s[a + 2], row[a + 3] = s[a + 3];
			for (; a < b; a++)
				row[a] = s[a];
		}
		for (int t = sr->trow[yy - y], te = sr->trow[yy - y + 1]; t < te; t++) {
			int a = sr->tx[t];
			if (clipped && (a < lo || a >= hi))
				continue;
			uint32_t p = s[a], d = row[a];
			unsigned ia = 255 - (p >> 24); /* premultiplied: p + d * (1 - a), never above 255 with 255 - a */
#if defined(__mips_dspr2)
			/* the four bytes of d times ia in two paired-halfword multiplies, then their high bytes */
			v2i16 w = __builtin_mips_repl_ph((int)ia);
			uint32_t q = (uint32_t)__builtin_mips_precrq_qb_ph(__builtin_mips_muleu_s_ph_qbl((v4i8)d, w),
									   __builtin_mips_muleu_s_ph_qbr((v4i8)d, w));
			row[a] = 0xff000000u + (p & 0xffffffu) + (q & 0xffffffu);
#else
			row[a] = 0xff000000u + (p & 0xffffffu) + ((((d & 0xff00ffu) * ia) >> 8) & 0xff00ffu) +
				 ((((d & 0x00ff00u) * ia) >> 8) & 0x00ff00u);
#endif
		}
	}
	if (sr || x0 >= x1)
		return;
	for (int yy = y0; yy < y1; yy++) { /* no run table (no memory): pixel by pixel */
		uint32_t *row = buf + yy * SW;
		const uint32_t *s = src + (yy - y) * size - x;
		for (int xx = x0; xx < x1; xx++) {
			uint32_t p = s[xx];
			unsigned a = p >> 24;
			if (!a)
				continue;
			if (a == 255) {
				row[xx] = p;
				continue;
			}
			uint32_t d = row[xx];
			unsigned ia = 255 - a;
			row[xx] = 0xff000000u + (p & 0xffffffu) + ((((d & 0xff00ffu) * ia) >> 8) & 0xff00ffu) +
				  ((((d & 0x00ff00u) * ia) >> 8) & 0x00ff00u);
		}
	}
}

/* the same sprite, faded to alpha/256: the picked piece previewed on the square under the frame */
void blit_faded(const uint32_t *src, int size, int x, int y, unsigned alpha)
{
	int y0 = y > cy0 ? y : cy0, y1 = y + size < cy1 ? y + size : cy1;
	int x0 = x > cx0 ? x : cx0, x1 = x + size < cx1 ? x + size : cx1;
	for (int yy = y0; yy < y1; yy++) {
		uint32_t *row = buf + yy * SW;
		const uint32_t *s = src + (yy - y) * size - x;
		for (int xx = x0; xx < x1; xx++) {
			uint32_t p = s[xx];
			if (!(p >> 24))
				continue;
			unsigned a = ((p >> 24) * alpha) >> 8, ia = 255 - a;
			uint32_t q = ((((p & 0xff00ffu) * alpha) >> 8) & 0xff00ffu) | ((((p & 0x00ff00u) * alpha) >> 8) & 0x00ff00u);
			uint32_t d = row[xx];
			row[xx] = 0xff000000u + q + ((((d & 0xff00ffu) * ia) >> 8) & 0xff00ffu) + ((((d & 0x00ff00u) * ia) >> 8) & 0x00ff00u);
		}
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

/* A glyph pack (lang/<code>.lcf, made by mkassets.py): the glyphs one language needs beyond the
 * linked atlases. "LCG1", u32 fonts; per font: u16 size, u16 glyphs, u32 bitmap bytes, the glyphs
 * (struct lc_glyph, sorted by code point), the bitmaps, zeros to a multiple of 4. Read once into
 * one buffer that stays; a pack that does not check out is not used. 0, or -1 (no pack). */
int glyphs_load(const char *path)
{
	static struct lc_font *const fonts[] = { &f14, &f16, &f20, &f24, &f28, &f44 };
	_Static_assert(sizeof(struct lc_glyph) == 20, "the pack's glyph records are 20 bytes");
	FILE *fp = fopen(path, "rb");
	uint8_t *b = NULL;
	long size = -1;
	if (!fp)
		return -1;
	if (!fseek(fp, 0, SEEK_END) && (size = ftell(fp)) >= 8 && size < (8 << 20) && !fseek(fp, 0, SEEK_SET) &&
	    (b = malloc((size_t)size)) && fread(b, 1, (size_t)size, fp) != (size_t)size) {
		free(b);
		b = NULL;
	}
	fclose(fp);
	if (!b)
		return -1;
	uint32_t nf, pos = 8;
	memcpy(&nf, b + 4, 4);
	if (memcmp(b, "LCG1", 4) || nf > 16)
		goto bad;
	for (uint32_t i = 0; i < nf; i++) {
		uint16_t px, n;
		uint32_t nbits;
		if (pos + 8 > (uint32_t)size)
			goto bad;
		memcpy(&px, b + pos, 2);
		memcpy(&n, b + pos + 2, 2);
		memcpy(&nbits, b + pos + 4, 4);
		const struct lc_glyph *g = (const struct lc_glyph *)(b + pos + 8);
		const uint8_t *bits = b + pos + 8 + 20u * n;
		if (nbits > (uint32_t)size || pos + 8 + 20u * n + nbits > (uint32_t)size)
			goto bad;
		for (int k = 0; k < n; k++)
			if ((k && g[k].cp <= g[k - 1].cp) || g[k].off + (uint32_t)g[k].w * g[k].h > nbits)
				goto bad;
		for (int k = 0; k < 6; k++)
			if (fonts[k]->size == px) {
				fonts[k]->xn = n;
				fonts[k]->xg = g;
				fonts[k]->xbits = bits;
			}
		pos = (pos + 8 + 20u * n + nbits + 3) & ~3u;
	}
	return 0;
bad:
	for (int k = 0; k < 6; k++)
		fonts[k]->xn = 0;
	free(b);
	return -1;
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

static void glyph_draw(const struct lc_glyph *g, const uint8_t *bits, int gx, int gy, uint32_t c, unsigned a)
{
	const uint8_t *bm = bits + g->off;
	for (int j = 0; j < g->h; j++) {
		int yy = gy + j;
		if (yy < cy0 || yy >= cy1)
			continue;
		uint32_t *row = buf + yy * SW;
		for (int i = 0; i < g->w; i++) {
			int xx = gx + i;
			unsigned cov = bm[j * g->w + i];
			if (!cov || xx < cx0 || xx >= cx1)
				continue;
			unsigned aa = div255(cov * a + 127);
			row[xx] = aa >= 255 ? c : mix(row[xx], c, aa);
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

/* the same, right to left: the key cap ends at rx, the label is left of it; returns the x before it */
int chip_r(int rx, int y, const char *key, const char *label, const struct lc_font *lf)
{
	int w = text_w(&f16, key) + 18, x = rx - w;
	round_frame(x, y - 21, w, 28, 7, 2, C_MUTE, 210);
	text_c(&f16, x + w / 2, y - 1, key, C_TEXT);
	x -= 9 + text_w(lf, label);
	text(lf, x, y, label, C_MUTE, 255);
	return x - 24;
}

int chips_w(const char *const *kl, int n, const struct lc_font *lf)
{
	int w = 0;
	for (int i = 0; i < n; i++)
		w += text_w(&f16, kl[2 * i]) + 18 + 9 + text_w(lf, kl[2 * i + 1]) + 24;
	return w - 24;
}

/* n key hints {key, label} in a row from x (from x to the left when rtl): labels in f20, in f16
 * when that row would be wider than maxw. Returns where the row ended. */
int chips(int x, int y, int maxw, const char *const *kl, int n, int rtl)
{
	const struct lc_font *lf = &f20;
	if (chips_w(kl, n, lf) > maxw) {
		lf = &f16;
		fit_note(chips_w(kl, n, lf) > maxw ? "key hints too wide" : "key hints smaller", kl[1]);
	}
	for (int i = 0; i < n; i++)
		x = rtl ? chip_r(x, y, kl[2 * i], kl[2 * i + 1], lf) : chip_f(x, y, kl[2 * i], kl[2 * i + 1], lf);
	return x;
}
