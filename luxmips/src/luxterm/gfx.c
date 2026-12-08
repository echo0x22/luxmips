/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxTerm drawing: everything goes straight into the (cached) framebuffer, opaque, over a
 * background that can be re-created for any rectangle (bg_row): the Ashen Ember fill with the soft
 * light of the pane screens, or the waiting screen's pre-rendered soft light upscaled 2x.
 *
 * Primitives take the generator's coordinates in 1/16 px and reproduce how Pillow draws them at
 * 3x supersampling (strokes inside ellipse and box outlines, a 1/6 px offset of every shape),
 * with an analytic one-pixel coverage ramp instead of supersampling.
 *
 * Terminal cells (design 9.6.7): a cell is written in one pass, glyph coverage mixed between its
 * background (the scene, or its own colour) and its foreground; nothing is read back. Box
 * drawing, block elements and braille are drawn per cell so they join across cells. */
#include <stdio.h>
#include <string.h>
#include "lt.h"

const uint32_t AE_N[8] = { RGB(74, 80, 86), RGB(200, 51, 41), RGB(78, 178, 56), RGB(220, 183, 72), RGB(91, 128, 186), RGB(180, 117, 201), RGB(78, 171, 179), RGB(190, 184, 176) };
const uint32_t AE_I[8] = { RGB(112, 118, 124), RGB(236, 75, 60), RGB(123, 193, 93), RGB(233, 186, 99), RGB(118, 161, 201), RGB(196, 145, 216), RGB(112, 194, 185), RGB(223, 216, 207) };
const uint32_t AE_F[8] = { RGB(92, 98, 104), RGB(199, 72, 50), RGB(107, 163, 77), RGB(203, 159, 79), RGB(93, 132, 169), RGB(166, 120, 184), RGB(88, 163, 156), RGB(172, 167, 160) };

uint32_t *fbrow[SH];
struct rect clip = { 0, 0, SW, SH };
int touch_y0 = SH, touch_y1;
int touch_guard_y = SH, touch_guard_hit;
struct rect ovl[4];
int novl;

void clip_set(int x0, int y0, int x1, int y1)
{
	clip.x0 = x0 < 0 ? 0 : x0; clip.y0 = y0 < 0 ? 0 : y0;
	clip.x1 = x1 > SW ? SW : x1; clip.y1 = y1 > SH ? SH : y1;
}

void clip_all(void) { clip_set(0, 0, SW, SH); }

static int cl16(int v) { return v < 0 ? 0 : v > 16 ? 16 : v; }
static int imax(int a, int b) { return a > b ? a : b; }
static int imin(int a, int b) { return a < b ? a : b; }
#define OFF	3		/* Pillow at 3x: shapes sit 1/6 px right of and below their coordinates */
#define WQ(w)	((((w) * 3 + 8) / 16) * 16 / 3)	/* stroke width as Pillow rounds it at 3x, 1/16 px */

static void put16(int x, int y, uint32_t c, int a, int cov16)
{
	if (cov16 > 0 && x >= clip.x0 && x < clip.x1 && y >= clip.y0 && y < clip.y1)
		pix(x, y, c, (unsigned)(a * cov16 + 8) >> 4);
}

void p_fill(int x0, int y0, int x1, int y1, uint32_t c)
{
	int x, y;

	x0 = imax(x0, clip.x0); y0 = imax(y0, clip.y0); x1 = imin(x1, clip.x1); y1 = imin(y1, clip.y1);
	for (y = y0; y < y1; y++) {
		uint32_t *d = fbrow[y];

		for (x = x0; x < x1; x++)
			d[x] = c;
	}
	if (y1 > y0)
		touch(y0, y1);
}

void p_disc(int cx, int cy, int r, uint32_t c, int a)
{
	int R = r + OFF, X = cx + OFF, Y = cy + OFF, x, y;
	int x0 = (X - R) / 16 - 1, x1 = (X + R) / 16 + 2, y0 = (Y - R) / 16 - 1, y1 = (Y + R) / 16 + 2;

	if (!clip_hits(x0, y0, x1, y1))
		return;
	for (y = y0; y < y1; y++)
		for (x = x0; x < x1; x++) {
			int dx = x * 16 + 8 - X, dy = y * 16 + 8 - Y;

			put16(x, y, c, a, cl16(R + 8 - (int)isqrt((uint32_t)(dx * dx + dy * dy))));
		}
	touch(y0, y1);
}

void p_ring(int cx, int cy, int r, int w, uint32_t c, int a)
{
	int Ro = r + OFF, Ri = Ro - WQ(w), X = cx + OFF, Y = cy + OFF, x, y;
	int x0 = (X - Ro) / 16 - 1, x1 = (X + Ro) / 16 + 2, y0 = (Y - Ro) / 16 - 1, y1 = (Y + Ro) / 16 + 2;

	if (!clip_hits(x0, y0, x1, y1))
		return;
	for (y = y0; y < y1; y++)
		for (x = x0; x < x1; x++) {
			int dx = x * 16 + 8 - X, dy = y * 16 + 8 - Y, d = (int)isqrt((uint32_t)(dx * dx + dy * dy));

			put16(x, y, c, a, cl16(Ro + 8 - d) - cl16(Ri + 8 - d));
		}
	touch(y0, y1);
}

