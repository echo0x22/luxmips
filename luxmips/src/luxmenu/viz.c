// SPDX-License-Identifier: GPL-2.0-only
/* viz.c: the music player's picture, "Prism Tunnel".
 *
 * A field of columns in perspective, seen from just above it and mirrored four ways: the nearest
 * row is the spectrum of this moment (bass in the middle, colour by band), so large that its
 * feet are outside the frame; behind it stand its own earlier moments, each row smaller and
 * closer to the vanishing point in the middle, until they are dots at a dark horizon. The field
 * is wider than the frame: the highest bands come into view only in the distance.
 *
 * It is drawn straight into the video plane (640x360 YCbCr 4:2:0, which the display engine
 * scales to the panel) and not into the crisp layer: a frame is 346 KB of stores instead of
 * 3.7 MB, which is what leaves room for 60 frames a second on the 74Kc. The player's texts stay
 * on the crisp layer above.
 *
 * Only one quarter is rasterised (368x204 px: distance from the centre across and up/down), a
 * scanline at a time from a table of this frame's columns, far rows first; colour is one band
 * number per 2x2 cell, turned into Cb and Cr in proportion to the cell's light (black with
 * saturated chroma would show as a tint). Each scanline is then mirrored with byte swaps and
 * stored above and below the centre line. Integer only.
 *
 * What moves: the rows fly away to the horizon (faster when it is loud); a row born on a kick
 * stays bright all the way; white heads on the near rows, sparks on the snare; a flare on the horizon and streaks leaving the centre; a shock ring, a zoom punch, a
 * flash and a shake on the kick; the camera sways, breathes and rolls; the colours flow along
 * the bands; and Cb and Cr are fetched further out and further in than the light, more towards
 * the edges and on every kick: the colour fringes of a cheap lens. */
#include <string.h>
#include "viz.h"

#ifndef PW
#define PW 640
#define PH 360
#endif

int disp_plane_begin(void);
void disp_plane_y(int k, int r, int mb0, int mb1, const uint8_t *src);
void disp_plane_c(int k, int r, int mb0, int mb1, const uint8_t *u, const uint8_t *v);
void disp_plane_end(int k);

#define DMAX (PW / 2 + 48)	/* the quarter: 0..DMAX-1 px across from the centre of a row */
#define MMAX (PH / 2 + 24)	/* and 0..MMAX-1 px up or down from the centre line */
#define CDMAX (DMAX / 2)
#define CMMAX (MMAX / 2)
#define CW (PW / 2)
#define NROWS 15		/* earlier moments behind the live row */
#define DZ 96			/* depth between rows, 256 = the depth of the live row */
#define FOOT 198		/* where the live row stands: px below the centre line at zoom 1 (outside the frame) */
#define PITCH16 148		/* its columns: one every 9.25 px (1/16 px units) */
#define NPART 28
#define NRING 3

