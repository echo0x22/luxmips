/* SPDX-License-Identifier: GPL-2.0-only */
/* The waiting screen, alive: the light itself changes; no sprite moves along a path.
 *
 * Continuous light, drawn at 60 Hz as additive terms over a cached copy of the static frame:
 *   - the lens breathes: its halo swells and settles on a 4.2 s sine;
 *   - ripples leave the lens like a signal listening, one every 2 s, each living 2.6 s, warm at
 *     the lens and turning cyan as they spread (a soft gaussian ring, sigma 3.5 px, sub-pixel radius);
 *   - a ripple that reaches the QR card runs on across it as a sheen: the card catches the light
 *     (light parts brighten a little, the modules hardly at all, so the code stays scannable);
 *   - light flows along the beam toward the lens;
 *   - every 5.5 s a soft glint sweeps across the command box.
 * Halo and ripples are radial, so each frame builds one table, the light added at a distance d
 * from the lens (1/4 px steps, only the ripples' and the halo's ranges filled); a pixel is then
 * its distance (a table made once), that light, and a saturating add onto the cached static
 * pixel. Only the pixels a term touches now or touched in the last frame are visited: per row,
 * the spans of each ripple's annulus (its old and new radius), the halo disk (every fourth
 * frame: its breathing moves less than a level in that time) and the beam; the card's pixels are
 * recomputed from the QR modules, so it needs no copy. Integer only; profiles from
 * anim_tables.h. */
#include <stdlib.h>
#include <string.h>
#include "lt.h"
#include "anim_tables.h"

#define LX 150			/* the small lens: centre and radius (wall.c draws it) */
#define LY 359
#define AX1 296			/* region A: left of the card */
#define AY0 155
#define AY1 563
#define AW AX1
#define AH (AY1 - AY0)
#define DW 368			/* the distance table also covers the card's left part the ripples reach */
#define LMAX 1760		/* light table entries: distance in 1/4 px */
#define BX0 818			/* region B: the command box */
#define BX1 1220
#define BY0 378
#define BY1 444
#define BW (BX1 - BX0)
#define BH (BY1 - BY0)

#define RING_EVERY 2000
#define RING_LIFE 2600
#define RING_R0 34		/* px */
#define RING_R1 196
#define RING_W 10		/* the profile's reach, px (tapered to 0 there) */
#define GLOW_R 80
#define RING_GAIN 26		/* peak light of a ripple, levels */
#define GLOW_GAIN 30
#define BREATH 4200
#define GLINT_EVERY 5500
#define GLINT_MS 1800

static uint32_t *a_static, *b_static;
static uint16_t *a_dist;		/* distance to the lens centre, 1/4 px, DW wide */
static uint32_t L[LMAX], Lc[LMAX], Ld[LMAX];	/* light at a distance: wall, card, card modules */
static int frame_no;
static uint16_t flow[LX];
static int8_t colm[512], rowm[512];
static struct anim_card card;
static uint8_t cardbits[64 * 64];
static int ready, glint_prev = -9999;
static uint32_t epoch;

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }

int anim_sin(int phase256) { return SIN256[phase256 & 255]; }

void anim_wait_free(void)
{
	free(a_static); free(b_static); free(a_dist);
	a_static = b_static = NULL;
	a_dist = NULL;
	ready = 0;
}

/* the static frame was just painted: keep what lies under the animated regions */
void anim_wait_snapshot(const struct anim_card *c, uint32_t now)
{
	int x, y;

	if (!a_static) {
		a_static = malloc(sizeof(uint32_t) * AW * AH);
		b_static = malloc(sizeof(uint32_t) * BW * BH);
		a_dist = malloc(sizeof(uint16_t) * DW * AH);
		if (!a_static || !b_static || !a_dist) {
			anim_wait_free();
			return;
		}
		for (y = AY0; y < AY1; y++)
			for (x = 0; x < DW; x++) {
				int dx = 4 * (x - LX) + 2, dy = 4 * (y - LY) + 2, d = (int)isqrt((uint32_t)(dx * dx + dy * dy));

				a_dist[(y - AY0) * DW + x] = (uint16_t)(d < LMAX ? d : LMAX - 1);
			}
		epoch = now;
	}
	for (y = AY0; y < AY1; y++)
		memcpy(a_static + (y - AY0) * AW, fbrow[y], sizeof(uint32_t) * AW);
	for (y = BY0; y < BY1; y++)
		memcpy(b_static + (y - BY0) * BW, fbrow[y] + BX0, sizeof(uint32_t) * BW);
	card = *c;
	if (card.n > 64 || card.size > 512)
		card.n = 0;
	if (card.n) {
		memcpy(cardbits, c->bits, (size_t)(card.n * card.n));
		for (x = 0; x < card.size; x++) {
			int m = x - card.off;

			colm[x] = rowm[x] = (int8_t)(m >= 0 && m < card.n * card.mod ? m / card.mod : -1);
		}
	}
	card.bits = cardbits;
	ready = 1;
}

