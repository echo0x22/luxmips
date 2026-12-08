/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMenu drawing: the crisp layer (text, hairlines, rings, icons) in RAM, integers only.
 *
 * Screens are drawn by plain functions that call the primitives below. Each frame runs the
 * screen function twice:
 *   record  every primitive only reports its bounding box and a hash of its parameters;
 *           the list is compared with the previous frame's: items that appeared, vanished or
 *           changed become dirty rectangles (merged until they are disjoint).
 *   draw    the dirty rectangles are erased (transparent on the plane path, the soft picture
 *           on the graphics-only path) and every primitive that touches one is drawn again,
 *           clipped to it.
 * Then only the dirty rectangles are copied to the framebuffer. Nothing has to remember what
 * it drew where: a moved focus, a changed clock digit or a fading label just shows up in the
 * diff. Blending is premultiplied "over" into `cv` (0xAARRGGBB); the display code converts to
 * whatever the hardware wants on the way out. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "i18n.h"
#include "lm.h"

/* The design generator draws with PIL at 3x: an ellipse's bounding box is inclusive, so its
 * shapes sit 1/6 px right and down of the given coordinates and are 1/6 px larger. PIL_OFS
 * reproduces that (3/16 px), so rings and lines land where the mockups have them. */
#define PIL_OFS 3


uint32_t *cv;
int gfx_plane;
static uint8_t *scratch;
static int drawing;			/* 0 = record, 1 = draw */
#define CT 16
static uint8_t cocc[(SH / CT) * (SW / CT)];	/* canvas tiles that may be non-zero (see mark_occ) */

struct item { int16_t x0, y0, x1, y1; uint32_t h; };
static struct item *rec[2];
static int nrec[2], caprec, cur;

#define MAXD 48
static rect D[MAXD];
static int nd;

static const struct font *FN[FN_COUNT];
static const char *const fn_names[FN_COUNT];

/* a font, unpacked the first time it is used (the boot intro starts before any is needed) */
static const struct font *fontp(int fn)
{
	if (fn < 0 || fn >= FN_COUNT)
		return NULL;
	if (!FN[fn] && !(FN[fn] = font_get(fn_names[fn])))
		fprintf(stderr, "luxmenu: font %s missing\n", fn_names[fn]);
	return FN[fn];
}
static const char *const fn_names[FN_COUNT] = { "i18sb", "i22", "i22sb", "i24", "i24sb", "i28", "i28sb", "i36",
						 "i36sb", "i52sb", "c92", "c196", "m22", "m24" };

static const uint8_t pow17[256] = {
	0,0,0,0,0,0,0,1,1,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,5,5,5,6,6,6,7,7,7,8,8,9,9,10,10,10,11,11,12,12,13,13,14,14,
	15,15,16,17,17,18,18,19,19,20,21,21,22,22,23,24,24,25,26,26,27,28,28,29,30,30,31,32,33,33,34,35,36,36,37,38,
	39,39,40,41,42,43,43,44,45,46,47,48,48,49,50,51,52,53,54,55,56,56,57,58,59,60,61,62,63,64,65,66,67,68,69,70,
	71,72,73,74,75,76,77,78,79,80,81,82,83,84,85,86,88,89,90,91,92,93,94,95,97,98,99,100,101,102,103,105,106,107,
	108,109,111,112,113,114,115,117,118,119,120,122,123,124,125,127,128,129,131,132,133,134,136,137,138,140,141,
	142,144,145,146,148,149,151,152,153,155,156,157,159,160,162,163,164,166,167,169,170,172,173,174,176,177,179,
	180,182,183,185,186,188,189,191,192,194,195,197,198,200,201,203,205,206,208,209,211,212,214,216,217,219,220,
	222,224,225,227,228,230,232,233,235,237,238,240,242,243,245,247,248,250,252,253,255 };

uint32_t mix(uint32_t a, uint32_t b, int t)
{
	int r = (int)(a >> 16 & 255), g = (int)(a >> 8 & 255), bl = (int)(a & 255);

	r += (((int)(b >> 16 & 255) - r) * t + 128) >> 8;
	g += (((int)(b >> 8 & 255) - g) * t + 128) >> 8;
	bl += (((int)(b & 255) - bl) * t + 128) >> 8;
	return (uint32_t)(r << 16 | g << 8 | bl);
}

uint32_t scale_rgb(uint32_t c, int s)
{
	int r = (int)(c >> 16 & 255) * s >> 8, g = (int)(c >> 8 & 255) * s >> 8, b = (int)(c & 255) * s >> 8;

	return (uint32_t)((r > 255 ? 255 : r) << 16 | (g > 255 ? 255 : g) << 8 | (b > 255 ? 255 : b));
}

static unsigned isqrt(uint32_t v)
{
	uint32_t r = 0, bit = 1u << ((31 - __builtin_clz(v | 1u)) & ~1);
	while (bit) {
		if (v >= r + bit) {
			v -= r + bit;
			r = (r >> 1) + bit;
		} else {
			r >>= 1;
		}
		bit >>= 2;
	}
	return r;
}

static unsigned isqrt64(uint64_t v)
{
	if (v <= UINT32_MAX)
		return isqrt((uint32_t)v);
	uint64_t r = 0, bit = 1ull << 62;

	while (bit > v)
		bit >>= 2;
	while (bit) {
		if (v >= r + bit) {
			v -= r + bit;
			r = (r >> 1) + bit;
		} else {
			r >>= 1;
		}
		bit >>= 2;
	}
	return (unsigned)r;
}

/* ---------------------------------------------------------------- pixels */
static inline uint32_t d255x2(uint32_t x)	/* two 16-bit lanes, each / 255 rounded */
{
	return ((x + 0x00800080u + ((x >> 8) & 0x00ff00ffu)) >> 8) & 0x00ff00ffu;
}

/* straight colour c (0xRRGGBB) at alpha a over transparent (d == 0) */
static inline uint32_t over0(uint32_t c, unsigned a)
{
	uint32_t rb = (c & 0xff00ffu) * a;
	uint32_t ag = (((c >> 8) & 0xffu) | 0xff0000u) * a;

	return d255x2(rb) | d255x2(ag) << 8;
}

/* straight colour c (0xRRGGBB) at alpha a over premultiplied d */
static inline uint32_t over(uint32_t d, uint32_t c, unsigned a)
{
	unsigned ia = 255 - a;
	uint32_t rb = (c & 0xff00ffu) * a + (d & 0xff00ffu) * ia;
	uint32_t ag = (((c >> 8) & 0xffu) | 0xff0000u) * a + ((d >> 8) & 0xff00ffu) * ia;

	return d255x2(rb) | d255x2(ag) << 8;
}

/* premultiplied s (scaled by ga) over premultiplied d */
static inline uint32_t over_pm(uint32_t d, uint32_t s, unsigned ga)
{
	unsigned ia;

	if (ga < 255)
		s = d255x2((s & 0xff00ffu) * ga) | d255x2(((s >> 8) & 0xff00ffu) * ga) << 8;
	ia = 255 - (s >> 24);
	if (ia == 255)
		return d;
	return s + (d255x2((d & 0xff00ffu) * ia) | d255x2(((d >> 8) & 0xff00ffu) * ia) << 8);
}

static inline unsigned mul255(unsigned a, unsigned b) { unsigned t = a * b + 128; return (t + (t >> 8)) >> 8; }

/* ---------------------------------------------------------------- dirty rectangles */
static inline int isect(rect *o, rect a, rect b)
{
	o->x0 = a.x0 > b.x0 ? a.x0 : b.x0; o->y0 = a.y0 > b.y0 ? a.y0 : b.y0;
	o->x1 = a.x1 < b.x1 ? a.x1 : b.x1; o->y1 = a.y1 < b.y1 ? a.y1 : b.y1;
	return o->x0 < o->x1 && o->y0 < o->y1;
}

static inline long area(rect r) { return (long)(r.x1 - r.x0) * (r.y1 - r.y0); }

static inline rect runion(rect a, rect b)
{
	rect u = { a.x0 < b.x0 ? a.x0 : b.x0, a.y0 < b.y0 ? a.y0 : b.y0, a.x1 > b.x1 ? a.x1 : b.x1, a.y1 > b.y1 ? a.y1 : b.y1 };
	return u;
}

static int hits_other(rect u, int skip)
{
	rect t;
	int j;

	for (j = 0; j < nd; j++)
		if (j != skip && isect(&t, u, D[j]))
			return 1;
	return 0;
}

void dirty_add(int x0, int y0, int x1, int y1)
{
	rect r = { x0 < 0 ? 0 : x0, y0 < 0 ? 0 : y0, x1 > SW ? SW : x1, y1 > SH ? SH : y1 }, t;
	int i, again = 1;

	if (r.x0 >= r.x1 || r.y0 >= r.y1)
		return;
	while (again) {				/* rects that are close merge when the union wastes little; */
		again = 0;			/* otherwise an overlap is cut away (they must be disjoint): */
		for (i = 0; i < nd; i++) {	/* a moving bend's tall thin box must not widen a band */
			rect u = runion(r, D[i]);
			int ov = isect(&t, r, D[i]);

			/* (a union of neighbours that would reach into a third rect is not cheap: the
			 *  pieces of a cut would only merge back over it) */
			if (area(u) <= (area(r) + area(D[i])) * 5 / 4 + 2048 && (ov || !hits_other(u, i))) {
				r = u;
				D[i] = D[--nd];
				again = 1;
				break;
			}
			if (ov) {
				rect p[4];
				int np = 0, k;

				if (r.y0 < t.y0) p[np++] = (rect){ r.x0, r.y0, r.x1, t.y0 };
				if (t.y1 < r.y1) p[np++] = (rect){ r.x0, t.y1, r.x1, r.y1 };
				if (r.x0 < t.x0) p[np++] = (rect){ r.x0, t.y0, t.x0, t.y1 };
				if (t.x1 < r.x1) p[np++] = (rect){ t.x1, t.y0, r.x1, t.y1 };
				for (k = 0; k < np; k++)
					dirty_add(p[k].x0, p[k].y0, p[k].x1, p[k].y1);
				return;
			}
		}
	}
	if (nd == MAXD) {			/* too many: fold the cheapest pair */
		long best = -1;
		int bi = 0;

		for (i = 0; i < nd; i++) {
			long g = area(runion(r, D[i])) - area(D[i]);

			if (best < 0 || g < best) { best = g; bi = i; }
		}
		r = runion(r, D[bi]);
		D[bi] = D[--nd];
		dirty_add(r.x0, r.y0, r.x1, r.y1);
		return;
	}
	D[nd++] = r;
}

void dirty_all(void) { nd = 0; dirty_add(0, 0, SW, SH); }

/* keep this frame's rectangles for a later present (a screen change spread over two frames) */
int dirty_save(rect *out)
{
	memcpy(out, D, sizeof(rect) * (size_t)nd);
	return nd;
}

void dirty_load(const rect *in, int n)
{
	memcpy(D, in, sizeof(rect) * (size_t)n);
	nd = n;
}
void dirty_clear(void) { nd = 0; }
int dirty_count(void) { return nd; }
const rect *dirty_rects(void) { return D; }

long dirty_area(void)
{
	long a = 0;
	int i;

	for (i = 0; i < nd; i++)
		a += area(D[i]);
	return a;
}

static void erase_plane(rect r);

void dirty_erase(void)
{
	int i;

	stat_erase += dirty_area();
	for (i = 0; i < nd; i++) {
		if (gfx_plane)
			erase_plane(D[i]);
		else
			soft_rgb(D[i]);
	}
}

/* ---------------------------------------------------------------- record / diff */
void gfx_init(void)
{
	int i;

	cv = calloc((size_t)SW * SH, 4);
	scratch = malloc((size_t)SW * SH);
	caprec = 4096;
	rec[0] = malloc(sizeof(struct item) * caprec);
	rec[1] = malloc(sizeof(struct item) * caprec);
	if (!cv || !scratch || !rec[0] || !rec[1]) {
		fprintf(stderr, "luxmenu: out of memory\n");
		exit(1);
	}
	(void)i;				/* fonts are unpacked when first used (fontp) */
}

/* While an app runs the menu gives back what it can: the 3.5 MiB canvas, the 0.9 MiB scratch
 * mask and the decoded stills (glibc returns blocks this large to the system at once). */
void gfx_release(void)
{
	g_photo_forget();			/* (the photo viewer's pan cache, 3.5 MiB) */
	free(cv);
	free(scratch);
	cv = NULL;
	scratch = NULL;
	stills_drop();
}

int gfx_reacquire(void)
{
	if (!cv) {
		cv = calloc((size_t)SW * SH, 4);
		memset(cocc, 0, sizeof(cocc));
	}
	if (!scratch)
		scratch = malloc((size_t)SW * SH);
	return cv && scratch ? 0 : -1;
}

void gfx_record(void) { drawing = 0; nrec[cur] = 0; }
void gfx_draw(void) { drawing = 1; }
void gfx_swap(void) { cur ^= 1; }
void gfx_reset_record(void) { nrec[cur ^ 1] = 0; }

static uint32_t fnv(uint32_t h, const void *p, size_t n)
{
	const uint8_t *b = p;

	while (n--)
		h = (h ^ *b++) * 16777619u;
	return h;
}

static int item_cmp(const void *a, const void *b)
{
	const struct item *x = a, *y = b;

	if (x->h != y->h) return x->h < y->h ? -1 : 1;
	if (x->x0 != y->x0) return x->x0 - y->x0;
	if (x->y0 != y->y0) return x->y0 - y->y0;
	if (x->x1 != y->x1) return x->x1 - y->x1;
	return x->y1 - y->y1;
}