static const int16_t vsin[256] = {	/* sin, 4096 = 1 */
	    0,  101,  201,  301,  401,  501,  601,  700,  799,  897,  995, 1092, 1189, 1285, 1380, 1474,
	 1567, 1660, 1751, 1842, 1931, 2019, 2106, 2191, 2276, 2359, 2440, 2520, 2598, 2675, 2751, 2824,
	 2896, 2967, 3035, 3102, 3166, 3229, 3290, 3349, 3406, 3461, 3513, 3564, 3612, 3659, 3703, 3745,
	 3784, 3822, 3857, 3889, 3920, 3948, 3973, 3996, 4017, 4036, 4052, 4065, 4076, 4085, 4091, 4095,
	 4096, 4095, 4091, 4085, 4076, 4065, 4052, 4036, 4017, 3996, 3973, 3948, 3920, 3889, 3857, 3822,
	 3784, 3745, 3703, 3659, 3612, 3564, 3513, 3461, 3406, 3349, 3290, 3229, 3166, 3102, 3035, 2967,
	 2896, 2824, 2751, 2675, 2598, 2520, 2440, 2359, 2276, 2191, 2106, 2019, 1931, 1842, 1751, 1660,
	 1567, 1474, 1380, 1285, 1189, 1092,  995,  897,  799,  700,  601,  501,  401,  301,  201,  101,
	    0, -101, -201, -301, -401, -501, -601, -700, -799, -897, -995,-1092,-1189,-1285,-1380,-1474,
	-1567,-1660,-1751,-1842,-1931,-2019,-2106,-2191,-2276,-2359,-2440,-2520,-2598,-2675,-2751,-2824,
	-2896,-2967,-3035,-3102,-3166,-3229,-3290,-3349,-3406,-3461,-3513,-3564,-3612,-3659,-3703,-3745,
	-3784,-3822,-3857,-3889,-3920,-3948,-3973,-3996,-4017,-4036,-4052,-4065,-4076,-4085,-4091,-4095,
	-4096,-4095,-4091,-4085,-4076,-4065,-4052,-4036,-4017,-3996,-3973,-3948,-3920,-3889,-3857,-3822,
	-3784,-3745,-3703,-3659,-3612,-3564,-3513,-3461,-3406,-3349,-3290,-3229,-3166,-3102,-3035,-2967,
	-2896,-2824,-2751,-2675,-2598,-2520,-2440,-2359,-2276,-2191,-2106,-2019,-1931,-1842,-1751,-1660,
	-1567,-1474,-1380,-1285,-1189,-1092, -995, -897, -799, -700, -601, -501, -401, -301, -201, -101,
};

struct part { int32_t d16; int16_t v, m; uint8_t len, lum; int8_t side; };
struct ring { int32_t r16; int16_t a; };

static struct {
	int on;
	uint32_t t0, last, rnd;
	int phase;			/* how far the newest earlier moment has moved away, 256 = one row */
	int act;			/* how lively the music is, 0..256, smoothed: everything moves at act's pace */
	uint32_t vt256;			/* the picture's own clock: ms x256, slower when it is quiet */
	int punch, kick_was, snare_was, intro;
	uint8_t hist[NROWS][VIZ_BANDS];	/* [0] = the newest */
	uint8_t hot[NROWS];		/* born on a kick: brighter */
	uint8_t spark[VIZ_BANDS];	/* live row: ms left of a white flash */
	struct part part[NPART];
	struct ring ring[NRING];
} V;

/* The columns of this frame, one entry per row of the field and band, far rows first: everything
 * a scanline needs to know. About 10 KB: with the line buffers it stays in the 32 KB data cache,
 * which is why the quarter is drawn line by line and never kept as a whole (75 KB, tried first:
 * 7.5 ms a frame of cache misses). */
struct col { int16_t top, d0; uint8_t w, yv, ye0, ye1, yh, hh, shift, pad; };
static struct col cols[NROWS + 1][VIZ_BANDS];
static int16_t row_foot[NROWS + 1], row_top[NROWS + 1];	/* a row of the field covers scanlines top..foot-1 */
static uint8_t row_n[NROWS + 1];
static int16_t cy_[VIZ_BANDS], ku[VIZ_BANDS], kv[VIZ_BANDS];
static int8_t item_first[MMAX], item_next[NPART];

static inline int isin(int a) { return vsin[a & 255]; }
static inline uint32_t rnd(void)
{
	V.rnd ^= V.rnd << 13; V.rnd ^= V.rnd >> 17; V.rnd ^= V.rnd << 5;
	return V.rnd;
}

static unsigned isqrt32(uint32_t v)
{
	uint32_t r = 0, b = 1u << 30;

	while (b > v) b >>= 2;
	for (; b; b >>= 2) {
		if (v >= r + b) { v -= r + b; r = (r >> 1) + b; }
		else r >>= 1;
	}
	return r;
}

