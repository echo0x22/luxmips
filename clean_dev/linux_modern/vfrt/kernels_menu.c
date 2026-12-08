// SPDX-License-Identifier: GPL-2.0-only
/* LuxMenu's soft-layer blends for the second CPU (ops 0x200-0x2FF of the default image).
 *
 * The menu's soft picture is 640x360 YCbCr 4:2:0 (Y 230400 bytes, Cb and Cr 57600 each). A
 * cross-fade or the boot intro's wipe blends the picture it comes from with the one it goes to and
 * writes the result twice: into the linear "shown" copy and, tiled, into the video plane the
 * display engine reads. On the 74Kc that is the 2-12 ms "soft" part of a transition frame
 * (luxmips/src/luxmenu/soft.c: blend_into_shown, blend_wipe); here it runs on the SCPU while the
 * 74Kc draws the crisp layer. The math is soft.c's, bit for bit (test/test_menu.sh checks it).
 * Integer only, MIPS32 R1.
 *
 * Memory (physical; the Linux side writes from/to/spans and reads shown back):
 *   a[0]  from, then to (each Y, Cb, Cr: 345600 bytes) - in the menu's plane region after its two
 *         plane frames, 0x04BB5000-0x04C5DBFF (the region is 0x04B00000-0x04C7FFFF)
 *   a[4]  the menu's vfrt area 0x05380000: spans at +0 (int16 [360][2] Y, then [180][2] chroma:
 *         first and end column per row, end 0 = row unchanged), shown at +0x1000 (345600 bytes)
 *   a[5]  the plane frame: tiled Y, tiled CbCr at +245760 (luxcast/vplane.h layout, rows bottom-up)
 * Jobs are row bands: a[1] = first row | rows << 10 | step << 20 | phase << 24, first row and row
 * count multiples of 4 (a 32-byte plane line holds picture rows y and y^2, so a band must own both),
 * at most 48 rows (~2 ms; the client uses 32). step 1, 2 or 4 with phase < step: only rows with
 * row % step == phase (soft.c's interleaved row sets; chroma rows by the same rule).
 *
 *   vfrt_menu_blend (0x200): a[2] = weight 0..256
 *   vfrt_menu_wipe  (0x201): weight per column clamp((edge - x) * 256 / ramp, 0, 256) (chroma
 *       column x: that of Y column 2x); a[2] = edge (int16, plane px) | ramp << 16, a[3] = the
 *       columns to blend, band0 | band1 << 16 (int16 each: the band the edge crossed)
 * Both return the number of Y rows written. The rows touched are written back from the D-cache
 * before returning (shown for the 74Kc, the plane for the display engine). While a job runs the
 * 74Kc must not write the same rows of shown or the plane. */
#include "vfrt_rt.h"
#include "vfrt_menu.h"

#ifdef VFRT_TEST	/* test/menu_test.c: the same code as a Linux program */
extern uint8_t vfrt_test_area[];
#define MENU_TEST_BASE	0x04B00000u
#undef VFRT_KSEG0
#define VFRT_KSEG0(phys)	((void *)(vfrt_test_area + ((uint32_t)(phys) - MENU_TEST_BASE)))
#define vfrt_dcache_inv(p, n)	((void)(p), (void)(n))
#define vfrt_dcache_wb(p, n)	((void)(p), (void)(n))
static void flush_cache(void) { }
#else
/* the whole D-cache written back and dropped (Index_Writeback_Inv_D, as kernels_hdmi.c and the
 * game renderer): 1024 lines, cheaper than a hit operation per line of a 30 KiB band */
static void flush_cache(void)
{
	for (uint32_t a = 0x80000000u; a < 0x80004000u; a += VFRT_LINE)
		__asm__ volatile("cache 0x01, 0(%0)" : : "r"(a) : "memory");
	__asm__ volatile("sync" ::: "memory");
}
#endif

#define PW	640
#define PH	360
#define YS	(PW * PH)
#define CS	(PW / 2 * PH / 2)
#define FRAME	(YS + 2 * CS)
#define TILE_ROW	(40u * 512)			/* bytes of one row of 16x32 tiles */
#define TILE_Y	(TILE_ROW * 12)				/* the tiled Y plane */
#define SHOWN	0x1000u				/* shown, from a[4] */

static inline unsigned swz(unsigned dy) { return (dy & ~3u) | ((dy & 1) << 1) | ((dy & 2) >> 1); }