void gfx_diff(void)
{
	struct item *o = rec[cur ^ 1], *n = rec[cur];
	int no = nrec[cur ^ 1], nn = nrec[cur], i = 0, j = 0;

	qsort(o, (size_t)no, sizeof(*o), item_cmp);
	qsort(n, (size_t)nn, sizeof(*n), item_cmp);
	while (i < no || j < nn) {
		int c = i < no && j < nn ? item_cmp(&o[i], &n[j]) : i < no ? -1 : 1;

		if (c == 0) { i++; j++; continue; }
		if (c < 0) { dirty_add(o[i].x0, o[i].y0, o[i].x1, o[i].y1); i++; }
		else { dirty_add(n[j].x0, n[j].y0, n[j].x1, n[j].y1); j++; }
	}
}

/* Every primitive starts here. Record mode: store (bbox, hash), return 0. Draw mode: 1 if the
 * bbox touches a dirty rectangle. */
static int op(int type, int x0, int y0, int x1, int y1, const void *par, size_t n, const char *s)
{
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > SW) x1 = SW;
	if (y1 > SH) y1 = SH;
	if (x0 >= x1 || y0 >= y1)
		return 0;
	if (!drawing) {
		uint32_t h = fnv(2166136261u ^ (uint32_t)type * 0x9E3779B1u, par, n);
		struct item *it;

		if (s)
			h = fnv(h, s, strlen(s));
		if (nrec[cur] == caprec) {
			caprec *= 2;
			rec[0] = realloc(rec[0], sizeof(struct item) * caprec);
			rec[1] = realloc(rec[1], sizeof(struct item) * caprec);
			if (!rec[0] || !rec[1])
				exit(1);
		}
		it = &rec[cur][nrec[cur]++];
		it->x0 = (int16_t)x0; it->y0 = (int16_t)y0; it->x1 = (int16_t)x1; it->y1 = (int16_t)y1; it->h = h;
		return 0;
	}
	{
		rect b = { x0, y0, x1, y1 }, t;
		int i;

		for (i = 0; i < nd; i++)
			if (isect(&t, b, D[i]))
				return 1;
	}
	return 0;
}

/* pixels the primitives visited (an upper bound of the blending work), for the statistics */
long stat_touch, stat_erase;

/* Which 16x16 tiles of the canvas may hold a non-zero pixel (plane mode: the canvas is mostly
 * transparent). Drawing marks them; erasing a whole tile clears the mark. Erase and present then
 * never read or clear a tile known to be empty: memory traffic is what costs on this SoC. */
const uint8_t *gfx_tile_occ(void) { return cocc; }

static void mark_occ(rect c)
{
	int tx, ty;

	for (ty = c.y0 / CT; ty * CT < c.y1; ty++)
		for (tx = c.x0 / CT; tx * CT < c.x1; tx++)
			cocc[ty * (SW / CT) + tx] = 1;
}

/* plane mode erase: transparent, only in tiles that may hold something */
static void erase_plane(rect r)
{
	int tx, ty, y;

	for (ty = r.y0 / CT; ty * CT < r.y1; ty++)
		for (tx = r.x0 / CT; tx * CT < r.x1; tx++) {
			uint8_t *o = &cocc[ty * (SW / CT) + tx];
			int x0 = tx * CT > r.x0 ? tx * CT : r.x0, x1 = tx * CT + CT < r.x1 ? tx * CT + CT : r.x1;
			int y0 = ty * CT > r.y0 ? ty * CT : r.y0, y1 = ty * CT + CT < r.y1 ? ty * CT + CT : r.y1;

			if (!*o)
				continue;
			for (y = y0; y < y1; y++)
				memset(cv + (size_t)y * SW + x0, 0, (size_t)(x1 - x0) * 4);
			if (x1 - x0 == CT && y1 - y0 == CT)
				*o = 0;
		}
}

#define FOR_CLIPS(bx0, by0, bx1, by1, c) \
	for (int _i = 0; _i < nd; _i++) \
		for (rect c, _b = { (bx0), (by0), (bx1), (by1) }; isect(&c, _b, D[_i]); \
		     stat_touch += area(c), mark_occ(c), _b.x1 = _b.x0)
#define FOR_CLIPS_NOMARK(bx0, by0, bx1, by1, c) \
	for (int _i = 0; _i < nd; _i++) \
		for (rect c, _b = { (bx0), (by0), (bx1), (by1) }; isect(&c, _b, D[_i]); \
		     stat_touch += area(c), _b.x1 = _b.x0)

/* ---------------------------------------------------------------- transitions
 * During a screen change ("morph", ui.c) every item's alpha is scaled by a cascade: items
 * fade in or out in the order of their distance from a point (the lens), each over a few
 * frames. Applied here, inside every primitive, so the screens need no changes and the diff
 * redraws exactly the items whose alpha moved. Light paths grow or retract instead. */
static struct { int on, out, px, py, dmax, t, start, spread, fade, exempt, grow, mul; } GT = { .grow = 256, .mul = 256 };

void gfx_cascade(int on, int out, int px, int py, int t, int start, int spread, int fade)
{
	int dx0 = px, dx1 = SW - px, dy0 = py, dy1 = SH - py;
	int mx = dx0 > dx1 ? dx0 : dx1, my = dy0 > dy1 ? dy0 : dy1;

	GT.on = on; GT.out = !!out; GT.px = px; GT.py = py; GT.t = t;
	GT.start = start; GT.spread = spread; GT.fade = fade > 0 ? fade : 1;
	GT.dmax = (mx > my ? mx + my / 2 : my + mx / 2) + 1;
}

void gfx_exempt(int on) { GT.exempt = on; }
void gfx_fade(int k256) { GT.mul = k256 < 0 ? 0 : k256 > 256 ? 256 : k256; }	/* overlays fading in/out */
void gfx_grow(int g256) { GT.grow = g256 < 0 ? 0 : g256 > 256 ? 256 : g256; }

static inline int tmod(int a, int x0, int y0, int x1, int y1)
{
	int cx, cy, dx, dy, d, k;

	if (GT.mul < 256)
		a = a * GT.mul >> 8;
	if (!GT.on || GT.exempt || a <= 0)
		return a;
	cx = (x0 + x1) / 2; cy = (y0 + y1) / 2;
	dx = cx > GT.px ? cx - GT.px : GT.px - cx;
	dy = cy > GT.py ? cy - GT.py : GT.py - cy;
	d = dx > dy ? dx + dy / 2 : dy + dx / 2;	/* octagonal distance: no square root */
	k = (GT.t - GT.start - d * GT.spread / GT.dmax) * 256 / GT.fade;
	k = k < 0 ? 0 : k > 256 ? 256 : k;
	k = k * k * (768 - 2 * k) >> 16;		/* smoothstep */
	if (GT.out)
		k = 256 - k;
	return a * k >> 8;
}

/* ---------------------------------------------------------------- primitives */
void g_rect(int x0, int y0, int x1, int y1, uint32_t c, int a)
{
	int par[6];

	if ((a = tmod(a, x0, y0, x1, y1)) <= 0)
		return;
	par[0] = x0; par[1] = y0; par[2] = x1; par[3] = y1; par[4] = (int)c; par[5] = a;

	if (!op(1, x0, y0, x1, y1, par, sizeof(par), NULL) || a <= 0)
		return;
	FOR_CLIPS(x0, y0, x1, y1, r)
		for (int y = r.y0; y < r.y1; y++) {
			uint32_t *p = cv + (size_t)y * SW;

			for (int x = r.x0; x < r.x1; x++)
				p[x] = a >= 255 ? (0xff000000u | c) : over(p[x], c, (unsigned)a);
		}
}

/* horizontal smoothstep ramp: alpha 0 at ramp_x0, amax from ramp_x0 + ramp_w */
void g_hgrad(int x0, int y0, int x1, int y1, uint32_t c, int amax, int rx, int rw)
{
	int par[8];

	if ((amax = tmod(amax, x0, y0, x1, y1)) <= 0)
		return;
	par[0] = x0; par[1] = y0; par[2] = x1; par[3] = y1; par[4] = (int)c; par[5] = amax; par[6] = rx; par[7] = rw;

	if (!op(2, x0, y0, x1, y1, par, sizeof(par), NULL))
		return;
	FOR_CLIPS(x0, y0, x1, y1, r)
		for (int x = r.x0; x < r.x1; x++) {
			int t = (x - rx) * 256 / (rw > 0 ? rw : 1), s, a;

			t = t < 0 ? 0 : t > 256 ? 256 : t;
			s = t * t * (768 - 2 * t) >> 16;		/* smoothstep, 0..256 */
			a = amax * s >> 8;
			if (a <= 0)
				continue;
			for (int y = r.y0; y < r.y1; y++)
				cv[(size_t)y * SW + x] = over(cv[(size_t)y * SW + x], c, (unsigned)a);
		}
}

/* Coverage (0..255) of a capsule segment for pixel centres in clip r, max-combined into m.
 * Coordinates in 1/16 px; hw = half width; caps: 1 round, 0 butt (square at the end point). */
static void seg_cov(uint8_t *m, int stride, rect r, int ax, int ay, int bx, int by, int hw, int capa, int capb)
{
	int64_t dx = bx - ax, dy = by - ay;
	unsigned len = isqrt64((uint64_t)(dx * dx + dy * dy));
	int32_t ux, uy, lim = hw + 16;

	if (!len) {
		capa = capb = 1;
		ux = 65536; uy = 0;
	} else {
		ux = (int32_t)(dx * 65536 / (int64_t)len);
		uy = (int32_t)(dy * 65536 / (int64_t)len);
	}
	/* only the segment's own box inside the clip (a light path's box is much larger) */
	int X0 = ((ax < bx ? ax : bx) - lim) >> 4, X1 = (((ax > bx ? ax : bx) + lim) >> 4) + 2;
	int Y0 = ((ay < by ? ay : by) - lim) >> 4, Y1 = (((ay > by ? ay : by) + lim) >> 4) + 2;

	if (X0 < r.x0) X0 = r.x0;
	if (Y0 < r.y0) Y0 = r.y0;
	if (X1 > r.x1) X1 = r.x1;
	if (Y1 > r.y1) Y1 = r.y1;
	/* Bit-for-bit exact fast path for horizontal segments (Settings lightpaths, beam, rules). */
	if (ay == by && len) {
		if (bx < ax) {
			int t = ax; ax = bx; bx = t;
			t = capa; capa = capb; capb = t;
		}
		for (int y = Y0; y < Y1; y++) {
			int ry = y * 16 + 8 - PIL_OFS - ay;
			int ac = ry < 0 ? -ry : ry;
			if (ac > lim) continue;
			uint8_t *row = m + (size_t)(y - r.y0) * stride - r.x0;
			int body_cov = hw + 8 - ac;
			for (int x = X0; x < X1; x++) {
				int rx = x * 16 + 8 - PIL_OFS - ax, cov;
				if (rx < -lim || rx > (int)len + lim) continue;
				if (rx < 0) {
					if (capa) cov = hw + 8 - (int)isqrt((uint32_t)(rx * rx + ry * ry));
					else cov = rx + 8 < body_cov ? rx + 8 : body_cov;
				} else if (rx > (int)len) {
					if (capb) {
						int ex = rx - (int)len;
						cov = hw + 8 - (int)isqrt((uint32_t)(ex * ex + ry * ry));
					} else {
						int ec = (int)len - rx + 8;
						cov = ec < body_cov ? ec : body_cov;
					}
				} else {
					cov = body_cov;
					if (!capa && rx + 8 < cov) cov = rx + 8;
					if (!capb && (int)len - rx + 8 < cov) cov = (int)len - rx + 8;
				}
				if (cov <= 0) continue;
				cov = cov >= 16 ? 255 : cov * 16;
				if (cov > row[x]) row[x] = (uint8_t)cov;
			}
		}
		return;
	}
	for (int y = Y0; y < Y1; y++) {
		int ry = y * 16 + 8 - PIL_OFS - ay, xa = X0, xb = X1;
		uint8_t *row = m + (size_t)(y - r.y0) * stride - r.x0;

		/* Only the row's stretch across the capsule: a slanted segment's box is mostly
		 * empty (Home's rays). Every pixel the test below can pass has |ac| <= lim, i.e.
		 * ry*ux - rx*uy in [-lim*65536, (lim+1)*65536): solved for rx with a pixel of
		 * margin on both sides, then the same test decides each pixel as before. */
		if (uy) {
			int64_t c = (int64_t)ry * ux, q0 = (c + (int64_t)lim * 65536) / uy, q1 = (c - (int64_t)(lim + 1) * 65536) / uy;
			int64_t lo = (q0 < q1 ? q0 : q1) - 1 - (8 - PIL_OFS - ax), hi = (q0 < q1 ? q1 : q0) + 1 - (8 - PIL_OFS - ax);
			int64_t fa = (lo >> 4) - 1, fb = (hi >> 4) + 2;

			if (fa > xa) xa = fa > X1 ? X1 : (int)fa;
			if (fb < xb) xb = fb < X0 ? X0 : (int)fb;
		}
		for (int x = xa; x < xb; x++) {
			int rx = x * 16 + 8 - PIL_OFS - ax, cov;
			int32_t al = (int32_t)(((int64_t)rx * ux + (int64_t)ry * uy) >> 16);
			int32_t ac = (int32_t)(((int64_t)ry * ux - (int64_t)rx * uy) >> 16);

			if (ac < 0) ac = -ac;
			if (ac > lim || al < -lim || al > (int32_t)len + lim)
				continue;
			if (al < 0) {
				if (capa)
					cov = hw + 8 - (int)isqrt((uint32_t)(rx * rx + ry * ry));
				else {
					cov = hw + 8 - ac;
					if (al + 8 < cov) cov = al + 8;
				}
			} else if (al > (int32_t)len) {
				if (capb) {
					int ex = rx - (int)(bx - ax), ey = ry - (int)(by - ay);

					cov = hw + 8 - (int)isqrt((uint32_t)(ex * ex + ey * ey));
				} else {
					cov = hw + 8 - ac;
					if ((int)len - al + 8 < cov) cov = (int)len - al + 8;
				}
			} else {
				cov = hw + 8 - ac;
				if (!capa && al + 8 < cov) cov = al + 8;
				if (!capb && (int)len - al + 8 < cov) cov = (int)len - al + 8;
			}
			if (cov <= 0)
				continue;
			cov = cov >= 16 ? 255 : cov * 16;
			if (cov > row[x])
				row[x] = (uint8_t)cov;
		}
	}
}