/* horizontal stroke from xa to xb at y, width w; caps: round ends (the generator's line()) */
void p_hline(int xa, int xb, int y, int w, int caps, uint32_t c, int a)
{
	int h = WQ(w) / 2, Y = y + OFF, x, yy;
	int A = xa + OFF, B = xb + OFF, L = xa, R = xb + 5;
	int x0 = (imin(A, L) - h) / 16 - 1, x1 = (imax(B, R) + h) / 16 + 2, y0 = (Y - h) / 16 - 1, y1 = (Y + h) / 16 + 2;

	if (xb < xa || !clip_hits(x0, y0, x1, y1))
		return;
	for (yy = y0; yy < y1; yy++) {
		int dy = yy * 16 + 8 - Y, cy;

		if (dy < 0) dy = -dy;
		cy = cl16(h + 8 - dy);
		for (x = x0; x < x1; x++) {
			int px = x * 16 + 8, cov;

			if (caps) {
				int dx = px < A ? A - px : px > B ? px - B : 0;

				cov = dx ? cl16(h + 8 - (int)isqrt((uint32_t)(dx * dx + dy * dy))) : cy;
			} else {
				int ov = imin(x * 16 + 16, R) - imax(x * 16, L);	/* horizontal overlap, 1/16 px */

				cov = ov <= 0 ? 0 : cy * imin(ov, 16) / 16;
			}
			put16(x, yy, c, a, cov);
		}
	}
	touch(y0, y1);
}

/* Pillow's rounded_rectangle over [x0, x1] x [y0, y1] (both ends included at 3x), stroke inside */
void p_rrect(int x0, int y0, int x1, int y1, int rad, int w, uint32_t c, int a)
{
	int L = x0, R = x1 + 5, T = y0, B = y1 + 5, wq = w ? WQ(w) : 0;
	int cx2 = L + R, cy2 = T + B, hx2 = R - L, hy2 = B - T, x, y;
	int px0 = L / 16 - 1, px1 = R / 16 + 2, py0 = T / 16 - 1, py1 = B / 16 + 2;
	int m = rad + wq + 24, ix0 = (L + m + 15) / 16, ix1 = (R - m) / 16;	/* columns well inside */

	if (!clip_hits(px0, py0, px1, py1))
		return;
	for (y = imax(py0, clip.y0); y < imin(py1, clip.y1); y++) {
		int py = y * 16 + 8, qy = (py * 2 > cy2 ? py * 2 - cy2 : cy2 - py * 2) - (hy2 - 2 * rad);
		int rowin = py - T >= m && B - py >= m;

		for (x = imax(px0, clip.x0); x < imin(px1, clip.x1); x++) {
			int px = x * 16 + 8, qx, ox, oy, d, cov;

			if (rowin && x >= ix0 && x < ix1) {
				if (!w) {
					uint32_t *row = fbrow[y];

					if (a >= 255)
						for (; x < imin(ix1, clip.x1); x++)
							row[x] = c;
					else
						for (; x < imin(ix1, clip.x1); x++)
							pix(x, y, c, (unsigned)a);
				}
				x = imin(ix1, clip.x1) - 1;
				continue;
			}
			qx = (px * 2 > cx2 ? px * 2 - cx2 : cx2 - px * 2) - (hx2 - 2 * rad);
			if (x >= ix0 && x < ix1) {
				/* a row near the top or bottom, between the corners: there qx <= 2 rad - 2 m - 16
				 * < qy, so d (below) is the same for every column up to ix1: computed once */
				int e = imin(ix1, clip.x1);

				d = ((qy > 0 ? qy : 0) + imin(qy, 0)) / 2 - rad;	/* ox = 0, max(qx, qy) = qy */
				cov = cl16(8 - d);
				if (w)
					cov -= cl16(8 - d - wq);
				if (cov > 0) {
					unsigned al = (unsigned)(a * cov + 8) >> 4;
					uint32_t *row = fbrow[y];

					if (al >= 255)
						for (; x < e; x++)
							row[x] = c;
					else
						for (; x < e; x++)
							pix(x, y, c, al);
				}
				x = e - 1;
				continue;
			}
			ox = qx > 0 ? qx : 0; oy = qy > 0 ? qy : 0;	/* the root only in the corners: isqrt(v * v) = v */
			d = ((ox && oy ? (int)isqrt((uint32_t)(ox * ox + oy * oy)) : ox + oy) + imin(imax(qx, qy), 0)) / 2 - rad;
			cov = cl16(8 - d);
			if (w)
				cov -= cl16(8 - d - wq);
			put16(x, y, c, a, cov);
		}
	}
	touch(imax(py0, 0), imin(py1, SH));
}

/* the pixels p_rrect() and p_disc() may write (their loops' bounds) */
struct rect rrect_box(int x0, int y0, int x1, int y1)
{
	return (struct rect){ x0 / 16 - 1, y0 / 16 - 1, (x1 + 5) / 16 + 2, (y1 + 5) / 16 + 2 };
}

struct rect disc_box(int cx, int cy, int r)
{
	int R = r + OFF, X = cx + OFF, Y = cy + OFF;