/* ---------------------------------------------------------------- spans of a row */
struct seg { int a, b; };

static int add_seg(struct seg *s, int n, int a, int b, int lo, int hi)
{
	a = imax(a, lo); b = imin(b, hi);
	if (b > a && n < 16) { s[n].a = a; s[n].b = b; n++; }
	return n;
}

static int merge(struct seg *s, int n)
{
	int i, j, m = 0;

	for (i = 1; i < n; i++)
		for (j = i; j > 0 && s[j].a < s[j - 1].a; j--) {
			struct seg t = s[j];

			s[j] = s[j - 1]; s[j - 1] = t;
		}
	for (i = 0; i < n; i++) {
		if (m && s[i].a <= s[m - 1].b) { if (s[i].b > s[m - 1].b) s[m - 1].b = s[i].b; }
		else s[m++] = s[i];
	}
	return m;
}

/* the annulus |d - r| <= w around the lens on row dy: up to two spans */
static int ring_segs(struct seg *s, int n, int dy, int r, int w, int lo, int hi)
{
	int ro = r + w, ri = r - w, xo, xi;

	if (dy < 0) dy = -dy;
	if (dy > ro)
		return n;
	xo = (int)isqrt((uint32_t)(ro * ro - dy * dy)) + 2;
	if (ri > 0 && dy < ri) {
		xi = (int)isqrt((uint32_t)(ri * ri - dy * dy)) - 2;
		if (xi > 0) {
			n = add_seg(s, n, LX - xo, LX - xi, lo, hi);
			return add_seg(s, n, LX + xi, LX + xo + 1, lo, hi);
		}
	}
	return add_seg(s, n, LX - xo, LX + xo + 1, lo, hi);
}

static inline uint32_t add3(uint32_t p, int r, int g, int b)
{
	r += (int)(p >> 16 & 255); g += (int)(p >> 8 & 255); b += (int)(p & 255);
	return 0xFF000000u | (uint32_t)(r > 255 ? 255 : r) << 16 | (uint32_t)(g > 255 ? 255 : g) << 8 | (uint32_t)(b > 255 ? 255 : b);
}

/* p + a per channel, saturated (the 74Kc's DSP ASE does it in one instruction) */
#if defined(__mips_dsp)
typedef signed char v4i8 __attribute__ ((vector_size(4)));
static inline uint32_t addsat(uint32_t p, uint32_t a)
{
	v4i8 x, y;

	__builtin_memcpy(&x, &p, 4);
	__builtin_memcpy(&y, &a, 4);
	x = __builtin_mips_addu_s_qb(x, y);
	__builtin_memcpy(&p, &x, 4);
	return p;
}
#else
static inline uint32_t addsat(uint32_t p, uint32_t a)
{
	uint32_t rb = (p & 0xFF00FFu) + (a & 0xFF00FFu), g = (p & 0xFF00u) + (a & 0xFF00u);

	rb |= ((rb & 0x01000100u) >> 8) * 0xFFu;
	if (g & 0x10000u)
		g = 0xFF00u;
	return 0xFF000000u | (rb & 0xFF00FFu) | (g & 0xFF00u);
}
#endif

static inline uint32_t pack(int r, int g, int b)
{
	return (uint32_t)(r > 255 ? 255 : r) << 16 | (uint32_t)(g > 255 ? 255 : g) << 8 | (uint32_t)(b > 255 ? 255 : b);
}

/* ---------------------------------------------------------------- one frame */
struct ring { int rq, rq0, rpx, rpx0, cr, cg, cb; };	/* radius now / a frame ago, colour x amplitude */