static void pts_bbox(const int *pts, int n, int pad16, int *b)
{
	int i, x0 = pts[0], y0 = pts[1], x1 = pts[0], y1 = pts[1];

	for (i = 1; i < n; i++) {
		if (pts[2 * i] < x0) x0 = pts[2 * i];
		if (pts[2 * i] > x1) x1 = pts[2 * i];
		if (pts[2 * i + 1] < y0) y0 = pts[2 * i + 1];
		if (pts[2 * i + 1] > y1) y1 = pts[2 * i + 1];
	}
	b[0] = (x0 - pad16) >> 4; b[1] = (y0 - pad16) >> 4;
	b[2] = ((x1 + pad16) >> 4) + 2; b[3] = ((y1 + pad16) >> 4) + 2;
}

void g_line(const int *pts, int n, int w16, uint32_t c, int a, int cap)
{
	int b[4], par[8] = { w16, (int)c, a, cap }, i;

	if (n < 2)
		return;
	pts_bbox(pts, n, w16 / 2 + 16, b);
	if ((a = tmod(a, b[0], b[1], b[2], b[3])) <= 0)
		return;
	par[2] = a;
	if (!drawing) {
		/* One record per segment: when only part of a light path moves (the row line after a
		 * row change, the bend in the gutter), only those segments' boxes become dirty. The
		 * drawing below always covers the whole polyline (the union), clipped to the dirty
		 * rectangles, so joints stay right. */
		for (i = 0; i + 1 < n; i++) {
			memcpy(par + 4, pts + 2 * i, sizeof(int) * 4);
			par[3] = cap | (i > 0) << 1 | (i + 2 < n) << 2;
			pts_bbox(pts + 2 * i, 2, w16 / 2 + 16, b);
			op(3, b[0], b[1], b[2], b[3], par, sizeof(par), NULL);
		}
		return;
	}
	pts_bbox(pts, n, w16 / 2 + 16, b);
	if (!op(3, b[0], b[1], b[2], b[3], par, sizeof(par), NULL) || a <= 0)
		return;
	if (w16 < 24)
		cap = 0;			/* like the generator: thin lines get no round caps */
	{
		/* each segment's own box: a light path is L-shaped, its overall box mostly empty
		 * (at most 16 segments; the menu's longest path has 3) */
		int sb[16][4], ns = n - 1 < 16 ? n - 1 : 16;

		for (i = 0; i < ns; i++)
			pts_bbox(pts + 2 * i, 2, w16 / 2 + 16, sb[i]);
		FOR_CLIPS_NOMARK(b[0], b[1], b[2], b[3], r) {
			int sw = r.x1 - r.x0;

			for (i = 0; i < ns; i++) {
				rect sr = { sb[i][0], sb[i][1], sb[i][2], sb[i][3] }, t;

				if (isect(&t, sr, r))
					mark_occ(t);
			}
			for (int y = r.y0; y < r.y1; y++) {		/* clear only what segments may write */
				int x0 = r.x1, x1 = r.x0;

				for (i = 0; i < ns; i++)
					if (y >= sb[i][1] && y < sb[i][3]) {
						if (sb[i][0] < x0) x0 = sb[i][0];
						if (sb[i][2] > x1) x1 = sb[i][2];
					}
				x0 = x0 < r.x0 ? r.x0 : x0;
				x1 = x1 > r.x1 ? r.x1 : x1;
				if (x1 > x0)
					memset(scratch + (size_t)(y - r.y0) * sw + (x0 - r.x0), 0, (size_t)(x1 - x0));
			}
			for (i = 0; i < ns; i++)
				seg_cov(scratch, sw, r, pts[2 * i], pts[2 * i + 1], pts[2 * i + 2], pts[2 * i + 3], w16 / 2,
					i > 0 || cap, i + 2 < n || cap);
			stat_touch -= area(r);			/* count what is really visited */
			for (int y = r.y0; y < r.y1; y++) {
				int x0 = r.x1, x1 = r.x0;
				uint32_t *p = cv + (size_t)y * SW;
				const uint8_t *m = scratch + (size_t)(y - r.y0) * sw - r.x0;

				for (i = 0; i < ns; i++)
					if (y >= sb[i][1] && y < sb[i][3]) {
						if (sb[i][0] < x0) x0 = sb[i][0];
						if (sb[i][2] > x1) x1 = sb[i][2];
					}
				x0 = x0 < r.x0 ? r.x0 : x0;
				x1 = x1 > r.x1 ? r.x1 : x1;
				if (x1 > x0)
					stat_touch += x1 - x0;
				for (int x = x0; x < x1; x++)
					if (m[x])
						p[x] = over(p[x], c, mul255(m[x], (unsigned)a));
			}
		}
	}
}

void g_line2(int x0, int y0, int x1, int y1, int w16, uint32_t c, int a, int cap)
{
	int p[4] = { x0, y0, x1, y1 };

	g_line(p, 2, w16, c, a, cap);
}

/* a line whose colour runs from c0 to c1 (Home's lit ray): round caps */
void g_gline(int ax, int ay, int bx, int by, int w16, uint32_t c0, uint32_t c1, int a)
{
	int par[8] = { ax, ay, bx, by, w16, (int)c0, (int)c1, a }, b[4], p[4] = { ax, ay, bx, by };
	int64_t dx = bx - ax, dy = by - ay;
	unsigned len = isqrt64((uint64_t)(dx * dx + dy * dy));

	pts_bbox(p, 2, w16 / 2 + 16, b);
	if ((a = tmod(a, b[0], b[1], b[2], b[3])) <= 0)
		return;
	par[7] = a;
	if (!op(4, b[0], b[1], b[2], b[3], par, sizeof(par), NULL) || !len)
		return;
	FOR_CLIPS(b[0], b[1], b[2], b[3], r) {
		int sw = r.x1 - r.x0;
		int32_t ux = (int32_t)(dx * 65536 / (int64_t)len), uy = (int32_t)(dy * 65536 / (int64_t)len);

		memset(scratch, 0, (size_t)sw * (r.y1 - r.y0));
		seg_cov(scratch, sw, r, ax, ay, bx, by, w16 / 2, 1, 1);
		for (int y = r.y0; y < r.y1; y++) {
			uint32_t *px = cv + (size_t)y * SW + r.x0;
			const uint8_t *m = scratch + (size_t)(y - r.y0) * sw;

			for (int x = 0; x < sw; x++) {
				int rx, ry, t;

				if (!m[x])
					continue;
				rx = (r.x0 + x) * 16 + 8 - PIL_OFS - ax; ry = y * 16 + 8 - PIL_OFS - ay;
				t = (int)((((int64_t)rx * ux + (int64_t)ry * uy) >> 16) * 256 / (int)len);
				t = t < 0 ? 0 : t > 256 ? 256 : t;
				px[x] = over(px[x], mix(c0, c1, t), mul255(m[x], (unsigned)a));
			}
		}
	}
}

/* A swell of light along a line (the idle pulses: light that travels as light, not a dot).
 * Alpha a * bump(s), s = the position along the line in 1/4096 of its length; the bump is a
 * smooth hump around `at` reaching `hw` to either side (both 1/4096; `at` may lie beyond the
 * ends). Recorded in NSW pieces, only those the bump reaches: as it moves, only they are
 * erased and drawn again, and a dark line costs nothing. */
#define NSW 16
void g_swell(int ax, int ay, int bx, int by, int w16, uint32_t c, int a, int at, int hw)
{
	int par[10] = { ax, ay, bx, by, w16, (int)c, a, at, hw, -1 }, b[4], p[4], i, s0, s1;
	int64_t dx = bx - ax, dy = by - ay;
	unsigned len = isqrt64((uint64_t)(dx * dx + dy * dy));

	if (hw <= 0 || !len || at + hw <= 0 || at - hw >= 4096)
		return;
	s0 = at - hw > 0 ? at - hw : 0;			/* the lit stretch */
	s1 = at + hw < 4096 ? at + hw : 4096;
	p[0] = ax + (int)(dx * s0 / 4096); p[1] = ay + (int)(dy * s0 / 4096);
	p[2] = ax + (int)(dx * s1 / 4096); p[3] = ay + (int)(dy * s1 / 4096);
	pts_bbox(p, 2, w16 / 2 + 16, b);
	if ((a = tmod(a, b[0], b[1], b[2], b[3])) <= 0)
		return;
	par[6] = a;
	if (!drawing) {
		for (i = 0; i < NSW; i++) {
			int q[4], qb[4], e0 = i * 4096 / NSW, e1 = (i + 1) * 4096 / NSW;

			if (e1 <= at - hw || e0 >= at + hw)
				continue;			/* dark here */
			q[0] = ax + (int)(dx * e0 / 4096); q[1] = ay + (int)(dy * e0 / 4096);
			q[2] = ax + (int)(dx * e1 / 4096); q[3] = ay + (int)(dy * e1 / 4096);
			pts_bbox(q, 2, w16 / 2 + 16, qb);
			par[9] = i;
			op(13, qb[0], qb[1], qb[2], qb[3], par, sizeof(par), NULL);
		}
		return;
	}
	if (!op(13, b[0], b[1], b[2], b[3], par, sizeof(par), NULL))
		return;
	FOR_CLIPS(b[0], b[1], b[2], b[3], r) {
		int sw = r.x1 - r.x0;
		int32_t ux = (int32_t)(dx * 65536 / (int64_t)len), uy = (int32_t)(dy * 65536 / (int64_t)len);

		memset(scratch, 0, (size_t)sw * (r.y1 - r.y0));
		seg_cov(scratch, sw, r, p[0], p[1], p[2], p[3], w16 / 2, 1, 1);	/* the lit stretch only */
		for (int y = r.y0; y < r.y1; y++) {
			uint32_t *px = cv + (size_t)y * SW + r.x0;
			const uint8_t *m = scratch + (size_t)(y - r.y0) * sw;

			for (int x = 0; x < sw; x++) {
				int rx, ry, s, d, k;

				if (!m[x])
					continue;
				rx = (r.x0 + x) * 16 + 8 - PIL_OFS - ax; ry = y * 16 + 8 - PIL_OFS - ay;
				s = (int)((((int64_t)rx * ux + (int64_t)ry * uy) >> 16) * 4096 / (int)len);
				d = s > at ? s - at : at - s;
				if (d >= hw)
					continue;
				k = (hw - d) * 256 / hw;
				k = k * k * (768 - 2 * k) >> 16;	/* smoothstep: a soft hump */
				if (k > 0)
					px[x] = over(px[x], c, mul255(m[x], (unsigned)(a * k >> 8)));
			}
		}
	}
}

void g_lightpath(const int *pts, int n, int a)
{
	int q[16], m = n, ex = GT.exempt;

	if (GT.on && !GT.exempt && GT.grow < 256 && n >= 2 && n <= 8) {
		/* a transition: the light grows from (or retracts to) its start, at the screen edge */
		int len[8], tot = 0, want, i;

		for (i = 0; i + 1 < n; i++) {
			int dx = pts[2 * i + 2] - pts[2 * i], dy = pts[2 * i + 3] - pts[2 * i + 1];

			len[i] = (int)isqrt((uint32_t)(dx * dx + dy * dy));
			tot += len[i];
		}
		want = (int)((int64_t)tot * GT.grow >> 8);
		if (want <= 0)
			return;
		q[0] = pts[0]; q[1] = pts[1];
		for (i = 0, m = 1; i + 1 < n && want > 0; i++, m++) {
			int k = want >= len[i] || !len[i] ? 256 : want * 256 / len[i];

			q[2 * m] = pts[2 * i] + (pts[2 * i + 2] - pts[2 * i]) * k / 256;
			q[2 * m + 1] = pts[2 * i + 1] + (pts[2 * i + 3] - pts[2 * i + 1]) * k / 256;
			want -= len[i];
		}
		pts = q;
		GT.exempt = 1;				/* it grows instead of fading */
	}
	g_line(pts, m, F(11), C_BEAM, a * 14 / 255, 1);		/* 5.5 % */
	g_line(pts, m, F(6), C_BEAM, a * 33 / 255, 1);		/* 13 % */
	g_line(pts, m, F(2.2), C_BEAM, a, 1);
	GT.exempt = ex;
}

/* Coverage of a disc of radius r16 (pixel centres, 1/16 px), 0..16 */
static inline int disc_cov(int r16, int d16) { int c = r16 + 8 - d16; return c < 0 ? 0 : c > 16 ? 16 : c; }