	return (struct rect){ (X - R) / 16 - 1, (Y - R) / 16 - 1, (X + R) / 16 + 2, (Y + R) / 16 + 2 };
}

void p_mask(const uint8_t *m, int w, int h, int x, int y, uint32_t c, int a)
{
	int i, j;

	if (!clip_hits(x, y, x + w, y + h))
		return;
	for (j = imax(0, clip.y0 - y); j < h && y + j < clip.y1; j++)
		for (i = imax(0, clip.x0 - x); i < w && x + i < clip.x1; i++)
			if (m[j * w + i])
				pix(x + i, y + j, c, mul255(m[j * w + i], (unsigned)a));
	touch(imax(y, 0), imin(y + h, SH));
}

void p_lightpath(int xa, int xb, int y, int a)
{
	p_hline(xa, xb, y, F(11), 1, C_BEAM, (a * 14 + 128) >> 8);	/* .055 */
	p_hline(xa, xb, y, F(6), 1, C_BEAM, (a * 33 + 128) >> 8);	/* .13 */
	p_hline(xa, xb, y, F(2.2), 1, C_BEAM, a);
}

/* light rising from a lit line: vertical ramp (the generator's linspace ** 1.7), soft ends */
void p_plate(int x0, int y0, int x1, int y1, uint32_t c, int amax, int fade)
{
	int h = y1 - y0, w = x1 - x0, x, y;

	if (!clip_hits(x0, y0, x1, y1))
		return;
	for (y = imax(y0, clip.y0); y < imin(y1, clip.y1); y++) {
		unsigned v = PLATE_V[(y - y0) * 40 / h];

		for (x = imax(x0, clip.x0); x < imin(x1, clip.x1); x++) {
			int i = x - x0, e = imin(imin(i, w - i), fade);
			unsigned al = (unsigned)amax * v / 255 * (unsigned)e / (unsigned)fade;

			pix(x, y, c, al);
		}
	}
	touch(imax(y0, 0), imin(y1, SH));
}

/* ---------------------------------------------------------------- text */
uint32_t utf8_next(const char **ps)
{
	const uint8_t *s = (const uint8_t *)*ps;
	uint32_t c = *s++;
	int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;

	if (n)
		c &= 0x3F >> n;
	while (n-- && (*s & 0xC0) == 0x80)
		c = c << 6 | (*s++ & 0x3F);
	*ps = (const char *)s;
	return c;
}

static int kern(const struct uifont *f, int a, int b)
{
	uint32_t key = (uint32_t)a << 16 | (uint32_t)b;
	int lo = 0, hi = f->nk - 1;

	while (lo <= hi) {
		int m = (lo + hi) / 2;
		uint32_t k = (uint32_t)f->k[m].a << 16 | f->k[m].b;

		if (k == key) return f->k[m].k;
		if (k < key) lo = m + 1; else hi = m - 1;
	}
	return 0;
}

/* draw 0: measure; 1: draw; 2: only grow *box by each glyph's mask (what drawing would write) */
static int run(const struct uifont *f, int x, int y, const char *s, uint32_t c, int a, int track16, int draw, struct rect *box)
{
	int pen = x * 64, prev = -1, first = 1;

	while (*s) {
		int idx;
		uint32_t cp = utf8_next(&s);
		const struct uiglyph *g = ui_glyph(f, cp, &idx);

		if (!g)
			continue;
		if (!first)
			pen += track16 * 4;
		if (prev >= 0 && f->nk && !track16)
			pen += kern(f, prev, idx);
		if (draw && g->w) {
			int ox = (pen + 32) >> 6;

			if (draw == 2) {
				box->x0 = imin(box->x0, ox + g->left); box->y0 = imin(box->y0, y + g->top);
				box->x1 = imax(box->x1, ox + g->left + g->w); box->y1 = imax(box->y1, y + g->top + g->h);
			} else
				p_mask(f->base + g->off, g->w, g->h, ox + g->left, y + g->top, c, a);
		}
		pen += g->adv;
		prev = idx;
		first = 0;
	}
	return (pen - x * 64 + 32) >> 6;
}

int text_w(const struct uifont *f, const char *s, int track16) { return run(f, 0, 0, s, 0, 0, track16, 0, NULL); }
int text(const struct uifont *f, int x, int y, const char *s, uint32_t c, int a, int track16) { return run(f, x, y, s, c, a, track16, 1, NULL); }

struct rect text_box(const struct uifont *f, int x, int y, const char *s)
{
	struct rect b = { SW * 4, SH * 4, -SW * 4, -SH * 4 };	/* empty: no ink */

	run(f, x, y, s, 0, 0, 0, 2, &b);
	return b;
}

int text_r(const struct uifont *f, int xr, int y, const char *s, uint32_t c, int a, int track16)
{
	int w = text_w(f, s, track16);

	run(f, xr - w, y, s, c, a, track16, 1, NULL);
	return w;
}

int text_ink_l(const struct uifont *f, const char *s)
{
	const struct uiglyph *g;

	if (!*s)
		return 0;
	g = ui_glyph(f, utf8_next(&s), NULL);
	return g ? g->left : 0;
}