/* soft.c's plane_put_y / plane_put_c (vplane.h): one picture row, macroblocks [mb0, mb1) */
static void put_y(uint8_t *yp, int r, int mb0, int mb1, const uint8_t *src)
{
	unsigned py = PH - 1 - (unsigned)r;
	uint32_t *d = (uint32_t *)(yp + (TILE_ROW / 512 * (py >> 5) + (unsigned)mb0) * 512 + swz(py & 31) * 16);
	const uint32_t *s = (const uint32_t *)src;
	int mb;

	for (mb = mb0; mb < mb1; mb++, d += 128, s += 4) {
		d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = s[3];
	}
}

static void put_c(uint8_t *cp, int r, int mb0, int mb1, const uint8_t *u, const uint8_t *v)
{
	unsigned py = PH / 2 - 1 - (unsigned)r;
	uint32_t *d = (uint32_t *)(cp + (TILE_ROW / 512 * (py >> 5) + (unsigned)mb0) * 512 + swz(py & 31) * 16);
	const uint32_t *a = (const uint32_t *)u, *b = (const uint32_t *)v;
	int mb, k;

	for (mb = mb0; mb < mb1; mb++, d += 128, a += 2, b += 2)
		for (k = 0; k < 2; k++) {
			uint32_t p = a[k], q = b[k];

			d[2 * k] = (p & 0xff) | ((q & 0xff) << 8) | ((p & 0xff00) << 8) | ((q & 0xff00) << 16);
			d[2 * k + 1] = ((p >> 16) & 0xff) | ((q >> 8) & 0xff00) | ((p >> 8) & 0xff0000) | (q & 0xff000000);
		}
}

/* o = f + (t - f) * w / 256, rounded as soft.c's blend_span; wt: a weight per column instead */
static void blend(uint8_t *o, const uint8_t *f, const uint8_t *t, int x0, int x1, int w, const uint16_t *wt, int ws)
{
	int x;

	if (wt)
		for (x = x0; x < x1; x++)
			o[x] = (uint8_t)(f[x] + (((t[x] - f[x]) * wt[x * ws] + 128) >> 8));
	else
		for (x = x0; x < x1; x++)
			o[x] = (uint8_t)(f[x] + (((t[x] - f[x]) * w + 128) >> 8));
}

static void cache_rows(uint32_t base, int r0, int n, int wb)	/* Y rows [r0, r0+n), their chroma */
{
	uint32_t y = base + (uint32_t)r0 * PW, c = base + YS + (uint32_t)(r0 / 2) * (PW / 2);
	uint32_t ny = (uint32_t)n * PW, nc = (uint32_t)(n / 2) * (PW / 2);

	if (wb) {
		vfrt_dcache_wb(y, ny); vfrt_dcache_wb(c, nc); vfrt_dcache_wb(c + CS, nc);
	} else {
		vfrt_dcache_inv(y, ny); vfrt_dcache_inv(c, nc); vfrt_dcache_inv(c + CS, nc);
	}
}