/* integer atan2 in 1/4096 turn, clockwise from 12 o'clock (screen y down) */
static int iturn(int x, int y)
{
	int ax = x < 0 ? -x : x, ay = y < 0 ? -y : y, t, q;

	if (!ax && !ay)
		return 0;
	/* first octant angle of (max, min): atan(t) ~ t*pi/4 + 0.273 t (1 - t), in 1/4096 turn */
	if (ax >= ay) { t = ay * 1024 / ax; q = (t * 512 + 178 * t * (1024 - t) / 1024) / 1024; }
	else { t = ax * 1024 / ay; q = 1024 - (t * 512 + 178 * t * (1024 - t) / 1024) / 1024; }
	/* q = angle from the x axis toward the y axis in the quadrant, 0..1024 */
	if (x >= 0 && y < 0) return 1024 - q;		/* upper right: from 12 o'clock */
	if (x >= 0) return 1024 + q;			/* lower right */
	if (y >= 0) return 3072 - q;			/* lower left */
	return 3072 + q;				/* upper left */
}

static void ring_impl(int type, int cx, int cy, int r16, int w16, int turn, uint32_t c, int a)
{
	int par[7] = { cx, cy, r16, w16, turn, (int)c, a };
	int R = (r16 >> 4) + 3, x0 = (cx >> 4) - R, y0 = (cy >> 4) - R, x1 = (cx >> 4) + R + 2, y1 = (cy >> 4) + R + 2;
	int rin = w16 ? r16 - w16 : -1000;
	int64_t lo = rin - 16 > 0 ? (int64_t)(rin - 16) * (rin - 16) : 0, hi = (int64_t)(r16 + 16) * (r16 + 16);

	if ((a = tmod(a, x0, y0, x1, y1)) <= 0)
		return;
	par[6] = a;
	if (!op(type, x0, y0, x1, y1, par, sizeof(par), NULL) || a <= 0)
		return;
	cx += PIL_OFS; cy += PIL_OFS; r16 += PIL_OFS; rin += PIL_OFS;
	lo = rin - 16 > 0 ? (int64_t)(rin - 16) * (rin - 16) : 0;
	hi = (int64_t)(r16 + 16) * (r16 + 16);
	/* floor(sqrt(d2)) <= r16-8 and >= rin+8 gives full coverage.
	 * Only the antialiased boundary needs the exact distance. */
	int64_t solid_hi = r16 >= 8 ? (int64_t)(r16 - 7) * (r16 - 7) : 0;
	int64_t solid_lo = w16 && rin + 8 > 0 ? (int64_t)(rin + 8) * (rin + 8) : 0;
	FOR_CLIPS(x0, y0, x1, y1, r)
		for (int y = r.y0; y < r.y1; y++) {
			int dy = y * 16 + 8 - cy, xa, xb, ia = 1, ib = 0, s;
			int64_t dy2 = (int64_t)dy * dy;
			uint32_t *p = cv + (size_t)y * SW;

			/* only the row's span of the annulus: no visit to the corners or the hole
			 * (conservative bounds; the test below decides each pixel as before) */
			if (dy2 > hi)
				continue;
			s = (int)isqrt64((uint64_t)(hi - dy2));
			xa = ((cx - 8 - s) >> 4) - 1;
			xb = ((cx - 8 + s) >> 4) + 1;
			if (lo > dy2 + 1) {
				s = (int)isqrt64((uint64_t)(lo - dy2 - 1));
				ia = ((cx - 8 - s) >> 4) + 1;
				ib = ((cx - 8 + s) >> 4) - 1;
			}
			if (xa < r.x0) xa = r.x0;
			if (xb > r.x1 - 1) xb = r.x1 - 1;
			for (int x = xa; x <= xb; x++) {
				int dx, d, cov;
				int64_t d2;

				if (x >= ia && x <= ib) {	/* the hole */
					x = ib;
					continue;
				}
				dx = x * 16 + 8 - cx;
				d2 = (int64_t)dx * dx + dy2;
				if (d2 > hi || d2 < lo)
					continue;
				if (d2 >= solid_lo && d2 < solid_hi) {
					cov = 16;
				} else {
					d = (int)isqrt((uint32_t)d2);
					cov = disc_cov(r16, d) - (w16 ? disc_cov(rin, d) : 0);
				}
				if (cov <= 0)
					continue;
				if (turn < 4096 && iturn(dx, dy) > turn)
					continue;
				p[x] = over(p[x], c, mul255(cov >= 16 ? 255 : (unsigned)cov * 16, (unsigned)a));
			}
		}
}

/* PIL-style ring: the stroke lies inside the radius (outer edge r, inner edge r - w) */
void g_ring(int cx, int cy, int r16, int w16, uint32_t c, int a) { ring_impl(5, cx, cy, r16, w16, 4096, c, a); }
void g_disc(int cx, int cy, int r16, uint32_t c, int a) { ring_impl(6, cx, cy, r16, 0, 4096, c, a); }
void g_arc(int cx, int cy, int r16, int w16, int frac, uint32_t c, int a)
{
	if (frac > 0)
		ring_impl(7, cx, cy, r16, w16, frac, c, a);
}

/* rounded rectangle, PIL-style: an outline of width w lies inside the box; w16 = 0 fills */
void g_rrect(int x0, int y0, int x1, int y1, int rad, int w16, uint32_t c, int a)
{
	int par[8] = { x0, y0, x1, y1, rad, w16, (int)c, a };
	int hx = (x1 - x0) * 8 + PIL_OFS, hy = (y1 - y0) * 8 + PIL_OFS, cx = (x0 + x1) * 8 + PIL_OFS, cy = (y0 + y1) * 8 + PIL_OFS;
	int r16 = rad * 16;

	if ((a = tmod(a, x0, y0, x1, y1)) <= 0)
		return;
	par[7] = a;

	if (!op(8, x0 - 1, y0 - 1, x1 + 1, y1 + 1, par, sizeof(par), NULL) || a <= 0)
		return;
	FOR_CLIPS(x0 - 1, y0 - 1, x1 + 1, y1 + 1, r)
		for (int y = r.y0; y < r.y1; y++) {
			int qy = (y * 16 + 8 - cy);
			uint32_t *p = cv + (size_t)y * SW;

			qy = (qy < 0 ? -qy : qy) - (hy - r16);
			for (int x = r.x0; x < r.x1; x++) {
				int qx = x * 16 + 8 - cx, d, co, ci;

				qx = (qx < 0 ? -qx : qx) - (hx - r16);
				if (qx > 0 && qy > 0)
					d = (int)isqrt((uint32_t)(qx * qx + qy * qy)) - r16;
				else
					d = (qx > qy ? qx : qy) - r16;
				co = 8 - d; co = co < 0 ? 0 : co > 16 ? 16 : co;
				if (w16) {
					ci = 8 - (d + w16); ci = ci < 0 ? 0 : ci > 16 ? 16 : ci;
					co -= ci;
				}
				if (co > 0)
					p[x] = over(p[x], c, mul255(co >= 16 ? 255 : (unsigned)co * 16, (unsigned)a));
			}
		}
}

void g_mask(const struct mask *m, int x, int y, uint32_t c, int a)
{
	int par[5] = { x, y, (int)c, a, 0 }, X, Y;

	if (!m)
		return;
	par[4] = (int)(intptr_t)m;
	X = x + m->ox; Y = y + m->oy;
	if ((a = tmod(a, X, Y, X + m->w, Y + m->h)) <= 0)
		return;
	par[3] = a;
	if (!op(9, X, Y, X + m->w, Y + m->h, par, sizeof(par), NULL) || a <= 0)
		return;
	FOR_CLIPS(X, Y, X + m->w, Y + m->h, r)
		for (int yy = r.y0; yy < r.y1; yy++) {
			const uint8_t *s = m->a + (size_t)(yy - Y) * m->w - X;
			uint32_t *p = cv + (size_t)yy * SW;

			for (int xx = r.x0; xx < r.x1; xx++)
				if (s[xx])
					p[xx] = over(p[xx], c, a >= 255 ? s[xx] : mul255(s[xx], (unsigned)a));
		}
}

void g_icon(const char *name, int s10, int w10, int cx, int cy, uint32_t c, int a)
{
	g_mask(icon_get(name, s10, w10), cx, cy, c, a);
}

/* ---------------------------------------------------------------- photos
 * A decoded picture (straight ARGB) resampled into the canvas: display pixel (X, Y) of the output
 * rectangle at ox0, oy0 shows the picture around u0 + (X - ox0 + 1/2) * sx, v0 + (Y - oy0 + 1/2) * sy
 * (16.16 picture coordinates; picture pixel i covers [i, i + 1)).
 *   1:1 (unit steps, whole-pixel offsets) copies the pixels;
 *   enlarging, and reducing by less than half, interpolates bilinearly between the four nearest
 *   pixel centres (8-bit weights, two channels per 32-bit word: R and B, A and G);
 *   reducing by half or more averages all pixels under the display pixel by their coverage
 *   (box filter), so fine detail does not alias.
 * Translucent pixels are premultiplied before they are mixed; an opaque row costs no alpha work. */
#define PH_M 0x00ff00ffu
#define PH_R 0x00800080u	/* 1/2 in both lanes, for rounding */

/* bilinear: per canvas column the picture column left of the sample (as a byte offset) and the
 * weight of the one right of it (0..256, in both halves of the word); two picture rows interpolated
 * across (premultiplied), which picture rows they are and whether they are opaque. The box filter
 * keeps its sums in ph_row. */
static struct { uint32_t o, w; } ph_x[SW];
static int ph_xi[SW];				/* picture column (nearest) */
static uint32_t ph_row[2][SW];
static int ph_rowj[2], ph_rowo[2];

static inline uint32_t ph_pm(uint32_t c)	/* straight to premultiplied */
{
	return c >= 0xff000000u ? c : over0(c & 0xffffff, c >> 24);
}

/* the sample point t (16.16, between pixel centres) on an axis of n pixels: the pixel before it and
 * the weight of the next (0..256), clamped to the edge pixels */
static inline void ph_tap(int64_t t, int n, int *i, unsigned *f)
{
	if (t <= 0 || n < 2) {
		*i = 0; *f = 0;
	} else if (t >= (int64_t)(n - 1) << 16) {
		*i = n - 2; *f = 256;
	} else {
		*i = (int)(t >> 16); *f = (unsigned)(t >> 8) & 255;
	}
}

/* a + (b - a) * f / 256 per channel, rounded (f 0..256) */
#if defined(__mips_dspr2)
typedef signed char ph_v4i8 __attribute__((vector_size(4)));
typedef short ph_v2i16 __attribute__((vector_size(4)));
static inline uint32_t ph_lerp(uint32_t a, uint32_t b, uint32_t w0, uint32_t w1)	/* w0 = 256 - f, w1 = f, in both halves */
{
	ph_v2i16 r = (ph_v2i16)PH_R, hi, lo;
	ph_v4i8 v;
	uint32_t o;

	hi = __builtin_mips_addu_ph(__builtin_mips_addu_ph(__builtin_mips_muleu_s_ph_qbl((ph_v4i8)a, (ph_v2i16)w0),
							   __builtin_mips_muleu_s_ph_qbl((ph_v4i8)b, (ph_v2i16)w1)), r);
	lo = __builtin_mips_addu_ph(__builtin_mips_addu_ph(__builtin_mips_muleu_s_ph_qbr((ph_v4i8)a, (ph_v2i16)w0),
							   __builtin_mips_muleu_s_ph_qbr((ph_v4i8)b, (ph_v2i16)w1)), r);
	v = __builtin_mips_precrq_qb_ph(hi, lo);
	memcpy(&o, &v, 4);
	return o;
}
#else
static inline uint32_t ph_lerp(uint32_t a, uint32_t b, uint32_t w0, uint32_t w1)
{
	uint32_t ar = a & PH_M, ag = a >> 8 & PH_M, f = w1 & 0xffff;

	(void)w0;
	return (((ar << 8) + ((b & PH_M) - ar) * f + PH_R) >> 8 & PH_M) |
	       (((ag << 8) + ((b >> 8 & PH_M) - ag) * f + PH_R) & ~PH_M);
}
#endif

/* picture row s interpolated across into ph_row[slot] for the canvas columns x0..x1-1 (s1: the
 * pixels one to the right, or s itself for a picture one pixel wide) */
static void ph_hrow(const uint32_t *s, const uint32_t *s1, int slot, int x0, int x1)
{
	uint32_t *o = ph_row[slot], all = 0xffffffffu;
	int x;

	for (x = x0; x < x1; x++) {
		uint32_t a = *(const uint32_t *)((const char *)s + ph_x[x].o);
		uint32_t b = *(const uint32_t *)((const char *)s1 + ph_x[x].o), w1 = ph_x[x].w;

		all &= a & b;
		o[x] = ph_lerp(a, b, 0x01000100u - w1, w1);
	}
	ph_rowo[slot] = all >= 0xff000000u;
	if (!ph_rowo[slot])
		for (x = x0; x < x1; x++) {
			uint32_t a = *(const uint32_t *)((const char *)s + ph_x[x].o);
			uint32_t b = *(const uint32_t *)((const char *)s1 + ph_x[x].o), w1 = ph_x[x].w;

			o[x] = ph_lerp(ph_pm(a), ph_pm(b), 0x01000100u - w1, w1);
		}
}

/* the slot holding picture row j (interpolated across), made if needed in the slot not holding keep */
static int ph_slot(const uint32_t *px, int width, int j, int keep, int x0, int x1)
{
	int slot = ph_rowj[0] == j ? 0 : ph_rowj[1] == j ? 1 : -1;

	if (slot < 0) {
		slot = ph_rowj[0] == keep;
		ph_hrow(px + (size_t)j * width, px + (size_t)j * width + (width > 1), slot, x0, x1);
		ph_rowj[slot] = j;
	}
	return slot;
}