static void ring_at(struct ring *R, int age)
{
	static const int LUXc[3] = { 255, 214, 150 }, TERMc[3] = { 104, 214, 206 };
	int u = age < 0 ? 0 : age > RING_LIFE ? 4096 : age * 4096 / RING_LIFE, e = u * (8192 - u) >> 12, amp, c;

	R->rq = 4 * RING_R0 + (4 * (RING_R1 - RING_R0) * e >> 12);
	R->rpx = R->rq >> 2;
	amp = u * 12 >> 4; if (amp > 256) amp = 256;		/* rises over the first 8 % */
	amp = amp * ((4096 - u) >> 4) >> 8;
	amp = amp * ((4096 - u) >> 4) >> 8;			/* (1 - u)^2: gone at the end */
	c = u >> 4;						/* 0..256: warm to cyan */
	R->cr = (LUXc[0] + ((TERMc[0] - LUXc[0]) * c >> 8)) * amp * RING_GAIN >> 8;
	R->cg = (LUXc[1] + ((TERMc[1] - LUXc[1]) * c >> 8)) * amp * RING_GAIN >> 8;
	R->cb = (LUXc[2] + ((TERMc[2] - LUXc[2]) * c >> 8)) * amp * RING_GAIN >> 8;
}

int anim_wait_frame(uint32_t now)
{
	struct ring R[4];
	int nr = 0, k, y, a8, gr, gg, gb, flow_t, glint = -9999, glow_now, lo = LMAX, hi = 0, d;
	uint32_t t = now - epoch;
	static int lit_lo = 0, lit_hi = 0;

	if (!ready)
		return 0;
	frame_no++;
	glow_now = !(frame_no & 3);
	for (k = (int)(t / RING_EVERY); k >= 0 && nr < 4; k--) {	/* ripples alive (and one frame after) */
		int age = (int)(t - (uint32_t)k * RING_EVERY);
		struct ring prev;

		if (age > RING_LIFE + 40)
			break;
		ring_at(&R[nr], age);
		ring_at(&prev, age - 17);
		R[nr].rq0 = prev.rq;
		R[nr].rpx0 = prev.rpx;
		nr++;
	}
	/* the light at each distance: halo (breathing) plus every ripple */
	a8 = (SIN256[(t * 256 / BREATH) & 255] + 32768) >> 8;
	a8 = 38 + (a8 * 217 >> 8);
	gr = 255 * a8 * GLOW_GAIN >> 8; gg = 214 * a8 * GLOW_GAIN >> 8; gb = 150 * a8 * GLOW_GAIN >> 8;
	for (d = lit_lo; d < lit_hi; d++)
		L[d] = Lc[d] = Ld[d] = 0;
	for (d = 0; d < 4 * GLOW_R; d++) {
		int w = GLOW_P[d];

		L[d] = pack(w * gr >> 16, w * gg >> 16, w * gb >> 16);
	}
	lo = 0; hi = 4 * GLOW_R;
	for (k = 0; k < nr; k++) {
		int a = imax(0, R[k].rq - 4 * RING_W), b = imin(LMAX, R[k].rq + 4 * RING_W);

		for (d = a; d < b; d++) {
			int q = d - R[k].rq, w = RING_P[q < 0 ? -q : q];
			uint32_t v = L[d];
			int r = (int)(v >> 16 & 255) + (w * R[k].cr >> 16), g = (int)(v >> 8 & 255) + (w * R[k].cg >> 16), bl = (int)(v & 255) + (w * R[k].cb >> 16);

			L[d] = pack(r, g, bl);
			/* the card catches it: light parts 1.5x, the modules a quarter */
			Lc[d] = pack((w * R[k].cr >> 16) * 3 / 2 + (int)(Lc[d] >> 16 & 255), (w * R[k].cg >> 16) * 3 / 2 + (int)(Lc[d] >> 8 & 255), (w * R[k].cb >> 16) * 3 / 2 + (int)(Lc[d] & 255));
			Ld[d] = pack((w * R[k].cr >> 18) + (int)(Ld[d] >> 16 & 255), (w * R[k].cg >> 18) + (int)(Ld[d] >> 8 & 255), (w * R[k].cb >> 18) + (int)(Ld[d] & 255));
		}
		if (a < lo) lo = a;
		if (b > hi) hi = b;
	}
	lit_lo = lo; lit_hi = hi;
	flow_t = (int)(t * 256 / 1600);
	{	/* the beam's flow, per column (the same for its 15 rows) */
		int x;

		for (x = 0; x < LX - 26; x++)
			flow[x] = (uint16_t)(((SIN256[(x * 256 / 140 - flow_t) & 255] + 32768) >> 8) * 77);
	}

	/* region A: halo, ripples, beam */
	for (y = AY0; y < AY1; y++) {
		struct seg s[16];
		int n = 0, dy = y - LY, i;
		uint32_t *dst = fbrow[y];
		const uint32_t *st = a_static + (y - AY0) * AW;
		const uint16_t *dd = a_dist + (y - AY0) * DW;

		if (glow_now && dy >= -GLOW_R && dy <= GLOW_R)
			n = ring_segs(s, n, dy, 0, GLOW_R, 0, AX1);
		for (k = 0; k < nr; k++) {
			int r0 = imin(R[k].rpx, R[k].rpx0), r1 = imax(R[k].rpx, R[k].rpx0);

			n = ring_segs(s, n, dy, (r0 + r1) / 2, (r1 - r0) / 2 + RING_W + 2, 0, AX1);
		}
		n = merge(s, n);
		for (i = 0; i < n; i++) {
			int x;

			/* memory-bound (the copies are far larger than the 32 KB cache): fetch ahead */
			for (x = s[i].a; x < s[i].b; x++) {
				__builtin_prefetch(&st[x + 16]);
				__builtin_prefetch(&dd[x + 32]);
				__builtin_prefetch(&dst[x + 16], 1);
				dst[x] = addsat(st[x], L[dd[x]]);
			}
		}
		if (dy >= -7 && dy <= 7) {		/* light flowing along the beam toward the lens */
			int x;

			for (x = 0; x < LX - 26; x++) {
				uint32_t p = st[x];
				int v = flow[x];

				dst[x] = addsat(addsat(p, pack((int)(p >> 16 & 255) * v >> 16, (int)(p >> 8 & 255) * v >> 16, (int)(p & 255) * v >> 16)), L[dd[x]]);
			}
		}
	}
	/* the card catches the ripples: recomputed from its modules, its rim left alone */
	if (card.n && nr) {
		int x0 = card.x + 3, x1 = imin(card.x + card.size - 3, DW), cy0 = imax(card.y + 3, AY0), cy1 = imin(card.y + card.size - 3, AY1);

		for (y = cy0; y < cy1; y++) {
			struct seg s[16];
			int n = 0, dy = y - LY, i, ry = y - card.y, corner_y = ry < 14 || ry >= card.size - 14;
			uint32_t *dst = fbrow[y];
			const uint16_t *dd = a_dist + (y - AY0) * DW;
			int mrow = rowm[ry];

			for (k = 0; k < nr; k++) {
				int r0 = imin(R[k].rpx, R[k].rpx0), r1 = imax(R[k].rpx, R[k].rpx0);

				n = ring_segs(s, n, dy, (r0 + r1) / 2, (r1 - r0) / 2 + RING_W + 2, x0, x1);
			}
			n = merge(s, n);
			for (i = 0; i < n; i++) {
				int x;

				for (x = s[i].a; x < s[i].b; x++) {
					int rx = x - card.x, mc = colm[rx];

					if (corner_y && rx < 14)
						continue;			/* the rounded corners stay as drawn */
					if (mrow >= 0 && mc >= 0 && card.bits[mrow * card.n + mc])
						dst[x] = addsat(card.dark, Ld[dd[x]]);
					else
						dst[x] = addsat(card.light, Lc[dd[x]]);
				}
			}
		}
	}
	/* region B: a glint across the command box */
	{
		uint32_t gt = t % GLINT_EVERY;

		if (gt < GLINT_MS) {
			int u = (int)gt * 4096 / GLINT_MS, e;

			e = u < 2048 ? 2 * (u * u >> 12) : 4096 - 2 * ((4096 - u) * (4096 - u) >> 12);	/* ease in-out */
			glint = BX0 - 80 + ((BW + 160) * e >> 12);
		}
		if (glint > -9999 || glint_prev > -9999) {
			struct seg s[2];
			int n = 0;

			if (glint > -9999) n = add_seg(s, n, glint - 64, glint + 64, BX0, BX1);
			if (glint_prev > -9999) n = add_seg(s, n, glint_prev - 64, glint_prev + 64, BX0, BX1);
			n = merge(s, n);
			for (y = BY0; y < BY1; y++) {
				uint32_t *dst = fbrow[y];
				const uint32_t *st = b_static + (y - BY0) * BW;
				int i, x;

				for (i = 0; i < n; i++)
					for (x = s[i].a; x < s[i].b; x++) {
						uint32_t p = st[x - BX0];
						int g = 0;

						if (glint > -9999 && x - glint > -64 && x - glint < 64)
							g = GLINT_P[x - glint + 64] * 128;	/* up to +50 % of what is there */
						dst[x] = add3(p, (int)(p >> 16 & 255) * g >> 16, (int)(p >> 8 & 255) * g >> 16, (int)(p & 255) * g >> 16);
					}
			}
			touch(BY0, BY1);
		}
		glint_prev = glint;
	}
	touch(AY0, AY1);
	return 1;
}