/* s cut with an ellipsis at the front to fit maxw (the end of an address is what tells them apart) */
int text_fit(const struct uifont *f, const char *s, int maxw, char *out, size_t cap)
{
	const char *t = s;

	if (!cap)
		return 0;
	snprintf(out, cap, "%s", s);
	if (text_w(f, out, 0) <= maxw)
		return 0;
	while (*t) {
		utf8_next(&t);
		snprintf(out, cap, "\xe2\x80\xa6%s", t);
		if (text_w(f, out, 0) <= maxw)
			return 1;
	}
	return 1;
}

/* ---------------------------------------------------------------- background */
static int bg_kind = BG_FLAT, bg_gen = 1, row_gen, row_y = -1, row_x0, row_x1;
static int nf_lo, nf_hi;		/* the part of rowbuf that differs from the flat fill */
static struct softbox boxes[4];
static int nboxes;
static uint16_t hprof[4][SW];		/* each box's horizontal profile (12 bit), fixed per layout */
static uint32_t flatrow[SW], rowbuf[SW];
static int acc[3][SW];
static const uint8_t bayer16[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };

static int ramp(const uint16_t *r, int d) { return d < -128 ? 0 : d > 127 ? 4096 : r[d + 128]; }

void bg_set(int kind, const struct softbox *b, int n)
{
	int x;

	bg_kind = kind;
	nboxes = n > 4 ? 4 : n;
	if (nboxes)
		memcpy(boxes, b, sizeof(*b) * (size_t)nboxes);
	for (n = 0; n < nboxes; n++)
		for (x = 0; x < SW; x++)
			hprof[n][x] = (uint16_t)(ramp(boxes[n].ramp, x - boxes[n].x0) - ramp(boxes[n].ramp, x - boxes[n].x1));
	for (x = 0; x < SW; x++)
		flatrow[x] = AE_BG;
	bg_gen++;
}


/* the soft picture upscaled 2x (bilinear, 1/4 3/4 weights) with an ordered dither; only the
 * columns x0..x1 of rowbuf are computed */
static const uint32_t *row_wait(int y, int x0, int x1)
{
	static uint32_t trb[640 + 2], tg[640 + 2];
	int j = y >> 1, ja, jb, wa, wb, i, x, i0 = imax(0, x0 / 2 - 1), i1 = imin(SOFT_W, x1 / 2 + 2);
	const uint8_t *A, *Bp;
	const uint8_t *bay = bayer16[y & 3];

	if (y & 1) { ja = j; jb = j + 1; wa = 3; wb = 1; }
	else { ja = j - 1; jb = j; wa = 1; wb = 3; }
	ja = imax(0, imin(SOFT_H - 1, ja)); jb = imax(0, imin(SOFT_H - 1, jb));
	A = SOFT + (size_t)ja * SOFT_W * 3; Bp = SOFT + (size_t)jb * SOFT_W * 3;
	for (i = i0; i < i1; i++) {		/* vertical 1/4 3/4, lanes of 16 bit (max 1020) */
		const uint8_t *p = A + i * 3, *q = Bp + i * 3;

		trb[i + 1] = (uint32_t)wa * ((uint32_t)p[0] << 16 | p[2]) + (uint32_t)wb * ((uint32_t)q[0] << 16 | q[2]);
		tg[i + 1] = (uint32_t)(wa * p[1] + wb * q[1]);
	}
	trb[0] = trb[1]; tg[0] = tg[1];
	trb[SOFT_W + 1] = trb[SOFT_W]; tg[SOFT_W + 1] = tg[SOFT_W];
	for (x = x0; x < x1; x++) {		/* horizontal 1/4 3/4 (max 4080), dither, >> 4 */
		int s = (x >> 1) + 1;
		uint32_t d = bay[x & 3], rb, g;

		if (x & 1) {
			rb = 3 * trb[s] + trb[s + 1];
			g = 3 * tg[s] + tg[s + 1];
		} else {
			rb = trb[s - 1] + 3 * trb[s];
			g = tg[s - 1] + 3 * tg[s];
		}
		rb = ((rb + (d << 16 | d)) >> 4) & 0x00FF00FFu;
		rowbuf[x] = 0xFF000000u | rb | ((g + d) >> 4) << 8;
	}
	return rowbuf;
}

static const uint32_t *row_panes(int y)
{
	int i, x, lo = SW, hi = 0, v[4];

	for (i = 0; i < nboxes; i++) {		/* each box's vertical share, and the columns touched */
		const struct softbox *b = &boxes[i];

		v[i] = ramp(b->ramp, y - b->y0) - ramp(b->ramp, y - b->y1);
		if (b->ycut && y >= b->ycut - 10)	/* fades out over 10 px above the cut */
			v[i] = y >= b->ycut ? 0 : v[i] * (b->ycut - y) / 10;
		if (v[i] > 0) {
			lo = imin(lo, imax(0, b->x0 - 128));
			hi = imax(hi, imin(SW, b->x1 + 128));
		}
	}
	if (hi <= lo)
		return flatrow;
	for (x = lo; x < hi; x++)
		acc[0][x] = acc[1][x] = acc[2][x] = 0;
	for (i = 0; i < nboxes; i++) {
		const struct softbox *b = &boxes[i];

		if (v[i] <= 0)
			continue;
		for (x = imax(0, b->x0 - 128); x < imin(SW, b->x1 + 128); x++) {
			int vh = v[i] * hprof[i][x] >> 12;

			acc[0][x] += b->r * vh; acc[1][x] += b->g * vh; acc[2][x] += b->b * vh;
		}
	}
	nf_lo = lo; nf_hi = hi;
	memcpy(rowbuf, flatrow, sizeof(rowbuf));
	for (x = lo; x < hi; x++) {
		int d = bayer16[y & 3][x & 3] << 16 | 1 << 15;
		int r = 12 + ((acc[0][x] + d) >> 20), g = 14 + ((acc[1][x] + d) >> 20), bl = 16 + ((acc[2][x] + d) >> 20);

		rowbuf[x] = RGB(imin(r, 255), imin(g, 255), imin(bl, 255));
	}
	return rowbuf;
}