/* nearest pixel at the top left of each display pixel: 1:1, and the way out when memory is short */
static __attribute__((noinline)) void ph_nearest(const uint32_t *px, int width, int height,
		int ox0, int oy0, int ow, int oh, int64_t u0, int64_t v0, int64_t sx, int64_t sy)
{
	int cx0 = ox0 < 0 ? 0 : ox0, cx1 = ox0 + ow > SW ? SW : ox0 + ow;
	int copy = sx == 65536 && !(u0 & 0xffff), dx = (int)(u0 >> 16) - ox0;

	if (!copy)
		for (int x = cx0; x < cx1; x++) {
			int64_t v = (u0 + (int64_t)(x - ox0) * sx) >> 16;
			ph_xi[x] = v < width ? (int)v : width - 1;
		}
	FOR_CLIPS(ox0, oy0, ox0 + ow, oy0 + oh, r)
		for (int y = r.y0; y < r.y1; y++) {
			int64_t v = (v0 + (int64_t)(y - oy0) * sy) >> 16;
			const uint32_t *row = px + (size_t)(v < height ? v : height - 1) * width;
			uint32_t *out = cv + (size_t)y * SW;

			if (copy)
				for (int x = r.x0; x < r.x1; x++) {
					uint32_t c = row[x + dx];

					out[x] = (c >> 24) == 255 ? c : over(out[x], c & 0xffffff, c >> 24);
				}
			else
				for (int x = r.x0; x < r.x1; x++) {
					uint32_t c = row[ph_xi[x]];

					out[x] = (c >> 24) == 255 ? c : over(out[x], c & 0xffffff, c >> 24);
				}
		}
}

/* where resampled pixels go: canvas pixel (x, y) at p[(y - y0) * stride + x - x0]; comp: blended
 * over what the canvas holds, else stored as they are (premultiplied: the pan cache below) */
struct ph_dst { uint32_t *p; int stride, x0, y0, comp; };

static inline uint32_t *ph_out(const struct ph_dst *d, int y)
{
	return d->p + (size_t)(y - d->y0) * (size_t)d->stride - d->x0;
}

/* the dirty parts of the canvas rectangle x0..x1, y0..y1 (at most one per dirty rectangle) */
static int ph_clips(int x0, int y0, int x1, int y1, rect *o)
{
	int n = 0;

	FOR_CLIPS(x0, y0, x1, y1, r)
		o[n++] = r;
	return n;
}

static rect ph_bounds(const rect *rs, int n)
{
	rect b = rs[0];

	for (int i = 1; i < n; i++)
		b = runion(b, rs[i]);
	return b;
}

/* bilinear into the canvas rectangles rs[0..nr-1] of d; 1 if a pixel may be translucent. A
 * pixel's value depends only on its own sample position (u0, v0 + its distance from ox0, oy0 in
 * steps), not on the rectangles: the pan cache relies on that. */
static __attribute__((noinline)) int ph_bilinear(const uint32_t *px, int width, int height, int ox0, int oy0,
		int64_t u0, int64_t v0, int64_t sx, int64_t sy, const rect *rs, int nr, const struct ph_dst *d)
{
	rect bb;
	int x, tr = 0;
	int64_t t;

	if (nr <= 0)
		return 0;
	bb = ph_bounds(rs, nr);
	t = u0 + sx / 2 - 32768 + (int64_t)(bb.x0 - ox0) * sx;
	for (x = bb.x0; x < bb.x1; x++, t += sx) {
		unsigned f;
		int i;

		ph_tap(t, width, &i, &f);
		ph_x[x].o = (uint32_t)i * 4;
		ph_x[x].w = f * 0x10001u;
	}
	for (int k = 0; k < nr; k++) {
		rect r = rs[k];

		ph_rowj[0] = ph_rowj[1] = -1;
		for (int y = r.y0; y < r.y1; y++) {
			uint32_t *out = ph_out(d, y), w0, w1, w2, w3;
			const uint32_t *a, *b;
			unsigned fy, fy2;
			int j, j1, j2, sa, sb;

			ph_tap(v0 + sy / 2 - 32768 + (int64_t)(y - oy0) * sy, height, &j, &fy);
			j1 = j + 1 < height ? j + 1 : j;
			sa = ph_slot(px, width, j, j1, r.x0, r.x1);
			sb = ph_slot(px, width, j1, j, r.x0, r.x1);
			a = ph_row[sa];
			b = ph_row[sb];
			w1 = fy * 0x10001u;
			w0 = 0x01000100u - w1;
			/* down: between the two rows; two display rows at once when the next one falls between
			 * the same picture rows */
			if (!ph_rowo[sa] || !ph_rowo[sb]) {
				tr = 1;
				if (d->comp)
					for (x = r.x0; x < r.x1; x++)
						out[x] = over_pm(out[x], ph_lerp(a[x], b[x], w0, w1), 255);
				else
					for (x = r.x0; x < r.x1; x++)
						out[x] = ph_lerp(a[x], b[x], w0, w1);
				continue;
			}
			j2 = -1;
			if (y + 1 < r.y1)
				ph_tap(v0 + sy / 2 - 32768 + (int64_t)(y + 1 - oy0) * sy, height, &j2, &fy2);
			if (j2 == j) {
				uint32_t *out2 = ph_out(d, y + 1);

				w3 = fy2 * 0x10001u;
				w2 = 0x01000100u - w3;
				for (x = r.x0; x < r.x1; x++) {
					uint32_t p = a[x], q = b[x];

					out[x] = ph_lerp(p, q, w0, w1);
					out2[x] = ph_lerp(p, q, w2, w3);
				}
				y++;
			} else {
				for (x = r.x0; x < r.x1; x++)
					out[x] = ph_lerp(a[x], b[x], w0, w1);
			}
		}
	}
	return tr;
}

/* box filter along one axis: display pixel o covers [u + o * s, u + (o + 1) * s) of the picture;
 * the pixels under it get weights by coverage that sum to 256 */
struct ph_span { int i, n, w; };	/* first picture pixel, how many, index of the first weight */

static void ph_box_axis(int64_t u, int64_t s, int n, int cnt, struct ph_span *t, uint16_t *w)
{
	int64_t lim = (int64_t)n << 16;
	int m = 0;

	for (int o = 0; o < cnt; o++, u += s) {
		int64_t a = u < 0 ? 0 : u, b = u + s > lim ? lim : u + s, cum = 0;
		unsigned prev = 0;

		if (b <= a) {	/* (only after rounding at an edge) */
			t[o] = (struct ph_span){ a >> 16 < n ? (int)(a >> 16) : n - 1, 1, m };
			w[m++] = 256;
			continue;
		}
		t[o] = (struct ph_span){ (int)(a >> 16), (int)((b - 1) >> 16) - (int)(a >> 16) + 1, m };
		for (int i = t[o].i; i < t[o].i + t[o].n; i++) {
			int64_t lo = (int64_t)i << 16 > a ? (int64_t)i << 16 : a;
			int64_t hi = (int64_t)(i + 1) << 16 < b ? (int64_t)(i + 1) << 16 : b;
			unsigned W;

			cum += hi - lo;
			W = (unsigned)((cum * 256 + (b - a) / 2) / (b - a));
			w[m++] = (uint16_t)(W - prev);
			prev = W;
		}
	}
}

/* box filter: picture row s filtered across into ph_hrb/ph_hag (8-bit lanes) for the canvas columns
 * x0..x1-1; translucent pixels premultiplied when pm (else returns 0 at the first such row) */
static uint32_t ph_hrb[SW], ph_hag[SW];

static int ph_boxrow(const uint32_t *s, const struct ph_span *tx, const uint16_t *wx, int x0, int x1, int pm)
{
	uint32_t all = 0xffffffffu;

	for (int x = x0; x < x1; x++) {
		const uint32_t *p = s + tx[x].i;
		const uint16_t *w = wx + tx[x].w;
		uint32_t sr = PH_R, sg = PH_R;

		for (int m = 0; m < tx[x].n; m++) {
			uint32_t c = pm ? ph_pm(p[m]) : p[m];

			all &= c;
			sr += (c & PH_M) * w[m];
			sg += (c >> 8 & PH_M) * w[m];
		}
		ph_hrb[x] = sr >> 8 & PH_M;
		ph_hag[x] = sg >> 8 & PH_M;
	}
	return pm || all >= 0xff000000u;
}

/* box filter into the canvas rectangles rs[0..nr-1] of d; 1 if a pixel may be translucent, -1 when
 * memory is short (nothing drawn) */
static __attribute__((noinline)) int ph_box(const uint32_t *px, int width, int height, int ox0, int oy0,
		int64_t u0, int64_t v0, int64_t sx, int64_t sy, const rect *rs, int nr, const struct ph_dst *d)
{
	rect bb;
	int nx, ny, tr = 0;
	size_t mx, my;
	struct ph_span *tx, *ty;
	uint16_t *wx, *wy;
	void *mem;

	if (nr <= 0)
		return 0;
	bb = ph_bounds(rs, nr);
	nx = bb.x1 - bb.x0;
	ny = bb.y1 - bb.y0;
	mx = (size_t)nx * (size_t)((sx >> 16) + 2);
	my = (size_t)ny * (size_t)((sy >> 16) + 2);
	mem = malloc(sizeof(struct ph_span) * (size_t)(nx + ny) + 2 * (mx + my));
	if (!mem)
		return -1;
	tx = mem; ty = tx + nx;
	wx = (uint16_t *)(ty + ny); wy = wx + mx;
	ph_box_axis(u0 + (int64_t)(bb.x0 - ox0) * sx, sx, width, nx, tx, wx);
	ph_box_axis(v0 + (int64_t)(bb.y0 - oy0) * sy, sy, height, ny, ty, wy);
	tx -= bb.x0;			/* (indexed by canvas column) */
	for (int q = 0; q < nr; q++) {
		rect r = rs[q];
		int hj = -1;		/* the picture row in ph_hrb/ph_hag */

		for (int y = r.y0; y < r.y1; y++) {
			const struct ph_span *v = &ty[y - bb.y0];
			uint32_t *out = ph_out(d, y);

			/* the picture rows under the display row, each filtered across once, added in by weight */
			for (int k = 0; k < v->n; k++) {
				unsigned g = wy[v->w + k];

				if (v->i + k != hj) {
					const uint32_t *row = px + (size_t)(v->i + k) * width;

					hj = v->i + k;
					if (!ph_boxrow(row, tx, wx, r.x0, r.x1, 0)) {
						ph_boxrow(row, tx, wx, r.x0, r.x1, 1);
						tr = 1;
					}
				}
				if (k)
					for (int x = r.x0; x < r.x1; x++) {
						ph_row[0][x] += ph_hrb[x] * g;
						ph_row[1][x] += ph_hag[x] * g;
					}
				else
					for (int x = r.x0; x < r.x1; x++) {
						ph_row[0][x] = ph_hrb[x] * g;
						ph_row[1][x] = ph_hag[x] * g;
					}
			}
			for (int x = r.x0; x < r.x1; x++) {
				uint32_t c = ((ph_row[0][x] + PH_R) >> 8 & PH_M) | ((ph_row[1][x] + PH_R) & ~PH_M);

				out[x] = c >= 0xff000000u || !d->comp ? c : over_pm(out[x], c, 255);
			}
		}
	}
	free(mem);
	return tr;
}

static void ph_draw(const uint32_t *px, int width, int height, int ox0, int oy0, int ow, int oh,
		    int64_t u0, int64_t v0, int64_t sx, int64_t sy)
{
	struct ph_dst c = { cv, SW, 0, 0, 1 };
	rect rs[MAXD];
	int nr;

	if (sx == 65536 && sy == 65536 && !(u0 & 0xffff) && !(v0 & 0xffff)) {
		ph_nearest(px, width, height, ox0, oy0, ow, oh, u0, v0, sx, sy);
		return;
	}
	nr = ph_clips(ox0, oy0, ox0 + ow, oy0 + oh, rs);
	if (sx < 2 << 16 && sy < 2 << 16)
		ph_bilinear(px, width, height, ox0, oy0, u0, v0, sx, sy, rs, nr, &c);
	else if (ph_box(px, width, height, ox0, oy0, u0, v0, sx, sy, rs, nr, &c) < 0)
		ph_nearest(px, width, height, ox0, oy0, ow, oh, u0, v0, sx, sy);
}

/* The pan cache. Moving an enlarged picture changes the whole view, but by whole display pixels:
 * g_photo_zoom keeps the view's picture origin on multiples of the step, so a pixel that stays in
 * view keeps its sample position, and its resampled value (premultiplied, before blending) can be
 * kept. Only the strips that come into view are resampled; the result is byte for byte that of a
 * full redraw (LUXMENU_PHOTO_FULL=1 draws without the cache, to compare). The pixels are a ring in
 * both directions: view pixel (X, Y) of the rectangle at x0, y0 lives at row (Y + ry) % ny,
 * column (X + rx) % nx, so a move turns the ring instead of moving 3.5 MiB. */
static struct {
	uint32_t *p;			/* nx x ny, or NULL */
	const uint32_t *px;		/* the picture it shows, NULL: nothing valid */
	unsigned gen;
	int width, height, ox0, oy0, x0, y0, nx, ny, rx, ry, trans;
	int64_t u0, v0, step;
} pc;

void g_photo_forget(void)
{
	free(pc.p);
	pc.p = NULL;
	pc.px = NULL;
}

/* the canvas range [a, b) of one ring axis (canvas start o, size n, turned by r): up to two pieces
 * [s[k], e[k]) whose index in the ring is the canvas coordinate minus base[k] */
static int ph_ring(int a, int b, int o, int n, int r, int *s, int *e, int *base)
{
	int w = o + n - r, k = 0;	/* the canvas coordinate at index 0 */

	if (a < w) { s[k] = a; e[k] = b < w ? b : w; base[k++] = o - r; }
	if (b > w) { s[k] = a > w ? a : w; e[k] = b; base[k++] = w; }
	return k;
}