static uint32_t job(const uint32_t *a, int wipe)
{
	static uint16_t wy[PW];				/* the wipe's weight per column */
	const uint8_t *fy = VFRT_KSEG0(a[0]), *fu = fy + YS, *fv = fu + CS;
	const uint8_t *ty = fy + FRAME, *tu = ty + YS, *tv = tu + CS;
	uint8_t *sy = VFRT_KSEG0(a[4] + SHOWN), *su = sy + YS, *sv = su + CS;
	const int16_t *span_y = VFRT_KSEG0(a[4]), *span_c = span_y + PH * 2;
	uint8_t *py = VFRT_KSEG0(a[5]), *pc = py + TILE_Y;
	int r0 = (int)(a[1] & 0x3ff), n = (int)((a[1] >> 10) & 0x3ff);
	int step = (int)((a[1] >> 20) & 15), phase = (int)((a[1] >> 24) & 15);
	int w = (int)(a[2] & 0xffff), b0 = 0, b1 = PW, r, done = 0;
	const uint16_t *wt = 0;

	if (step < 1)
		step = 1;
	if ((r0 | n) & 3 || r0 >= PH || phase >= step)
		return 0;
	if (n > PH - r0)
		n = PH - r0;
	if (wipe) {
		int edge = (int16_t)(a[2] & 0xffff), ramp = (int)(a[2] >> 16), x;

		if (ramp < 1)
			ramp = 1;
		for (x = 0; x < PW; x++) {		/* (one division per column, not per pixel) */
			int v = (edge - x) * 256 / ramp;

			wy[x] = (uint16_t)(v < 0 ? 0 : v > 256 ? 256 : v);
		}
		wt = wy;
		b0 = (int16_t)(a[3] & 0xffff);
		b1 = (int16_t)(a[3] >> 16);
		if (b0 < 0) b0 = 0;
		if (b1 > PW) b1 = PW;
	}
	/* what Linux wrote is read fresh: from, to, the spans; shown's lines are dropped too, as
	 * the 74Kc may have written those rows since (they are written whole below or left alone) */
	cache_rows(a[0], r0, n, 0);
	cache_rows(a[0] + FRAME, r0, n, 0);
	cache_rows(a[4] + SHOWN, r0, n, 0);
	vfrt_dcache_inv(a[4], (PH + PH / 2) * 4);
	vfrt_dcache_inv(a[5] + (uint32_t)((PH - r0 - n) >> 5) * TILE_ROW, (uint32_t)(((PH - 1 - r0) >> 5) - ((PH - r0 - n) >> 5) + 1) * TILE_ROW);
	vfrt_dcache_inv(a[5] + TILE_Y + (uint32_t)((PH / 2 - (r0 + n) / 2) >> 5) * TILE_ROW,
			(uint32_t)(((PH / 2 - 1 - r0 / 2) >> 5) - ((PH / 2 - (r0 + n) / 2) >> 5) + 1) * TILE_ROW);
	for (r = r0; r < r0 + n; r++) {
		int x0 = span_y[2 * r], x1 = span_y[2 * r + 1];

		if (!x1 || r % step != phase)
			continue;
		if (x0 < b0) x0 = b0;
		if (x1 > b1) x1 = b1;
		if (x1 <= x0)
			continue;
		blend(sy + r * PW, fy + r * PW, ty + r * PW, x0, x1, w, wt, 1);
		x0 &= ~15;				/* whole macroblocks for the plane */
		x1 = (x1 + 15) & ~15;
		put_y(py, r, x0 / 16, x1 / 16, sy + r * PW + x0);
		done++;
	}
	for (r = r0 / 2; r < (r0 + n) / 2; r++) {
		int x0 = span_c[2 * r], x1 = span_c[2 * r + 1], o = r * PW / 2;

		if (!x1 || r % step != phase)
			continue;
		if (x0 < b0 / 2) x0 = b0 / 2;
		if (x1 > (b1 + 1) / 2) x1 = (b1 + 1) / 2;
		if (x1 <= x0)
			continue;
		blend(su + o, fu + o, tu + o, x0, x1, w, wt, 2);
		blend(sv + o, fv + o, tv + o, x0, x1, w, wt, 2);
		x0 &= ~7;
		x1 = (x1 + 7) & ~7;
		put_c(pc, r, x0 / 8, x1 / 8, su + o + x0, sv + o + x0);
	}
	/* to DRAM: the shown rows (the 74Kc reads them back) and the plane's tile rows (the display) */
	cache_rows(a[4] + SHOWN, r0, n, 1);
	vfrt_dcache_wb(a[5] + (uint32_t)((PH - r0 - n) >> 5) * TILE_ROW, (uint32_t)(((PH - 1 - r0) >> 5) - ((PH - r0 - n) >> 5) + 1) * TILE_ROW);
	vfrt_dcache_wb(a[5] + TILE_Y + (uint32_t)((PH / 2 - (r0 + n) / 2) >> 5) * TILE_ROW,
		       (uint32_t)(((PH / 2 - 1 - r0 / 2) >> 5) - ((PH / 2 - (r0 + n) / 2) >> 5) + 1) * TILE_ROW);
	return (uint32_t)done;
}

uint32_t vfrt_menu_blend(const uint32_t *a) { return job(a, 0); }
uint32_t vfrt_menu_wipe(const uint32_t *a) { return job(a, 1); }

/* ---------------------------------------------------------------- the ember drift (0x202)
 * out = picture + light, soft.c's plane_out() bit for bit (field_y, field_c and the byte-wise
 * add_field / sub_field of builds without the DSP ASE): the light field in 1/8 level per row
 * pair from the three lights' separable falloffs, a 4x4 ordered dither, saturating adds; Cb and
 * Cr take the positive and the negative part one after the other.
 *   a[0]  VFRT_MENU_BASE: the picture (Y, Cb, Cr), written by the menu when it changes
 *   a[1]  first row | rows << 10, multiples of 4 (40 rows: about 2 ms)
 *   a[2]  VFRT_MENU_LIGHT: the tables for this instant
 *   a[5]  the plane page to write, whole rows
 * Returns the rows written, 0 for a job it refuses. The page is in DRAM before it returns. */