static const uint32_t *bg_span(int y, int x0, int x1)
{
	if (bg_kind == BG_FLAT)
		return flatrow;
	if (y == row_y && row_gen == bg_gen && x0 >= row_x0 && x1 <= row_x1)
		return rowbuf;
	if (bg_kind == BG_PANES) {
		const uint32_t *r = row_panes(y);

		if (r == flatrow)
			return r;
		row_x0 = 0; row_x1 = SW;
	} else {
		row_wait(y, x0, x1);
		row_x0 = x0; row_x1 = x1;
	}
	row_y = y;
	row_gen = bg_gen;
	return rowbuf;
}

const uint32_t *bg_row(int y) { return bg_span(y, 0, SW); }

void bg_fill(int x0, int y0, int x1, int y1)
{
	int y;

	x0 = imax(x0, clip.x0); y0 = imax(y0, clip.y0); x1 = imin(x1, clip.x1); y1 = imin(y1, clip.y1);
	for (y = y0; y < y1; y++)
		memcpy(fbrow[y] + x0, bg_span(y, x0, x1) + x0, sizeof(uint32_t) * (size_t)(x1 - x0));
	if (y1 > y0)
		touch(y0, y1);
}

/* the background everywhere in the clip except the given rectangles (cell grids that are about
 * to be painted completely anyway) */
void bg_fill_except(const struct rect *h, int n)
{
	int y, i, j;
	struct rect s[8];

	n = n > 8 ? 8 : n;
	memcpy(s, h, sizeof(*h) * (size_t)n);
	for (i = 1; i < n; i++)				/* by x0 */
		for (j = i; j > 0 && s[j].x0 < s[j - 1].x0; j--) {
			struct rect t = s[j];

			s[j] = s[j - 1]; s[j - 1] = t;
		}
	for (y = clip.y0; y < clip.y1; y++) {
		const uint32_t *b = bg_span(y, clip.x0, clip.x1);
		int x = clip.x0;

		for (i = 0; i <= n; i++) {
			int e = clip.x1;

			if (i < n) {
				if (y < s[i].y0 || y >= s[i].y1)
					continue;
				e = imax(x, imin(s[i].x0, clip.x1));
			}
			if (e > x)
				memcpy(fbrow[y] + x, b + x, sizeof(uint32_t) * (size_t)(e - x));
			if (i < n)
				x = imax(x, imin(s[i].x1, clip.x1));
		}
	}
	if (clip.y1 > clip.y0)
		touch(clip.y0, clip.y1);
}

/* ---------------------------------------------------------------- terminal cells */
static const char box_arms[128][5] = {
	"1100", "2200", "0011", "0022", "1100", "2200", "0011", "0022", "1100", "2200", "0011", "0022", "0101", "0201", "0102", "0202",
	"1001", "2001", "1002", "2002", "0110", "0210", "0120", "0220", "1010", "2010", "1020", "2020", "0111", "0211", "0121", "0112",
	"0122", "0221", "0212", "0222", "1011", "2011", "1021", "1012", "1022", "2021", "2012", "2022", "1101", "2101", "1201", "2201",
	"1102", "2102", "1202", "2202", "1110", "2110", "1210", "2210", "1120", "2120", "1220", "2220", "1111", "2111", "1211", "2211",
	"1121", "1112", "1122", "2121", "1221", "2112", "1212", "2221", "2212", "2122", "1222", "2222", "1100", "2200", "0011", "0022",
	"3300", "0033", "0301", "0103", "0303", "3001", "1003", "3003", "0310", "0130", "0330", "3010", "1030", "3030", "0311", "0133",
	"0333", "3011", "1033", "3033", "3301", "1103", "3303", "3310", "1130", "3330", "3311", "1133", "3333", "0101", "1001", "1010",
	"0110", "0000", "0000", "0000", "1000", "0010", "0100", "0001", "2000", "0020", "0200", "0002", "1200", "0012", "2100", "0021",
};

static void sfill(uint8_t *m, int cw, int ch, int x0, int y0, int x1, int y1, uint8_t v)
{
	int x, y;

	x0 = imax(x0, 0); y0 = imax(y0, 0); x1 = imin(x1, cw); y1 = imin(y1, ch);
	for (y = y0; y < y1; y++)
		for (x = x0; x < x1; x++)
			m[y * cw + x] = v;
}