/* the canvas rectangle r (inside the cache's) resampled into the cache; 0 when memory is short */
static int ph_fill(rect r)
{
	int xs[2], xe[2], xb[2], ys[2], ye[2], yb[2];
	int nxp = ph_ring(r.x0, r.x1, pc.x0, pc.nx, pc.rx, xs, xe, xb);
	int nyp = ph_ring(r.y0, r.y1, pc.y0, pc.ny, pc.ry, ys, ye, yb);

	for (int j = 0; j < nyp; j++)
		for (int i = 0; i < nxp; i++) {
			rect q = { xs[i], ys[j], xe[i], ye[j] };
			struct ph_dst d = { pc.p, pc.nx, xb[i], yb[j], 0 };
			int tr = pc.step < 2 << 16 ?
				ph_bilinear(pc.px, pc.width, pc.height, pc.ox0, pc.oy0, pc.u0, pc.v0, pc.step, pc.step, &q, 1, &d) :
				ph_box(pc.px, pc.width, pc.height, pc.ox0, pc.oy0, pc.u0, pc.v0, pc.step, pc.step, &q, 1, &d);

			if (tr < 0)
				return 0;
			pc.trans |= tr;
		}
	return 1;
}

/* the view drawn through the pan cache; 0 if it cannot be (memory short or the debug switch):
 * then draw it directly */
static int ph_cached(const uint32_t *px, int width, int height, int ox0, int oy0, int ow, int oh,
		     int64_t u0, int64_t v0, int64_t step, unsigned gen)
{
	static int full = -1;
	int x0 = ox0 < 0 ? 0 : ox0, x1 = ox0 + ow > SW ? SW : ox0 + ow;
	int y0 = oy0 < 0 ? 0 : oy0, y1 = oy0 + oh > SH ? SH : oy0 + oh;
	int nx = x1 - x0, ny = y1 - y0, ok, same;
	int64_t kx, ky;

	if (full < 0) {
		const char *e = getenv("LUXMENU_PHOTO_FULL");

		full = e && *e == '1';
	}
	if (full)
		return 0;
	if (nx <= 0 || ny <= 0)
		return 1;
	if (pc.p && (pc.nx != nx || pc.ny != ny))
		g_photo_forget();
	if (!pc.p && !(pc.p = malloc((size_t)nx * (size_t)ny * 4)))
		return 0;
	/* the same picture, place and step, moved by whole display pixels, less than the view */
	kx = u0 - pc.u0;
	ky = v0 - pc.v0;
	same = pc.px == px && pc.gen == gen && pc.width == width && pc.height == height && pc.ox0 == ox0 &&
	       pc.oy0 == oy0 && pc.step == step && !(kx % step) && !(ky % step);
	kx /= step;
	ky /= step;
	if (same && kx > -nx && kx < nx && ky > -ny && ky < ny) {
		/* a move (or none): turn the ring, resample what came into view: a band of rows, then
		 * a band of columns beside the rows that stayed */
		int r0 = y0, r1 = y1;

		pc.rx = (int)((pc.rx + kx + nx) % nx);
		pc.ry = (int)((pc.ry + ky + ny) % ny);
		pc.u0 = u0;
		pc.v0 = v0;
		ok = 1;
		if (ky > 0)
			ok = ph_fill((rect){ x0, r1 = y1 - (int)ky, x1, y1 });
		else if (ky < 0)
			ok = ph_fill((rect){ x0, y0, x1, r0 = y0 - (int)ky });
		if (ok && kx > 0)
			ok = ph_fill((rect){ x1 - (int)kx, r0, x1, r1 });
		else if (ok && kx < 0)
			ok = ph_fill((rect){ x0, r0, x0 - (int)kx, r1 });
	} else {
		pc.px = px; pc.gen = gen; pc.width = width; pc.height = height;
		pc.ox0 = ox0; pc.oy0 = oy0; pc.x0 = x0; pc.y0 = y0; pc.nx = nx; pc.ny = ny;
		pc.u0 = u0; pc.v0 = v0; pc.step = step;
		pc.rx = pc.ry = pc.trans = 0;
		ok = ph_fill((rect){ x0, y0, x1, y1 });
	}
	if (!ok) {
		g_photo_forget();	/* the strip failed (memory): no cache, and its buffer back */
		return 0;
	}
	/* the dirty parts out of the ring onto the canvas (an opaque picture: plain copies) */
	FOR_CLIPS(x0, y0, x1, y1, r) {
		int xs[2], xe[2], xb[2], n = ph_ring(r.x0, r.x1, x0, nx, pc.rx, xs, xe, xb);

		for (int y = r.y0; y < r.y1; y++) {
			int py = y - y0 + pc.ry;
			const uint32_t *row = pc.p + (size_t)(py < ny ? py : py - ny) * (size_t)nx;
			uint32_t *out = cv + (size_t)y * SW;

			for (int i = 0; i < n; i++) {
				const uint32_t *s = row - xb[i];

				if (!pc.trans)
					memcpy(out + xs[i], s + xs[i], (size_t)(xe[i] - xs[i]) * 4);
				else
					for (int x = xs[i]; x < xe[i]; x++)
						out[x] = s[x] >= 0xff000000u ? s[x] : over_pm(out[x], s[x], 255);
			}
		}
	}
	return 1;
}

/* Fit the decoded ARGB image inside the area above the footer. The generation changes
 * on each successful decode, including when the allocator reuses the previous buffer. */
void g_photo_box(const uint32_t *pixels, int width, int height, int bx0, int by0,
                 int bx1, int by1, unsigned generation)
{
	int bw = bx1 - bx0, bh = by1 - by0;
	if (!pixels || width <= 0 || height <= 0 || bw <= 0 || bh <= 0) return;
	int w = bw, h = (int)((int64_t)w * height / width);
	if (h > bh) {
		h = bh;
		w = (int)((int64_t)h * width / height);
	}
	if (w < 1) w = 1;
	if (h < 1) h = 1;
	int x0 = bx0 + (bw - w) / 2, y0 = by0 + (bh - h) / 2;
	int key[5] = { (int)generation, x0, y0, w, h };
	if (!op(14, x0, y0, x0 + w, y0 + h, key, sizeof(key), NULL)) return;
	ph_draw(pixels, width, height, x0, y0, w, h, 0, 0, ((int64_t)width << 16) / w, ((int64_t)height << 16) / h);
}

/* the picture origin on an axis: a multiple of the step (so that views differ by whole display
 * pixels, see the pan cache), as near to t as the edges allow (0..lim) */
static int64_t ph_snap(int64_t t, int64_t lim, int64_t step)
{
	t = t <= 0 ? 0 : (t + step / 2) / step * step;
	if (t > lim)
		t = lim > 0 ? lim / step * step : 0;
	return t;
}

/* The picture enlarged: zoom 256 = fitted into the box (g_photo_box), 512 = twice that, and so
 * on. cx, cy (0..65536) is the point of the picture that wants to be in the middle of the box;
 * it is held back so that no empty band shows along an edge the picture overfills. The view's
 * corner sits on a multiple of the step: up to half a display pixel from that point (up to one
 * at the right and bottom edges, where the last sliver of less than a picture pixel may stay
 * out of view). */
void g_photo_zoom(const uint32_t *pixels, int width, int height, int bx0, int by0, int bx1, int by1,
		  int zoom, int cx, int cy, unsigned generation)
{
	int bw = bx1 - bx0, bh = by1 - by0;
	int64_t s, step, dw, dh, sx0, sy0;
	int ow, oh, ox0, oy0;

	if (zoom <= 256) {
		g_photo_forget();
		g_photo_box(pixels, width, height, bx0, by0, bx1, by1, generation);
		return;
	}
	if (!pixels || width <= 0 || height <= 0 || bw <= 0 || bh <= 0) return;
	/* display pixels per picture pixel, 16.16 */
	s = (int64_t)width * bh > (int64_t)height * bw ? ((int64_t)bw << 16) / width : ((int64_t)bh << 16) / height;
	s = s * zoom / 256;
	if (s < 1) s = 1;
	step = ((int64_t)1 << 32) / s;		/* picture pixels per display pixel, 16.16 */
	if (step != 65536 && (step > 65536 ? step - 65536 : 65536 - step) * SW < 4096)
		step = 65536;			/* (a rounding step away from 1:1: copy the pixels) */
	dw = (int64_t)width * s >> 16;
	dh = (int64_t)height * s >> 16;
	ow = dw < bw ? (int)dw : bw;
	oh = dh < bh ? (int)dh : bh;
	ox0 = bx0 + (bw - ow) / 2;
	oy0 = by0 + (bh - oh) / 2;
	sx0 = ph_snap((int64_t)cx * width - (int64_t)ow * step / 2, ((int64_t)width << 16) - (int64_t)ow * step, step);
	sy0 = ph_snap((int64_t)cy * height - (int64_t)oh * step / 2, ((int64_t)height << 16) - (int64_t)oh * step, step);
	{
		int key[9] = { (int)generation, ox0, oy0, ow, oh, zoom, (int)(sx0 >> 8), (int)(sy0 >> 8), 15 };

		if (!op(14, ox0, oy0, ox0 + ow, oy0 + oh, key, sizeof(key), NULL)) return;
		if (step == 65536)		/* a copy: nothing to keep */
			g_photo_forget();
		if (step == 65536 || !ph_cached(pixels, width, height, ox0, oy0, ow, oh, sx0, sy0, step, generation))
			ph_draw(pixels, width, height, ox0, oy0, ow, oh, sx0, sy0, step, step);
	}
}

void g_photo(const uint32_t *pixels, int width, int height, unsigned generation)
{
	g_photo_box(pixels, width, height, 0, 0, SW, SH - 70, generation);
}

void g_sprite(const struct sprite *s, int x, int y, int a)
{
	int par[4] = { x, y, a, 0 }, X, Y;

	if (!s)
		return;
	par[3] = (int)(intptr_t)s;
	X = x + s->ox; Y = y + s->oy;
	if ((a = tmod(a, X, Y, X + s->w, Y + s->h)) <= 0)
		return;
	par[2] = a;
	if (!op(10, X, Y, X + s->w, Y + s->h, par, sizeof(par), NULL) || a <= 0)
		return;
	FOR_CLIPS(X, Y, X + s->w, Y + s->h, r)
		for (int yy = r.y0; yy < r.y1; yy++) {
			const uint32_t *sp = s->px + (size_t)(yy - Y) * s->w - X;
			uint32_t *p = cv + (size_t)yy * SW;

			for (int xx = r.x0; xx < r.x1; xx++)
				if (sp[xx] >> 24)
					p[xx] = over_pm(p[xx], sp[xx], (unsigned)(a > 255 ? 255 : a));
		}
}

/* returns the legend's advance in 1/64 px */
int g_key64(const char *key, int x, int y)
{
	char n[24];
	const struct sprite *s;

	snprintf(n, sizeof(n), "key-%s", key);
	s = sprite_get(n);
	if (!s)
		return 0;
	g_sprite(s, x, y, 255);
	return s->adv;
}

int g_key(const char *key, int x, int y) { return (g_key64(key, x, y) + 32) >> 6; }

/* Light spilling up from a lit line: vertical ramp v^1.7 up to amax, soft ends over `fade` px */
void g_plate(int x0, int y0, int x1, int y1, uint32_t c, int amax, int fade)
{
	int par[7] = { x0, y0, x1, y1, (int)c, amax, fade }, h = y1 - y0, w = x1 - x0;

	if ((amax = tmod(amax, x0, y0, x1, y1)) <= 0)
		return;
	par[5] = amax;
	if (!op(11, x0, y0, x1, y1, par, sizeof(par), NULL) || h < 2 || w < 2)
		return;
	FOR_CLIPS(x0, y0, x1, y1, r)
		for (int y = r.y0; y < r.y1; y++) {
			int v = amax * pow17[(y - y0) * 255 / (h - 1)] / 255;
			uint32_t *p = cv + (size_t)y * SW;

			if (v <= 0)
				continue;
			uint32_t flat = over0(c, (unsigned)v);
			int mid0 = x0 + fade, mid1 = x1 - fade;
			if (mid0 < r.x0) mid0 = r.x0;
			if (mid0 > r.x1) mid0 = r.x1;
			if (mid1 < mid0) mid1 = mid0;
			if (mid1 > r.x1) mid1 = r.x1;
			for (int x = r.x0; x < mid0; x++) {
				int dx = x - x0, e = dx < w - dx ? dx : w - 1 - dx, a = v;
				if (e < fade) a = v * e / fade;
				if (a > 0) p[x] = p[x] ? over(p[x], c, (unsigned)a) : over0(c, (unsigned)a);
			}
			for (int x = mid0; x < mid1; x++)
				p[x] = p[x] ? over(p[x], c, (unsigned)v) : flat;
			for (int x = mid1; x < r.x1; x++) {
				int dx = x - x0, e = dx < w - dx ? dx : w - 1 - dx, a = v;
				if (e < fade) a = v * e / fade;
				if (a > 0) p[x] = p[x] ? over(p[x], c, (unsigned)a) : over0(c, (unsigned)a);
			}
		}
}

void g_dashed(int x0, int x1, int y, uint32_t c, int w16, int a, int on, int off, int phase)
{
	int x;

	for (x = x0 - phase; x < x1; x += on + off) {
		int xa = x > x0 ? x : x0, xb = x + on < x1 ? x + on : x1;

		if (xb > xa)
			g_line2(xa * 16, y * 16, xb * 16, y * 16, w16, c, a, 0);
	}
}