static const uint8_t dith16[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };

static inline int sat8(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

uint32_t vfrt_menu_hello(const uint32_t *a)
{
	(void)a;
	return VFRT_MENU_ABI;
}

uint32_t vfrt_menu_drift(const uint32_t *a)
{
	static uint8_t f[PW], up[PW / 2], un[PW / 2], vp[PW / 2], vn[PW / 2];
	static uint8_t row[PW] __attribute__((aligned(4)));	/* (put_y and put_c read words) */
	int r0 = (int)(a[1] & 0x3ff), n = (int)((a[1] >> 10) & 0x3ff), r, x, j;

	if (!vfrt_menu_valid(a[0], a[2], a[5]) || (r0 | n) & 3 || !n || r0 >= PH || n > PH - r0)
		return 0;
	flush_cache();				/* what the menu wrote is read fresh */
	{
		const struct vfrt_menu_light *L = VFRT_KSEG0(a[2]);
		const uint8_t *by = VFRT_KSEG0(a[0]), *bu = by + YS, *bv = bu + CS;
		uint8_t *py = VFRT_KSEG0(a[5]), *pc = py + TILE_Y;

		for (r = r0; r < r0 + n; r += 2) {
			int r0l = L->luma[0] * L->gy[0][r], r1l = L->luma[1] * L->gy[1][r], r2l = L->luma[2] * L->gy[2][r];
			int have = (r0l | r1l | r2l) != 0;

			if (have)
				for (x = 0; x < PW; x += 2)
					f[x] = f[x + 1] = (uint8_t)sat8((r0l * L->gx[0][x] + r1l * L->gx[1][x] + r2l * L->gx[2][x]) >> 17);
			for (j = 0; j < 2; j++) {
				const uint8_t *s = by + (r + j) * PW, *dd = dith16 + ((r + j) & 3) * 4;

				if (have) {
					for (x = 0; x < PW; x++) {
						int o = f[x] + (dd[x & 3] >> 1);

						row[x] = (uint8_t)sat8(s[x] + ((o > 255 ? 255 : o) >> 3));
					}
					s = row;
				}
				put_y(py, r + j, 0, PW / 16, s);
			}
		}
		for (r = r0 / 2; r < (r0 + n) / 2; r += 2) {
			int b0 = L->cb[0] * L->hy[0][r], b1 = L->cb[1] * L->hy[1][r], b2 = L->cb[2] * L->hy[2][r];
			int c0 = L->cr[0] * L->hy[0][r], c1 = L->cr[1] * L->hy[1][r], c2 = L->cr[2] * L->hy[2][r];
			int have = (b0 | b1 | b2 | c0 | c1 | c2) != 0;

			if (have)
				for (x = 0; x < PW / 2; x += 2) {
					int g0 = L->hx[0][x], g1 = L->hx[1][x], g2 = L->hx[2][x];
					int u = (b0 * g0 + b1 * g1 + b2 * g2) >> 17, v = (c0 * g0 + c1 * g1 + c2 * g2) >> 17;

					up[x] = up[x + 1] = (uint8_t)sat8(u);
					un[x] = un[x + 1] = (uint8_t)sat8(-u);
					vp[x] = vp[x + 1] = (uint8_t)sat8(v);
					vn[x] = vn[x + 1] = (uint8_t)sat8(-v);
				}
			for (j = 0; j < 2; j++) {
				const uint8_t *su = bu + (r + j) * (PW / 2), *sv = bv + (r + j) * (PW / 2);
				const uint8_t *dd = dith16 + ((r + j) & 3) * 4;

				if (have) {
					uint8_t *ou = row, *ov = row + PW / 2;

					for (x = 0; x < PW / 2; x++) {
						int d = dd[x & 3] >> 1, p, m;

						p = up[x] + d; m = un[x] + d;
						ou[x] = (uint8_t)sat8(sat8(su[x] + ((p > 255 ? 255 : p) >> 3)) - ((m > 255 ? 255 : m) >> 3));
						p = vp[x] + d; m = vn[x] + d;
						ov[x] = (uint8_t)sat8(sat8(sv[x] + ((p > 255 ? 255 : p) >> 3)) - ((m > 255 ? 255 : m) >> 3));
					}
					su = ou;
					sv = ov;
				}
				put_c(pc, r + j, 0, PW / 16, su, sv);
			}
		}
	}
	flush_cache();				/* the page to DRAM: the display reads it from there */
	return (uint32_t)n;
}