/* hue 0..1535 (red, yellow, green, cyan, blue, magenta), sat 0..256 -> Y - 16, Cb - 128, Cr - 128 */
static void hue_yuv(int h, int sat, int *y, int *u, int *v)
{
	int r, g, b, f;

	h %= 1536;
	if (h < 0) h += 1536;
	f = h & 255;
	switch (h >> 8) {
	case 0: r = 255; g = f; b = 0; break;
	case 1: r = 255 - f; g = 255; b = 0; break;
	case 2: r = 0; g = 255; b = f; break;
	case 3: r = 0; g = 255 - f; b = 255; break;
	case 4: r = f; g = 0; b = 255; break;
	default: r = 255; g = 0; b = 255 - f; break;
	}
	r = 255 - (((255 - r) * sat) >> 8);
	g = 255 - (((255 - g) * sat) >> 8);
	b = 255 - (((255 - b) * sat) >> 8);
	*y = (66 * r + 129 * g + 25 * b + 128) >> 8;
	*u = (-38 * r - 74 * g + 112 * b + 128) >> 8;
	*v = (112 * r - 94 * g - 18 * b + 128) >> 8;
}

/* centre hue, hue span over the bands, saturation, ms per hue unit of flow (0: a slow swing) */
static const struct { int16_t h0, span, sat, flow; } pals[VIZ_PALETTES] = {
	{    0, 1300, 256, 40 },	/* Spectrum: red in the middle, violet at the far edges */
	{ 1490,  330, 256,  0 },	/* Ember: crimson, orange, gold */
	{  540,  760, 250,  0 },	/* Aurora: green, cyan, blue, violet */
	{ 1420, -660, 256,  0 },	/* Neon: pink in the middle, cyan at the edges */
};

void viz_reset(void) { V.on = 0; }

static void part_spawn(struct part *p, int far)
{
	uint32_t r = rnd();

	p->m = (int16_t)(1 + (r & 31) * ((r >> 5) & 31) / 40);	/* crowded at the horizon */
	p->d16 = (int32_t)((far ? r >> 10 & 4095 : r >> 10 & 511) + 64);
	p->v = (int16_t)(18 + (r >> 22 & 63));
	p->lum = (uint8_t)(50 + (r >> 16 & 63));
	p->len = 6;
	p->side = (r >> 30 & 1) ? 1 : -1;
}

static void start(uint32_t ms)
{
	int i;

	memset(&V, 0, sizeof(V));
	V.on = 1;
	V.t0 = V.last = ms;
	V.rnd = 0x9e3779b9u;
	for (i = 0; i < NPART; i++)
		part_spawn(&V.part[i], 1);
}

/* One row of the field: columns of the heights val[] (0..255) standing at depth zr (256 = the
 * live row), val 255 standing tall/256 of the way up to the horizon, their light scaled by gain
 * (256 = full); live: taller heads, sparks. */
static void set_row(int r, const uint8_t *val, int tall, int zr, int zoom, int gain, int hot, int live)
{
	const int foot = (FOOT * zoom) / zr;				/* px from the centre line */
	const int pitch = (PITCH16 * zoom) / zr;			/* 1/16 px */
	int w = (3 * 256 + zr / 2) / zr, b;

	if (w < 1) w = 1;
	row_foot[r] = (int16_t)(foot > MMAX ? MMAX : foot);
	row_top[r] = row_foot[r];
	row_n[r] = 0;
	if (pitch < 8 || foot < 2 || gain <= 0) { row_foot[r] = 0; return; }
	for (b = 0; b < VIZ_BANDS; b++) {
		const int x16 = b * pitch + pitch / 3;
		const int d0 = x16 >> 4, f = x16 & 15;
		struct col *c = &cols[r][b];
		int h = (foot * (10 + ((val[b] * tall) >> 8))) >> 8, yv, lit;

		if (d0 + w + 1 >= DMAX) break;
		lit = gain + ((hot * (256 - gain)) >> 9);
		if (live && V.spark[b]) lit = 256 + V.spark[b];
		yv = (cy_[b] * lit) >> 8;
		if (hot) yv += (hot * (219 - yv)) >> 9;		/* whiter */
		if (yv > 219) yv = 219;
		c->top = (int16_t)(foot - h);
		if (c->top < row_top[r]) row_top[r] = c->top;
		c->d0 = (int16_t)d0;
		c->w = (uint8_t)w;
		c->ye0 = (uint8_t)(16 + ((yv * (16 - f)) >> 4));	/* the column's edges fall between pixels */
		c->ye1 = (uint8_t)(16 + ((yv * f) >> 4));
		c->yv = (uint8_t)(yv + 16);
		c->hh = (uint8_t)(zr < 520 ? (live ? 3 : 2) : 0);	/* a hot head on the near rows */
		c->yh = (uint8_t)(yv + 16 + ((219 - yv) * (live ? 200 : 120) >> 8));
		c->shift = (uint8_t)(f > 8);
		row_n[r] = (uint8_t)(b + 1);
	}
}