/* ---------------------------------------------------------------- text */
static const struct glyph *glyph(const struct font *f, uint32_t cp)
{
	int lo, hi;

	if (!f || !f->nglyph)
		return NULL;
	lo = 0;
	hi = f->nglyph - 1;
	while (lo <= hi) {
		int m = (lo + hi) / 2;

		if (f->g[m].cp == cp) return &f->g[m];
		if (f->g[m].cp < cp) lo = m + 1; else hi = m - 1;
	}
	return NULL;
}

static const struct glyph *glyph_ex(int fn, const struct font *base, uint32_t cp,
				    const struct font **owner)
{
	const struct glyph *g = glyph(base, cp);
	if (g) { *owner = base; return g; }
	const struct font *ov = i18n_font_overlay(fn);
	if (ov && (g = glyph(ov, cp))) { *owner = ov; return g; }
	const struct font *nm = i18n_font_names(fn);
	if (nm && (g = glyph(nm, cp))) { *owner = nm; return g; }
	return NULL;
}

static int kern(const struct font *f, uint32_t a, uint32_t b)
{
	uint32_t key = a << 16 | b;
	int lo = 0, hi = f->nkern - 1;

	if (a > 0xffff || b > 0xffff)
		return 0;
	while (lo <= hi) {
		int m = (lo + hi) / 2;
		uint32_t k = f->kern[2 * m];

		if (k == key) return (int32_t)f->kern[2 * m + 1];
		if (k < key) lo = m + 1; else hi = m - 1;
	}
	return 0;
}

static uint32_t utf8(const char **ps)
{
	const uint8_t *s = (const uint8_t *)*ps;
	uint32_t c = *s++;

	if (c >= 0xc0 && c < 0xe0 && (*s & 0xc0) == 0x80) c = (c & 0x1f) << 6 | (*s++ & 0x3f);
	else if (c >= 0xe0 && c < 0xf0 && (s[0] & 0xc0) == 0x80 && (s[1] & 0xc0) == 0x80) {
		c = (c & 0x0f) << 12 | (s[0] & 0x3f) << 6 | (s[1] & 0x3f);
		s += 2;
	} else if (c >= 0xf0 && c < 0xf8 && (s[0] & 0xc0) == 0x80 && (s[1] & 0xc0) == 0x80 && (s[2] & 0xc0) == 0x80) {
		c = (c & 0x07) << 18 | (s[0] & 0x3f) << 12 | (s[1] & 0x3f) << 6 | (s[2] & 0x3f);
		s += 3;
	} else if (c >= 0x80) c = '?';
	*ps = (const char *)s;
	return c;
}

/* Pure-integer Arabic contextual shaping (Presentation Forms-B) + lightweight
 * visual BiDi reordering. Invoked only when the string contains U+0600..U+06FF. */
struct ar_form { uint16_t iso, fin, ini, med; };
static const struct ar_form ar_tbl[42] = {
	/* 0x0621..0x064A */
	[0x0621 - 0x0621] = { 0xFE80, 0,      0,      0      }, /* ء */
	[0x0622 - 0x0621] = { 0xFE81, 0xFE82, 0,      0      }, /* آ */
	[0x0623 - 0x0621] = { 0xFE83, 0xFE84, 0,      0      }, /* أ */
	[0x0624 - 0x0621] = { 0xFE85, 0xFE86, 0,      0      }, /* ؤ */
	[0x0625 - 0x0621] = { 0xFE87, 0xFE88, 0,      0      }, /* إ */
	[0x0626 - 0x0621] = { 0xFE89, 0xFE8A, 0xFE8B, 0xFE8C }, /* ئ */
	[0x0627 - 0x0621] = { 0xFE8D, 0xFE8E, 0,      0      }, /* ا */
	[0x0628 - 0x0621] = { 0xFE8F, 0xFE90, 0xFE91, 0xFE92 }, /* ب */
	[0x0629 - 0x0621] = { 0xFE93, 0xFE94, 0,      0      }, /* ة */
	[0x062A - 0x0621] = { 0xFE95, 0xFE96, 0xFE97, 0xFE98 }, /* ت */
	[0x062B - 0x0621] = { 0xFE99, 0xFE9A, 0xFE9B, 0xFE9C }, /* ث */
	[0x062C - 0x0621] = { 0xFE9D, 0xFE9E, 0xFE9F, 0xFEA0 }, /* ج */
	[0x062D - 0x0621] = { 0xFEA1, 0xFEA2, 0xFEA3, 0xFEA4 }, /* ح */
	[0x062E - 0x0621] = { 0xFEA5, 0xFEA6, 0xFEA7, 0xFEA8 }, /* خ */
	[0x062F - 0x0621] = { 0xFEA9, 0xFEAA, 0,      0      }, /* د */
	[0x0630 - 0x0621] = { 0xFEAB, 0xFEAC, 0,      0      }, /* ذ */
	[0x0631 - 0x0621] = { 0xFEAD, 0xFEAE, 0,      0      }, /* ر */
	[0x0632 - 0x0621] = { 0xFEAF, 0xFEB0, 0,      0      }, /* ز */
	[0x0633 - 0x0621] = { 0xFEB1, 0xFEB2, 0xFEB3, 0xFEB4 }, /* س */
	[0x0634 - 0x0621] = { 0xFEB5, 0xFEB6, 0xFEB7, 0xFEB8 }, /* ش */
	[0x0635 - 0x0621] = { 0xFEB9, 0xFEBA, 0xFEBB, 0xFEBC }, /* ص */
	[0x0636 - 0x0621] = { 0xFEBD, 0xFEBE, 0xFEBF, 0xFEC0 }, /* ض */
	[0x0637 - 0x0621] = { 0xFEC1, 0xFEC2, 0xFEC3, 0xFEC4 }, /* ط */
	[0x0638 - 0x0621] = { 0xFEC5, 0xFEC6, 0xFEC7, 0xFEC8 }, /* ظ */
	[0x0639 - 0x0621] = { 0xFEC9, 0xFECA, 0xFECB, 0xFECC }, /* ع */
	[0x063A - 0x0621] = { 0xFECD, 0xFECE, 0xFECF, 0xFED0 }, /* غ */
	[0x0640 - 0x0621] = { 0x0640, 0x0640, 0x0640, 0x0640 }, /* ـ tatweel */
	[0x0641 - 0x0621] = { 0xFED1, 0xFED2, 0xFED3, 0xFED4 }, /* ف */
	[0x0642 - 0x0621] = { 0xFED5, 0xFED6, 0xFED7, 0xFED8 }, /* ق */
	[0x0643 - 0x0621] = { 0xFED9, 0xFEDA, 0xFEDB, 0xFEDC }, /* ك */
	[0x0644 - 0x0621] = { 0xFEDD, 0xFEDE, 0xFEDF, 0xFEE0 }, /* ل */
	[0x0645 - 0x0621] = { 0xFEE1, 0xFEE2, 0xFEE3, 0xFEE4 }, /* م */
	[0x0646 - 0x0621] = { 0xFEE5, 0xFEE6, 0xFEE7, 0xFEE8 }, /* ن */
	[0x0647 - 0x0621] = { 0xFEE9, 0xFEEA, 0xFEEB, 0xFEEC }, /* ه */
	[0x0648 - 0x0621] = { 0xFEED, 0xFEEE, 0,      0      }, /* و */
	[0x0649 - 0x0621] = { 0xFEEF, 0xFEF0, 0,      0      }, /* ى */
	[0x064A - 0x0621] = { 0xFEF1, 0xFEF2, 0xFEF3, 0xFEF4 }, /* ي */
};

static int ar_joins_next(uint32_t c)
{
	return c >= 0x0621 && c <= 0x064A && ar_tbl[c - 0x0621].ini != 0;
}

static int ar_joins_prev(uint32_t c)
{
	return c >= 0x0621 && c <= 0x064A && ar_tbl[c - 0x0621].fin != 0;
}