/* procedural glyphs: 1 drawn, 0 not ours */
static int proc_glyph(uint32_t cp, uint8_t *m, int cw, int ch, int base)
{
	int t1 = (cw * 3 + 10) / 20, t2 = t1 + 2, mx = cw / 2, my = ch / 2;

	memset(m, 0, (size_t)(cw * ch));
	if (cp >= 0x2500 && cp <= 0x257F) {
		const char *a = box_arms[cp - 0x2500];
		int L = a[0] - '0', R = a[1] - '0', U = a[2] - '0', D = a[3] - '0';	/* per arm: 0 none, 1 light, 2 heavy, 3 double */
		int th = imax(L == 2 || R == 2 ? t2 : t1, 1), tv = imax(U == 2 || D == 2 ? t2 : t1, 1);
		int hx0 = mx - tv / 2, hx1 = hx0 + tv, vy0 = my - th / 2, vy1 = vy0 + th;

		if (cp >= 0x2571 && cp <= 0x2573) {			/* diagonals */
			int x, y, len = (int)isqrt((uint32_t)(cw * cw + ch * ch) * 256);

			for (y = 0; y < ch; y++)
				for (x = 0; x < cw; x++) {
					int px = x * 16 + 8, py = y * 16 + 8, best = 255;
					int d1 = (px * ch - py * cw) * 16 / len, d2 = ((cw * 16 - px) * ch - py * cw) * 16 / len;

					if (d1 < 0) d1 = -d1;
					if (d2 < 0) d2 = -d2;
					if (cp == 0x2572 || cp == 0x2573) best = imin(best, d1);
					if (cp == 0x2571 || cp == 0x2573) best = imin(best, d2);
					m[y * cw + x] = (uint8_t)(cl16(t1 * 8 + 8 - best) * 255 / 16);
				}
			return 1;
		}
		/* arms reach across the centre square so that corners and crossings close */
		if (L == 3 || R == 3 || U == 3 || D == 3) {		/* double lines: two thin strokes */
			int g = imax(1, t1 / 2 + 1);

			if (L == 3) { sfill(m, cw, ch, 0, my - g - 1, mx + g + 1, my - g, 255); sfill(m, cw, ch, 0, my + g, mx + g + 1, my + g + 1, 255); }
			if (R == 3) { sfill(m, cw, ch, mx - g, my - g - 1, cw, my - g, 255); sfill(m, cw, ch, mx - g, my + g, cw, my + g + 1, 255); }
			if (U == 3) { sfill(m, cw, ch, mx - g - 1, 0, mx - g, my + g + 1, 255); sfill(m, cw, ch, mx + g, 0, mx + g + 1, my + g + 1, 255); }
			if (D == 3) { sfill(m, cw, ch, mx - g - 1, my - g, mx - g, ch, 255); sfill(m, cw, ch, mx + g, my - g, mx + g + 1, ch, 255); }
		}
		if (L == 1 || L == 2) sfill(m, cw, ch, 0, my - (L == 2 ? t2 : t1) / 2, hx1, my - (L == 2 ? t2 : t1) / 2 + (L == 2 ? t2 : t1), 255);
		if (R == 1 || R == 2) sfill(m, cw, ch, hx0, my - (R == 2 ? t2 : t1) / 2, cw, my - (R == 2 ? t2 : t1) / 2 + (R == 2 ? t2 : t1), 255);
		if (U == 1 || U == 2) sfill(m, cw, ch, mx - (U == 2 ? t2 : t1) / 2, 0, mx - (U == 2 ? t2 : t1) / 2 + (U == 2 ? t2 : t1), vy1, 255);
		if (D == 1 || D == 2) sfill(m, cw, ch, mx - (D == 2 ? t2 : t1) / 2, vy0, mx - (D == 2 ? t2 : t1) / 2 + (D == 2 ? t2 : t1), ch, 255);
		return 1;
	}
	if (cp >= 0x2580 && cp <= 0x259F) {
		int q = cp - 0x2580;

		if (q == 0) sfill(m, cw, ch, 0, 0, cw, ch / 2, 255);
		else if (q <= 8) sfill(m, cw, ch, 0, ch - ch * q / 8, cw, ch, 255);
		else if (q <= 15) sfill(m, cw, ch, 0, 0, cw * (16 - q) / 8, ch, 255);
		else if (q == 16) sfill(m, cw, ch, cw / 2, 0, cw, ch, 255);
		else if (q <= 19) sfill(m, cw, ch, 0, 0, cw, ch, (uint8_t)(64 * (q - 16)));
		else if (q == 20) sfill(m, cw, ch, 0, 0, cw, ch / 8, 255);
		else if (q == 21) sfill(m, cw, ch, cw - cw / 8, 0, cw, ch, 255);
		else {
			static const uint8_t quad[10] = { 4, 8, 1, 13, 9, 7, 11, 2, 6, 14 };	/* UL 1, UR 2, LL 4, LR 8 */
			int b = quad[q - 22];

			if (b & 1) sfill(m, cw, ch, 0, 0, cw / 2, ch / 2, 255);
			if (b & 2) sfill(m, cw, ch, cw / 2, 0, cw, ch / 2, 255);
			if (b & 4) sfill(m, cw, ch, 0, ch / 2, cw / 2, ch, 255);
			if (b & 8) sfill(m, cw, ch, cw / 2, ch / 2, cw, ch, 255);
		}
		return 1;
	}
	if (cp >= 0x2800 && cp <= 0x28FF) {			/* braille */
		static const uint8_t bit[8][2] = { { 0, 0 }, { 0, 1 }, { 0, 2 }, { 1, 0 }, { 1, 1 }, { 1, 2 }, { 0, 3 }, { 1, 3 } };
		int d = imax(2, cw / 4), i;

		for (i = 0; i < 8; i++)
			if ((cp - 0x2800) >> i & 1) {
				int x = cw * (1 + 2 * bit[i][0]) / 4 - d / 2, y = ch * (1 + 2 * bit[i][1]) / 8 - d / 2;

				sfill(m, cw, ch, x, y, x + d, y + d, 255);
			}
		return 1;
	}
	if (cp == 0xFFFE) {					/* tofu: a character we have no glyph for */
		int top = base - ch * 11 / 20;

		sfill(m, cw, ch, 2, top, cw - 2, top + 1, 200); sfill(m, cw, ch, 2, base - 1, cw - 2, base, 200);
		sfill(m, cw, ch, 2, top, 3, base, 200); sfill(m, cw, ch, cw - 3, top, cw - 2, base, 200);
		return 1;
	}
	return 0;
}