/* Scanline m of the quarter into y[DMAX] (and the band of each 2-px cell into cell[CDMAX]): the
 * rows of the field from the horizon to the front, nearer columns over farther ones. */
static void scanline(int m, uint8_t *y, uint8_t *cell)
{
	int r, b;

	for (r = 0; r <= NROWS; r++) {
		const struct col *c = cols[r];

		if (m >= row_foot[r] || m < row_top[r]) continue;
		for (b = 0; b < row_n[r]; b++, c++) {
			uint8_t *p;
			int k;

			if (m < c->top) continue;
			p = y + c->d0;
			if (m < c->top + c->hh) {
				for (k = c->shift; k < c->w + c->shift; k++) p[k] = c->yh;
			} else {
				if (p[0] < c->ye0) p[0] = c->ye0;
				for (k = 1; k < c->w; k++) p[k] = c->yv;
				if (c->ye1 > p[c->w]) p[c->w] = c->ye1;
			}
			cell[c->d0 >> 1] = cell[(c->d0 + c->w) >> 1] = (uint8_t)b;
		}
	}
}

void viz_render(const struct viz_in *in, uint32_t ms,
		void (*row_y)(void *ctx, int y, const uint8_t *px),
		void (*row_c)(void *ctx, int yc, const uint8_t *u, const uint8_t *v), void *ctx)
{
	static uint32_t ybuf[2][PW / 4], ubuf[CW / 4], vbuf[CW / 4];
	static uint32_t sym[DMAX / 2], symu[CDMAX / 2], symv[CDMAX / 2];	/* a mirrored row, centre in the middle */
	static uint8_t cfu[CDMAX], cfv[CDMAX];	/* where Cb and Cr are fetched from: further out, further in */
	uint8_t live[VIZ_BANDS];
	int t, dt, i, b, m, j;

	if (!V.on || ms - V.last > 1000)
		start(ms);
	dt = (int)(ms - V.last);
	V.last = ms;
	if (dt < 1) dt = 1;
	if (dt > 50) dt = 50;
	/* In silence (a pause, a quiet passage) the whole picture moves five times slower: the camera,
	 * the flight of the rows, the streaks and the colours all run on a clock that follows the music. */
	{
		int want = in->level * 2 + V.punch;

		if (want > 256) want = 256;
		V.act += ((want - V.act) * dt) / 500 + (want > V.act) - (want < V.act);
		if (V.act < 0) V.act = 0;
		if (V.act > 256) V.act = 256;
		V.vt256 += (uint32_t)dt * (uint32_t)(50 + (V.act * 206 >> 8));
	}
	t = (int)(V.vt256 >> 8);
	const int pace = 50 + (V.act * 206 >> 8);	/* 256 = full speed */

	/* the music's envelopes */
	if (V.intro < 256) { V.intro += dt; if (V.intro > 256) V.intro = 256; }
	V.punch -= (V.punch * dt) / 110 + 1;
	if (V.punch < 0) V.punch = 0;
	int kicked = 0;
	if (in->kick > 96 && in->kick > V.kick_was + 24) {
		int p = in->kick, k = 0;

		kicked = p;
		if (p > V.punch) V.punch = p;
		for (i = 1; i < NRING; i++)
			if (V.ring[i].a < V.ring[k].a) k = i;
		V.ring[k].r16 = 10 * 16;
		V.ring[k].a = (int16_t)(34 + p / 4);
	}
	V.kick_was = in->kick;
	for (b = 0; b < VIZ_BANDS; b++) {
		live[b] = (uint8_t)((in->band[b] * V.intro) >> 8);
		V.spark[b] = (uint8_t)(V.spark[b] > dt ? V.spark[b] - dt : 0);
	}
	if (in->snare > 90 && in->snare > V.snare_was + 20)
		for (i = 0; i < 14; i++)
			V.spark[rnd() % VIZ_BANDS] = (uint8_t)(110 + (rnd() & 127));
	V.snare_was = in->snare;

	/* the rows fly away; the live row leaves a copy of itself behind when the last has gone a row's depth */
	V.phase += (dt * pace * (60 + in->level / 4)) >> 12;
	if (kicked && V.phase > 96) V.phase = 256;	/* a kick leaves its own row at once */
	while (V.phase >= 256) {
		V.phase -= 256;
		memmove(V.hist[1], V.hist[0], sizeof(V.hist) - sizeof(V.hist[0]));
		memmove(V.hot + 1, V.hot, sizeof(V.hot) - 1);
		memcpy(V.hist[0], live, VIZ_BANDS);
		V.hot[0] = (uint8_t)(V.punch > 150 ? V.punch : 0);
		if (kicked) V.phase = 0;
	}

	/* the camera */
	const int punch = V.punch;
	int cx = PW / 2 + ((isin(t / 23) * 9 + isin(t / 7 + 80) * 3) >> 12);
	int cy = PH / 2 + ((isin(t / 31 + 60) * 5) >> 12);
	const int zoom = 256 + ((isin(t / 37) * 8) >> 12) + ((punch * 22) >> 8);	/* 256 = 1 */
	const int shear = ((isin(t / 45 + 30) * 11) >> 12) + ((isin(t / 5) * punch) >> 17);	/* px at the edge */
	const int ab = 5 + ((punch * 18) >> 8) + in->level / 64;	/* colour shift per 256 px from the centre */

	if (punch > 40) {	/* the kick shakes it */
		cx += (int)(rnd() % 5) - 2;
		cy += (int)(rnd() % 3) - 1;
	}

	/* the colours of the bands */
	const int pi = in->palette < VIZ_PALETTES ? in->palette : 0;
	const int h0 = pals[pi].h0 + (pals[pi].flow ? t / pals[pi].flow : (isin(t / 60) * 50) >> 12);

	for (b = 0; b < VIZ_BANDS; b++) {
		int y, u, v;

		hue_yuv(h0 + pals[pi].span * b / (VIZ_BANDS - 1), pals[pi].sat, &y, &u, &v);
		cy_[b] = (int16_t)y;
		ku[b] = (int16_t)(u * 256 / (4 * y));	/* Cb - 128 per unit of a cell's summed light */
		kv[b] = (int16_t)(v * 256 / (4 * y));
	}

	/* the rows of the field, from the horizon to the front */
	for (j = NROWS - 1; j >= 0; j--) {
		const int zr = 256 + ((j * 256 + V.phase) * DZ >> 8);
		int gain = 65536 / (140 + ((zr * 116) >> 8));		/* the haze of distance */

		if (j >= NROWS - 3)					/* the last rows dissolve */
			gain = gain * ((NROWS - j) * 256 - V.phase) / (3 * 256);
		if (j == 0)						/* the newest grows out of the live row */
			gain = (gain * (128 + V.phase / 2)) >> 8;
		set_row(NROWS - 1 - j, V.hist[j], 62, zr, zoom, gain, V.hot[j], 0);	/* short: rows of dashes */
	}
	set_row(NROWS, live, 228, 256, zoom, 256, punch > 200 ? punch - 200 : 0, 1);	/* tall: lines to the horizon */
	for (i = 0; i < CDMAX; i++) {
		int sh = ((2 * i + 1) * ab) >> 9, a = i + sh, c = i - sh;

		cfu[i] = (uint8_t)(a >= CDMAX ? CDMAX - 1 : a);
		cfv[i] = (uint8_t)(c < 0 ? 0 : c);
	}

	/* the small things, sorted by the row they are on */
	memset(item_first, -1, sizeof(item_first));
	for (i = 0; i < NPART; i++) {
		struct part *p = &V.part[i];

		p->d16 += (p->v * dt * pace >> 8) * (64 + in->level / 2) >> 10;
		p->v += (int16_t)((p->v * dt * pace) >> 17);
		if (p->v > 900) p->v = 900;
		p->len = (uint8_t)(4 + p->v / 10 > 60 ? 60 : 4 + p->v / 10);
		if (p->d16 > (PW / 2 + 80) * 16)
			part_spawn(p, 0);
		if (p->m < MMAX) {
			item_next[i] = item_first[p->m];
			item_first[p->m] = (int8_t)i;
		}
	}
	for (i = 0; i < NRING; i++) {
		if (V.ring[i].a <= 0) continue;
		V.ring[i].r16 += dt * 9;
		V.ring[i].a -= (int16_t)(dt / 4 + 1);
	}

	const int flash = (punch * punch) >> 12;	/* 0..15 */
	const int flare = 26 + in->level / 5 + (punch >> 2);
	const int mmax = cy > PH - cy ? cy : PH - cy;

	for (int mp = 0; mp < mmax && mp < MMAX; mp += 2) {
		static uint32_t yl32[2][DMAX / 4 + 1];
		uint8_t *yl[2] = { (uint8_t *)yl32[0], (uint8_t *)yl32[1] }, cell[CDMAX + 2], su[CDMAX], sv[CDMAX];

		/* two scanlines of the quarter and their colour: per 2x2 cell, in proportion to its light */
		memset(yl32, 16, sizeof(yl32));
		memset(cell, 255, sizeof(cell));
		scanline(mp, yl[0], cell);
		scanline(mp + 1, yl[1], cell);
		for (i = 0; i < CDMAX; i++) {
			const unsigned band = cell[i];

			if (band == 255) {
				su[i] = sv[i] = 128;
			} else {
				const int s = yl[0][2 * i] + yl[0][2 * i + 1] + yl[1][2 * i] + yl[1][2 * i + 1] - 64;

				su[i] = (uint8_t)(128 + ((s * ku[band]) >> 8));
				sv[i] = (uint8_t)(128 + ((s * kv[band]) >> 8));
			}
		}
		int chroma_ready = 0;	/* symu/symv hold this pair's mirrored colour (the same for both rows) */

		for (m = mp; m < mp + 2 && m < mmax && m < MMAX; m++) {
			const int ytop = cy - 1 - m, ybot = cy + m;
			const int glow = flash + (m < 11 ? ((11 - m) * (11 - m) * flare) >> 9 : 0) + (m == 0 ? flare / 2 : 0);
			int off, nbuf, k;

			/* the scanline and its mirror image */
			{
				uint8_t *right = (uint8_t *)sym + DMAX;
				const uint8_t *q = yl[m - mp];
				uint32_t *wr = sym + DMAX / 4, *wl = wr - 1;
				int d;

				if (glow) {
#if defined(__mips_dsp)
					if (glow <= 235) {	/* 4 px a step: +(glow + 20) saturating at 255, -20 = at most 235 */
						typedef signed char v4i8 __attribute__((vector_size(4)));
						const v4i8 up = (v4i8)((uint32_t)(glow + 20) * 0x01010101u), dn = (v4i8)0x14141414u;
						const v4i8 *s4 = (const v4i8 *)q;
						v4i8 *o4 = (v4i8 *)right;

						for (d = 0; d < DMAX / 4; d++)
							o4[d] = __builtin_mips_subu_s_qb(__builtin_mips_addu_s_qb(s4[d], up), dn);
					} else
#endif
					for (d = 0; d < DMAX; d++) {
						int v = q[d] + glow;

						right[d] = (uint8_t)(v > 235 ? 235 : v);
					}
				} else {
					memcpy(right, q, DMAX);
				}
				for (d = 0; d < DMAX / 4; d++)
					*wl-- = __builtin_bswap32(*wr++);
			}
			/* the roll: the row above the centre moves one way, the row below the other */
			off = (m * shear) / 180;
			nbuf = off ? 2 : 1;
			for (k = 0; k < nbuf; k++) {
				const int cxo = cx + (k ? off : -off);
				uint8_t *out = (uint8_t *)ybuf[k];

				memcpy(out, (const uint8_t *)sym + DMAX - cxo, PW);
				for (i = item_first[m]; i >= 0; i = item_next[i]) {	/* a streak leaving the centre */
					const struct part *p = &V.part[i];
					int head = cxo + p->side * (p->d16 >> 4), n;

					for (n = 0; n < p->len; n++) {
						int px = head - p->side * n, v;

						if (px < 0 || px >= PW) continue;
						v = out[px] + (p->lum * (p->len - n)) / p->len;
						out[px] = (uint8_t)(v > 235 ? 235 : v);
					}
				}
				for (i = 0; i < NRING; i++) {		/* the kick's shock ring */
					const struct ring *r = &V.ring[i];
					int R = r->r16 >> 4, d, n, side;

					if (r->a <= 0 || m >= R) continue;
					d = (int)isqrt32((uint32_t)(R * R - m * m));
					for (side = -1; side <= 1; side += 2)
						for (n = 0; n < 5; n++) {
							int px = cxo + side * (d + n), v;

							if (px < 0 || px >= PW) continue;
							v = out[px] + (r->a * (5 - n)) / 5;
							out[px] = (uint8_t)(v > 235 ? 235 : v);
						}
				}
			}
			if (ytop >= 0) row_y(ctx, ytop, (const uint8_t *)ybuf[0]);
			if (ybot < PH) row_y(ctx, ybot, (const uint8_t *)ybuf[nbuf - 1]);

			/* colour: a row of this distance is the even row of one of the two halves, never of both */
			for (k = 0; k < 2; k++) {
				const int y = k ? ybot : ytop, cxc = (cx + (k ? off : -off)) >> 1;
				uint8_t *ru = (uint8_t *)symu + CDMAX, *rv = (uint8_t *)symv + CDMAX;
				uint32_t *wr, *wl;
				int d;

				if (y < 0 || y >= PH || (y & 1)) continue;
				if (!chroma_ready) {
					for (d = 0; d < CDMAX; d++) {
						ru[d] = su[cfu[d]];
						rv[d] = sv[cfv[d]];
					}
					for (d = 0, wr = symu + CDMAX / 4, wl = wr - 1; d < CDMAX / 4; d++)
						*wl-- = __builtin_bswap32(*wr++);
					for (d = 0, wr = symv + CDMAX / 4, wl = wr - 1; d < CDMAX / 4; d++)
						*wl-- = __builtin_bswap32(*wr++);
					chroma_ready = 1;
				}
				memcpy(ubuf, (const uint8_t *)symu + CDMAX - cxc, CW);
				memcpy(vbuf, (const uint8_t *)symv + CDMAX - cxc, CW);
				row_c(ctx, y >> 1, (const uint8_t *)ubuf, (const uint8_t *)vbuf);
			}
		}
	}
}

static void put_y(void *ctx, int y, const uint8_t *px) { disp_plane_y(*(int *)ctx, y, 0, PW / 16, px); }
static void put_c(void *ctx, int yc, const uint8_t *u, const uint8_t *v) { disp_plane_c(*(int *)ctx, yc, 0, PW / 16, u, v); }

int viz_frame(const struct viz_in *in, uint32_t ms)
{
	int k = disp_plane_begin();

	if (k < 0)
		return 0;
	viz_render(in, ms, put_y, put_c, &k);
	disp_plane_end(k);
	return 1;
}