static int is_ltr_atom(uint32_t c)
{
	return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static int is_ltr_glue(uint32_t c)
{
	return c == '.' || c == ':' || c == '/' || c == '-' || c == '_' || c == '+' || c == '%' || c == '@';
}

static int shape_arabic_bidi(const uint32_t *in, int n, uint32_t *out)
{
	uint32_t sh[200];
	int m = 0;

	/* 1. Contextual shaping + Lam-Alef ligatures */
	for (int i = 0; i < n && m < 200; i++) {
		uint32_t c = in[i];
		int prev_j = i > 0 && ar_joins_next(in[i - 1]);
		if (c == 0x0644 && i + 1 < n) {
			uint32_t nx = in[i + 1];
			uint32_t lig = 0;
			if (nx == 0x0622) lig = prev_j ? 0xFEF6 : 0xFEF5;
			else if (nx == 0x0623) lig = prev_j ? 0xFEF8 : 0xFEF7;
			else if (nx == 0x0625) lig = prev_j ? 0xFEFA : 0xFEF9;
			else if (nx == 0x0627) lig = prev_j ? 0xFEFC : 0xFEFB;
			if (lig) { sh[m++] = lig; i++; continue; }
		}
		if (c >= 0x0621 && c <= 0x064A && ar_tbl[c - 0x0621].iso) {
			const struct ar_form *af = &ar_tbl[c - 0x0621];
			int next_j = i + 1 < n && ar_joins_prev(in[i + 1]);
			if (prev_j && next_j && af->med) c = af->med;
			else if (prev_j && af->fin) c = af->fin;
			else if (next_j && af->ini) c = af->ini;
			else c = af->iso;
		} else if (c == '(') c = ')';
		else if (c == ')') c = '(';
		else if (c == '[') c = ']';
		else if (c == ']') c = '[';
		else if (c == '<') c = '>'; /* (bidi-mirrored too: "< Survival >" choosers) */
		else if (c == '>') c = '<';
		sh[m++] = c;
	}
	/* 2. Reverse into visual order, then un-reverse embedded LTR spans (numbers, URLs, Latin words) */
	for (int i = 0; i < m; i++)
		out[i] = sh[m - 1 - i];
	for (int i = 0; i < m; ) {
		if (!is_ltr_atom(out[i])) { i++; continue; }
		int a = i, b = i;
		while (b + 1 < m) {
			if (is_ltr_atom(out[b + 1])) { b++; continue; }
			if ((is_ltr_glue(out[b + 1]) || out[b + 1] == ' ') &&
			    b + 2 < m && is_ltr_atom(out[b + 2])) { b += 2; continue; }
			if (out[b + 1] == '%' && is_ltr_atom(out[b])) { b++; continue; }
			break;
		}
		/* a '.' or '/' that led the span in logical order (".cue", "/root/roms") belongs to it: here it
		 * follows the span, with a space, the line's end or a right-to-left character after it */
		if (b + 1 < m && (out[b + 1] == '.' || out[b + 1] == '/') && (b + 2 >= m || !is_ltr_atom(out[b + 2])))
			b++;
		/* Reverse span [a..b] back to LTR order */
		for (int l = a, r = b; l < r; l++, r--) {
			uint32_t tmp = out[l];
			out[l] = out[r];
			out[r] = tmp;
		}
		i = b + 1;
	}
	return m;
}

/* Upper case for T_CAPS, for the scripts the fonts carry: ASCII, Latin-1, Greek, Cyrillic */
static uint32_t to_upper_cp(uint32_t cp)
{
	if (cp >= 'a' && cp <= 'z') return cp - 32;
	if ((cp >= 0xE0 && cp <= 0xF6) || (cp >= 0xF8 && cp <= 0xFE)) return cp - 32;
	if (cp == 0x3C2) return 0x3A3; /* Greek final sigma */
	if (cp >= 0x3B1 && cp <= 0x3C9) return cp - 32;
	switch (cp) { /* Greek with tonos or dialytika: capitals drop the tonos (all-caps convention) */
	case 0x3AC: return 0x391;
	case 0x3AD: return 0x395;
	case 0x3AE: return 0x397;
	case 0x3AF: return 0x399;
	case 0x3CC: return 0x39F;
	case 0x3CD: return 0x3A5;
	case 0x3CE: return 0x3A9;
	case 0x3CA: case 0x390: return 0x3AA;
	case 0x3CB: case 0x3B0: return 0x3AB;
	}
	if (cp >= 0x430 && cp <= 0x44F) return cp - 32;
	if (cp >= 0x450 && cp <= 0x45F) return cp - 80;
	if (cp == 0x491) return 0x490; /* Ukrainian ghe with upturn */
	return cp;
}

#define TL_MAX 200
struct tl { int n; int32_t x[TL_MAX]; const struct glyph *g[TL_MAX]; const struct font *fg[TL_MAX]; int32_t adv, inkl, inkr; };

static void layout(int fn, const struct font *f, const char *s, int flags, struct tl *L)
{
	int32_t pen = 0, track = 0;
	uint32_t prev = 0;
	const struct font *prev_f = NULL;
	int first = 1, has_ar = 0, nc = 0;
	uint32_t raw[TL_MAX], cps[TL_MAX];

	L->n = 0; L->inkl = L->inkr = 0;
	if (!f || !s)
		return;
	if (flags & T_CAPS) track = f->size * 64 * 11 / 100;
	if (flags & T_KEYS) track = f->size * 64 * 8 / 100;
	while (*s && nc < TL_MAX) {
		uint32_t cp = utf8(&s);
		if (cp >= 0x0600 && cp <= 0x06FF)
			has_ar = 1;
		raw[nc++] = cp;
	}
	if (has_ar)
		nc = shape_arabic_bidi(raw, nc, cps);
	else
		memcpy(cps, raw, (size_t)nc * sizeof(uint32_t));
	for (int ci = 0; ci < nc && L->n < TL_MAX; ci++) {
		uint32_t cp = cps[ci];
		const struct font *own = f;
		const struct glyph *g;

		if (flags & T_CAPS)
			cp = to_upper_cp(cp);
		if (flags & T_TNUM) {			/* tabular forms, as mkassets.py stores them */
			static const char tn[] = "0123456789:.,- ";
			const char *q = cp < 128 ? strchr(tn, (int)cp) : NULL;

			if (q && *q && glyph(f, 0xE030 + (uint32_t)(q - tn)))
				cp = 0xE030 + (uint32_t)(q - tn);
		}
		g = glyph_ex(fn, f, cp, &own);
		if (!g) {
			own = f;
			g = glyph(f, '?');
		}
		if (!g)
			continue;
		if (prev && !track && own == f && prev_f == f)
			pen += kern(f, prev, cp);
		/* Never split joined Arabic glyphs or zero-advance combining marks (e.g. Thai) with caps tracking */
		if (L->n && track && g->adv > 0 && !(cp >= 0xFE70 && cp <= 0xFEFF))
			pen += track;
		L->x[L->n] = pen;
		L->g[L->n] = g;
		L->fg[L->n++] = own;
		if (g->w) {
			if (first) { L->inkl = pen + g->inkl; first = 0; }
			L->inkr = pen + g->inkr;
		}
		pen += g->adv;
		prev = cp;
		prev_f = own;
	}
	L->adv = pen;
}

/* Text boxes are asked for twice a frame (record, draw) by every text on the screen, and at
 * rest nearly all of them are the same string as before: their advance, ink and box relative to
 * (x, y) come from this cache, and the glyphs are laid out only for a text that is drawn.
 * Exact: keyed by font, flags and the whole string (up to 63 bytes; longer ones are not kept). */
struct tbox { int fn, flags, ok; char s[64]; int32_t adv, inkl, inkr; int16_t bx0, by0, bx1, by1; };
static struct tbox tcache[256];

void gfx_clear_text_cache(void)
{
	memset(tcache, 0, sizeof(tcache));
}

static const struct tbox *tbox(int fn, const char *s, int flags)
{
	static struct tbox tmp;
	const struct font *f = fontp(fn);
	size_t n = strlen(s);
	uint32_t h = 2166136261u ^ (uint32_t)fn * 31u ^ (uint32_t)flags * 131u;
	struct tbox *b;
	struct tl L;
	int i;

	for (i = 0; i < (int)n; i++)
		h = (h ^ (uint8_t)s[i]) * 16777619u;
	b = n < sizeof(tmp.s) ? &tcache[h & 255] : &tmp;
	if (b->ok && b->fn == fn && b->flags == flags && !strcmp(b->s, s))
		return b;
	layout(fn, f, s, flags, &L);
	b->fn = fn; b->flags = flags; b->ok = b != &tmp;
	if (b->ok)
		memcpy(b->s, s, n + 1);
	b->adv = L.adv; b->inkl = L.inkl; b->inkr = L.inkr;
	{
		int32_t ox = (flags & 3) == T_RIGHT ? -((flags & T_INK) ? L.inkr : L.adv) :
			     (flags & 3) == T_MID ? -L.adv / 2 : -((flags & T_INK) ? L.inkl : 0);
		int bx0 = SW, by0 = SH, bx1 = -SW, by1 = -SH;

		for (i = 0; i < L.n; i++) {
			const struct glyph *gl = L.g[i];
			int gx = ((ox + L.x[i] + 32) >> 6) + gl->bx, gy = gl->by;	/* relative to (x, y) */

			if (!gl->w)
				continue;
			if (gx < bx0) bx0 = gx;
			if (gy < by0) by0 = gy;
			if (gx + gl->w > bx1) bx1 = gx + gl->w;
			if (gy + gl->h > by1) by1 = gy + gl->h;
		}
		if (bx1 < bx0) bx0 = bx1 = by0 = by1 = 0;
		b->bx0 = (int16_t)bx0; b->by0 = (int16_t)by0; b->bx1 = (int16_t)bx1; b->by1 = (int16_t)by1;
	}
	return b;
}

int t_width64(int fn, const char *s, int flags)
{
	if (!fontp(fn))
		return 0;
	return tbox(fn, s, flags)->adv;
}

int t_width(int fn, const char *s, int flags)
{
	if (!fontp(fn))
		return 0;
	return (tbox(fn, s, flags)->adv + 32) >> 6;
}

int g_text(int fn, int x, int y, const char *s, uint32_t c, int a, int flags)
{
	const struct font *f = fontp(fn);
	const struct tbox *B;
	struct tl L;
	int32_t ox, adv;
	int par[6] = { fn, x, y, (int)c, a, flags }, bx0, by0, bx1, by1, i;

	if (!f || !s || !*s)
		return 0;
	B = tbox(fn, s, flags);
	adv = B->adv;
	bx0 = x + B->bx0; by0 = y + B->by0; bx1 = x + B->bx1; by1 = y + B->by1;
	if (bx1 <= bx0)
		return (adv + 32) >> 6;
	if ((a = tmod(a, bx0, by0, bx1, by1)) <= 0)
		return (adv + 32) >> 6;
	par[4] = a;
	if (!op(12, bx0, by0, bx1, by1, par, sizeof(par), s) || a <= 0)
		return (adv + 32) >> 6;
	layout(fn, f, s, flags, &L);			/* drawn: now the glyphs */
	if ((flags & 3) == T_RIGHT) ox = x * 64 - ((flags & T_INK) ? L.inkr : L.adv);
	else if ((flags & 3) == T_MID) ox = x * 64 - L.adv / 2;
	else ox = x * 64 - ((flags & T_INK) ? L.inkl : 0);
	uint32_t solid = a >= 255 ? (0xff000000u | c) : over0(c, (unsigned)a);
	for (i = 0; i < L.n; i++) {
		const struct glyph *g = L.g[i];
		const struct font *gf = L.fg[i];
		int gx = ((ox + L.x[i] + 32) >> 6) + g->bx, gy = y + g->by;

		if (!g->w)
			continue;
		FOR_CLIPS(gx, gy, gx + g->w, gy + g->h, r)
			for (int yy = r.y0; yy < r.y1; yy++) {
				const uint8_t *m = gf->bits + g->off + (size_t)(yy - gy) * g->w - gx;
				uint32_t *p = cv + (size_t)yy * SW;

				for (int xx = r.x0; xx < r.x1; xx++) {
					uint8_t mv = m[xx];
					if (!mv) continue;
					if (mv == 255 && !p[xx]) {
						p[xx] = solid;
					} else {
						unsigned aa = a >= 255 ? mv : mul255(mv, (unsigned)a);
						p[xx] = p[xx] ? over(p[xx], c, aa) : over0(c, aa);
					}
				}
			}
	}
	return (adv + 32) >> 6;
}

/* The two clock sizes are already in the font atlas. Move and scale each glyph's
 * ink rectangle between its exact endpoints, sampling the larger master mask.
 * Each digit dirties only its old/new rectangle and uses integer arithmetic.
 * phase is in 0..4096 for jitter-free sub-frame progression. */
void g_text_morph(int left_font, int lx, int ly, int right_font, int rx, int ry,
                  const char *s, uint32_t colour, int alpha, int flags, int phase)
{
	const struct font *small = fontp(left_font), *large = fontp(right_font);
	struct tl left, right;
	if (!small || !large || !s || !*s) return;
	if (phase <= 0 || phase >= 4096) {
		if (phase <= 0) g_text(left_font, lx, ly, s, colour, alpha, flags | T_INK);
		else g_text(right_font, rx, ry, s, colour, alpha, flags | T_INK | T_RIGHT);
		return;
	}
	layout(left_font, small, s, flags, &left);
	layout(right_font, large, s, flags, &right);
	if (left.n != right.n) return;
	uint32_t solid = alpha >= 255 ? (0xff000000u | colour) : over0(colour, (unsigned)alpha);
	int inv = 4096 - phase;
	for (int i = 0; i < left.n; i++) {
		const struct glyph *a = left.g[i], *b = right.g[i];
		if (!a->w || !a->h || !b->w || !b->h) continue;
		int ax = lx + ((left.x[i] - left.inkl + 32) >> 6) + a->bx;
		int bx = rx + ((right.x[i] - right.inkr + 32) >> 6) + b->bx;
		int x = (ax * inv + bx * phase + 2048) >> 12;
		int y = ((ly + a->by) * inv + (ry + b->by) * phase + 2048) >> 12;
		int w = (a->w * inv + b->w * phase + 2048) >> 12;
		int h = (a->h * inv + b->h * phase + 2048) >> 12;
		int args[] = { x, y, w, h, right_font, (int)b->off, (int)colour, alpha };
		if (!op(15, x, y, x + w, y + h, args, sizeof(args), NULL)) continue;
		const uint8_t *mask = right.fg[i]->bits + b->off;	/* (the glyph may be a language pack's) */
		int dx = (b->w << 8) / w, dy = (b->h << 8) / h;
		FOR_CLIPS(x, y, x + w, y + h, clip) {
			/* Every clipped row has the same horizontal samples. This table
			 * fits in the existing canvas scratch space even at full width. */
			struct column_sample { uint16_t left, right; uint8_t frac; };
			struct column_sample *sample = (struct column_sample *)scratch;
			int sx = (clip.x0 - x) * dx + (dx - 256) / 2;
			int cols = clip.x1 - clip.x0;
			for (int col = 0; col < cols; col++, sx += dx) {
				int pos = sx > 0 ? sx : 0, ix = pos >> 8;
				sample[col].left = (uint16_t)ix;
				sample[col].right = (uint16_t)(ix + 1 < b->w ? ix + 1 : ix);
				sample[col].frac = (uint8_t)(pos & 255);
			}
			int sy = (clip.y0 - y) * dy + (dy - 256) / 2;
			for (int yy = clip.y0; yy < clip.y1; yy++, sy += dy) {
				int iy = sy >> 8, fy = sy & 255;
				if (iy < 0) { iy = 0; fy = 0; }
				const uint8_t *row = mask + iy * b->w;
				const uint8_t *next = iy + 1 < b->h ? row + b->w : row;
				uint32_t *dst = cv + (size_t)yy * SW + clip.x0;
				for (int col = 0; col < cols; col++) {
					int ix = sample[col].left, j = sample[col].right;
					int a0 = row[ix], a1 = row[j], b0 = next[ix], b1 = next[j];
					if (!(a0 | a1 | b0 | b1)) continue;
					if ((a0 & a1 & b0 & b1) == 255) {
						dst[col] = dst[col] ? (alpha == 255 ? solid : over(dst[col], colour, (unsigned)alpha)) : solid;
						continue;
					}
					int fx = sample[col].frac;
					int top = (a0 << 8) + (a1 - a0) * fx;
					int bot = (b0 << 8) + (b1 - b0) * fx;
					int cov = ((top << 8) + (bot - top) * fy + 32768) >> 16;
					unsigned aa = mul255((unsigned)cov, (unsigned)alpha);
					if (aa)
						dst[col] = dst[col] ? over(dst[col], colour, aa) : over0(colour, aa);
				}
			}
		}
	}
}

/* Cut a name in the middle so its end (the extension) survives: "Solaris (19…72).mkv".
 * out must not be s: snprintf() clears its buffer before it reads the source. */
void t_fit(int fn, const char *s, int flags, int maxw, char *out, size_t cap)
{
	const char *cps[256], *p = s;
	int n = 0, keep, lo, hi;
	char tmp[512];

	snprintf(out, cap, "%s", s);
	if (t_width(fn, s, flags) <= maxw)
		return;
	while (*p && n < 255) {
		cps[n++] = p;
		utf8(&p);
	}
	if (!n)					/* (an empty text and no room at all) */
		return;
	cps[n] = p;
	lo = 1; hi = n - 1; keep = 1;
	while (lo <= hi) {				/* most code points that still fit */
		int k = (lo + hi) / 2, head = (k + 1) / 2, tail = k - head;

		snprintf(tmp, sizeof(tmp), "%.*s\xe2\x80\xa6%s", (int)(cps[head] - s), s, cps[n - tail]);
		if (t_width(fn, tmp, flags) <= maxw) { keep = k; lo = k + 1; }
		else hi = k - 1;
	}
	{
		int head = (keep + 1) / 2, tail = keep - head;

		snprintf(out, cap, "%.*s\xe2\x80\xa6%s", (int)(cps[head] - s), s, cps[n - tail]);
	}
}

/* the hint line: positions carried in 1/64 px, shrinking inter-item gap if long */
int g_hints(const char *const *items, int n, int x, int y)
{
	int i, x64 = x * 64, gap64 = 34 * 64;

	if (n > 1) {
		int tot = 0, avail = (1216 - x) * 64;
		for (i = 0; i < n; i++) {
			char kname[32];
			const struct sprite *sp;
			snprintf(kname, sizeof(kname), "key-%s", items[2 * i]);
			sp = sprite_get(kname);
			tot += (sp ? sp->adv : 0) + 11 * 64 + t_width64(FN_S22, items[2 * i + 1], 0);
		}
		if (tot + (n - 1) * gap64 > avail) {
			gap64 = (avail - tot) / (n - 1);
			if (gap64 < 14 * 64)
				gap64 = 14 * 64;
		}
	}
	for (i = 0; i < n; i++) {
		x64 += g_key64(items[2 * i], (x64 + 32) >> 6, y) + 11 * 64;
		g_text(FN_S22, (x64 + 32) >> 6, y, items[2 * i + 1], C_DIM, 255, 0);
		x64 += t_width64(FN_S22, items[2 * i + 1], 0) + gap64;
	}
	return (x64 + 32) >> 6;
}