static struct cell dcell(const struct view *v, struct emu *e, int r, int c)
{
	struct cell z = { ' ', COL_DEF, COL_DEF, 0, 0 };
	int er = v->r0 + r;

	if (e && er < e->rows && c < e->cols) {
		z = emu_line(e, er)[c];
		z.ex = 0;
		if (v->cursor && e->cursor_on && er == e->cy && c == e->cx)
			z.ex = (uint8_t)v->cursor;
	}
	return z;
}

void view_invalidate(struct view *v)
{
	int i;

	for (i = 0; i < v->cols * v->rows; i++)
		v->shadow[i].ch = 0xFFFFFFFFu;
}

void view_invalidate_rect(struct view *v, int x0, int y0, int x1, int y1)
{
	int r, c;

	for (r = 0; r < v->rows; r++) {
		int cy = v->gy + r * v->ch;

		if (cy + v->ch <= y0 || cy >= y1)
			continue;
		for (c = 0; c < v->cols; c++) {
			int cx = v->gx + c * v->cw;

			if (cx + v->cw > x0 && cx < x1)
				v->shadow[r * v->cols + c].ch = 0xFFFFFFFFu;
		}
	}
}

/* dcell() compared with the shadow for a whole row: the row, its width and the cursor column
 * looked up once, fields compared in place (a memcmp per cell was ~90 % of the instructions of
 * a paint that shows one typed character) */
static int cell_ne(const struct cell *a, int ex, const struct cell *b)
{
	return a->ch != b->ch || a->fg != b->fg || a->bg != b->bg || a->at != b->at || ex != b->ex;
}

int view_row_diff(struct view *v, struct emu *e, int r, int *c0, int *c1)
{
	static const struct cell blank = { ' ', COL_DEF, COL_DEF, 0, 0 };
	const struct cell *line = NULL;
	struct cell *s = v->shadow + r * v->cols;
	int c, a = -1, b = -1, er = v->r0 + r, n = 0, cc = -1;

	if (e && er < e->rows) {
		line = emu_line(e, er);
		n = imin(e->cols, v->cols);
		if (v->cursor && e->cursor_on && er == e->cy && e->cx < n)
			cc = e->cx;
	}
	for (c = 0; c < v->cols; c++) {
		if (cell_ne(c < n ? &line[c] : &blank, c == cc ? v->cursor : 0, &s[c])) {
			if (a < 0) a = c;
			b = c;
		}
	}
	*c0 = a; *c1 = b + 1;
	return a >= 0;
}

static int under_overlay(int x0, int y0, int x1, int y1)
{
	int i;

	for (i = 0; i < novl; i++)
		if (x0 < ovl[i].x1 && x1 > ovl[i].x0 && y0 < ovl[i].y1 && y1 > ovl[i].y0)
			return 1;
	return 0;
}

static uint32_t fgcol(int fg, int at)
{
	if (fg == COL_DEF)
		return at & AT_FAINT ? AE_FGF : at & AT_BOLD ? AE_FGI : AE_FG;
	if (fg < 8)
		return at & AT_FAINT ? AE_F[fg] : at & AT_BOLD ? AE_I[fg] : AE_N[fg];
	return AE_I[fg - 8];
}

#define MAXC	96
static uint8_t scratch[MAXC][16 * 28];

/* a cell's 17 shades between its background and its colour: a pixel is one table lookup
 * (coverage in 1/16 steps; the atlases are 8 bit, the difference is invisible on the wall) */
struct lut { uint32_t fg, bg, c[17]; };
static struct lut luts[64];

static const uint32_t *lut_for(uint32_t fg, uint32_t bg)
{
	struct lut *l = &luts[((fg * 2654435761u) ^ (bg * 40503u)) >> 26];
	int j;

	if (l->fg != fg || l->bg != bg || !l->c[16]) {
		for (j = 0; j <= 16; j++)
			l->c[j] = blend(bg, fg, (unsigned)j * 16);
		l->fg = fg;
		l->bg = bg;
	}
	return l->c;
}

void view_paint_row(struct view *v, struct emu *e, int r, int c0, int c1)
{
	const uint8_t *cov[MAXC];
	const uint32_t *lut[MAXC];
	uint32_t fg[MAXC], bgc[MAXC];
	uint8_t hasbg[MAXC], skip[MAXC], hollow[MAXC];
	int cw = v->cw, ch = v->ch, n = c1 - c0, k, py, i;
	int y0 = v->gy + r * ch, fadex = v->fade ? v->gx + (v->cols - v->fade) * cw : SW, fadew = v->fade * cw;
	const struct tatlas *A = v->atl;

	if (n <= 0)
		return;
	if (n > MAXC) n = MAXC;
	for (k = 0; k < n; k++) {
		int c = c0 + k, gi, at;
		struct cell d = dcell(v, e, r, c);
		uint32_t cp = d.ch;

		skip[k] = (uint8_t)under_overlay(v->gx + c * cw, y0, v->gx + (c + 1) * cw, y0 + ch);
		if (skip[k])
			continue;
		v->shadow[r * v->cols + c] = d;
		at = d.at;
		fg[k] = fgcol(d.fg, at);
		hasbg[k] = d.bg != COL_DEF;
		bgc[k] = d.bg == COL_DEF ? AE_BG : d.bg < 8 ? AE_N[d.bg] : AE_I[d.bg - 8];
		if (at & AT_INV) {
			uint32_t t = fg[k];

			fg[k] = bgc[k];
			bgc[k] = t;
			hasbg[k] = 1;
		}
		hollow[k] = d.ex == 2;
		if (d.ex == 1) {
			fg[k] = AE_BG; bgc[k] = AE_FG; hasbg[k] = 1;
		}
		cov[k] = NULL;
		if (at & (AT_WIDE2 | AT_HIDDEN) || cp == ' ' || cp == 0 || cp == 0xA0)
			cp = 0;
		if (cp) {
			int procr = (cp >= 0x2500 && cp <= 0x259F) || (cp >= 0x2800 && cp <= 0x28FF);

			gi = procr ? -1 : tat_index(A, cp);
			if (gi >= 0)
				cov[k] = (at & AT_BOLD ? A->bold : A->reg) + (size_t)gi * cw * ch;
			else if (proc_glyph(procr ? cp : 0xFFFE, scratch[k], cw, ch, A->base))
				cov[k] = scratch[k];
		}
		if (at & AT_UL) {
			if (cov[k] != scratch[k]) {
				if (cov[k]) memcpy(scratch[k], cov[k], (size_t)(cw * ch));
				else memset(scratch[k], 0, (size_t)(cw * ch));
				cov[k] = scratch[k];
			}
			sfill(scratch[k], cw, ch, 0, A->base + 2, cw, A->base + 2 + (ch >= 26 ? 2 : 1), 255);
		}
		lut[k] = cov[k] ? lut_for(fg[k], bgc[k]) : NULL;
	}
	for (py = 0; py < ch; py++) {
		int y = y0 + py;
		const uint32_t *bgl;
		uint32_t *dst;
		int flat;

		if (y < 0 || y >= SH)
			continue;
		bgl = bg_row(y);
		flat = bgl == flatrow;
		dst = fbrow[y];
		for (k = 0; k < n; k++) {
			int x = v->gx + (c0 + k) * cw;
			uint32_t *d = dst + x;
			const uint8_t *m;

			if (skip[k])
				continue;
			m = cov[k] ? cov[k] + py * cw : NULL;
			if (hasbg[k] || flat || x >= nf_hi || x + cw <= nf_lo) {	/* one colour behind the cell */
				if (!m) {
					uint32_t b = bgc[k];

					for (i = 0; i < cw; i++)
						d[i] = b;
				} else {
					const uint32_t *L = lut[k];

					for (i = 0; i < cw; i++)
						d[i] = L[(m[i] + 8) >> 4];
				}
			} else {			/* soft light behind it (the invitation's glow) */
				for (i = 0; i < cw; i++) {
					unsigned a = m ? m[i] : 0;
					uint32_t b = bgl[x + i];

					d[i] = !a ? b : a == 255 ? fg[k] : blend(b, fg[k], a + (a >> 7));
				}
			}
			if (hollow[k] && py >= 1 && py <= ch - 2) {
				if (py == 1 || py == ch - 2)
					for (i = 1; i <= cw - 2; i++)
						d[i] = AE_FG;
				else
					d[1] = d[cw - 2] = AE_FG;
			}
			if (x + cw > fadex)		/* strip panes fade out at the right edge */
				for (i = 0; i < cw; i++)
					if (x + i >= fadex) {
						int f = (v->gx + v->cols * cw - (x + i)) * 256 / fadew;

						d[i] = blend(bgl[x + i], d[i], (unsigned)imax(0, imin(256, f)));
					}
		}
	}
	touch(imax(y0, 0), imin(y0 + ch, SH));
	stat_cells += n;
}
