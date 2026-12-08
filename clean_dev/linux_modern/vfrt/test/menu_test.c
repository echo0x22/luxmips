/* SPDX-License-Identifier: GPL-2.0-only */
/* kernels_menu.c (built as for the SCPU, -DVFRT_TEST) as a Linux program, run by test_menu.sh:
 * random pictures and spans, the jobs in 32-row bands as the menu would send them, compared with
 * soft.c's own math (blend_into_shown / blend_wipe) and, through the plane's tile layout, with
 * what the display engine would show. Exit status 0 = all equal. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define BASE	0x04B00000u			/* vfrt_test_area[0] is this physical address */
#define FROM	0x04BB5000u
#define AREA	0x05380000u
#define PLANE	0x04B01000u
#define PW	640
#define PH	360
#define YS	(PW * PH)
#define CS	(PW / 2 * PH / 2)
#define FRAME	(YS + 2 * CS)
#define TILE_Y	(40 * 512 * 12)

uint8_t vfrt_test_area[0x900000] __attribute__((aligned(16)));
uint32_t vfrt_menu_blend(const uint32_t *a), vfrt_menu_wipe(const uint32_t *a);
uint32_t vfrt_menu_drift(const uint32_t *a), vfrt_menu_hello(const uint32_t *a);
#include "../vfrt_menu.h"

static uint8_t *P(uint32_t phys) { return vfrt_test_area + (phys - BASE); }
static unsigned swz(unsigned dy) { return (dy & ~3u) | ((dy & 1) << 1) | ((dy & 2) >> 1); }

static int check(const char *what, const uint8_t *ref)
{
	const uint8_t *s = P(AREA + 0x1000), *py = P(PLANE), *pc = py + TILE_Y;
	int r, x, bad = 0;

	if (memcmp(s, ref, FRAME)) {
		for (x = 0; x < FRAME && s[x] == ref[x]; x++)
			;
		printf("%s: shown differs from soft.c's math at byte %d\n", what, x);
		bad = 1;
	}
	for (r = 0; r < PH && !bad; r++) {		/* each plane row: as shown, or not written (0x55) */
		unsigned pr = PH - 1 - r;

		for (x = 0; x < PW && !bad; x++) {
			uint8_t v = py[(40 * (pr >> 5) + (x >> 4)) * 512 + swz(pr & 31) * 16 + (x & 15)];

			if (v != s[r * PW + x] && v != 0x55)
				printf("%s: plane Y differs at row %d column %d\n", what, r, x), bad = 1;
		}
	}
	for (r = 0; r < PH / 2 && !bad; r++) {
		unsigned pr = PH / 2 - 1 - r;

		for (x = 0; x < PW / 2 && !bad; x++) {
			const uint8_t *p = pc + (40 * (pr >> 5) + ((2 * x) >> 4)) * 512 + swz(pr & 31) * 16 + ((2 * x) & 15);

			if ((p[0] != s[YS + r * PW / 2 + x] || p[1] != s[YS + CS + r * PW / 2 + x]) && p[0] != 0x55)
				printf("%s: plane CbCr differs at row %d column %d\n", what, r, x), bad = 1;
		}
	}
	printf("%s: %s\n", what, bad ? "FAIL" : "ok");
	return bad;
}

/* a page the drift kernel wrote: every sample, through the tile layout */
static int check_page(const char *what, const uint8_t *ref, const uint8_t *py)
{
	const uint8_t *pc = py + TILE_Y;
	int r, x, bad = 0;

	for (r = 0; r < PH && !bad; r++) {
		unsigned pr = PH - 1 - r;

		for (x = 0; x < PW && !bad; x++)
			if (py[(40 * (pr >> 5) + (x >> 4)) * 512 + swz(pr & 31) * 16 + (x & 15)] != ref[r * PW + x])
				printf("%s: plane Y differs at row %d column %d\n", what, r, x), bad = 1;
	}
	for (r = 0; r < PH / 2 && !bad; r++) {
		unsigned pr = PH / 2 - 1 - r;

		for (x = 0; x < PW / 2 && !bad; x++) {
			const uint8_t *p = pc + (40 * (pr >> 5) + ((2 * x) >> 4)) * 512 + swz(pr & 31) * 16 + ((2 * x) & 15);

			if (p[0] != ref[YS + r * PW / 2 + x] || p[1] != ref[YS + CS + r * PW / 2 + x])
				printf("%s: plane CbCr differs at row %d column %d\n", what, r, x), bad = 1;
		}
	}
	printf("%s: %s\n", what, bad ? "FAIL" : "ok");
	return bad;
}

static int mix(int f, int t, int w) { return (uint8_t)(f + (((t - f) * w + 128) >> 8)); }

int main(void)
{
	uint8_t *f = P(FROM), *t = f + FRAME, *s = P(AREA + 0x1000);
	static uint8_t ref[FRAME];
	int16_t *sy = (int16_t *)P(AREA), *sc = sy + 2 * PH;
	int i, r, bad = 0, w = 173, step, edge = 300, ramp = 45, b0 = 200, b1 = 345;
	uint16_t wy[PW];
	char name[48];

	srand(7);
	for (i = 0; i < FRAME; i++) {
		f[i] = (uint8_t)rand();
		t[i] = (uint8_t)rand();
	}
	for (r = 0; r < PH; r++) {			/* spans as soft.c finds them; some rows unchanged */
		sy[2 * r] = (int16_t)(r % 7 * 13);
		sy[2 * r + 1] = r % 11 == 5 ? 0 : (int16_t)(PW - r % 5 * 17);
	}
	for (r = 0; r < PH / 2; r++) {
		sc[2 * r] = (int16_t)(r % 3 * 9);
		sc[2 * r + 1] = r % 13 == 4 ? 0 : (int16_t)(PW / 2 - r % 4 * 7);
	}
	for (step = 1; step <= 4; step *= 2) {		/* vfrt_menu_blend: every row set */
		int ph;

		memcpy(s, f, FRAME);
		memset(P(PLANE), 0x55, TILE_Y * 3 / 2);
		for (ph = 0; ph < step; ph++)
			for (r = 0; r < PH; r += 32) {
				uint32_t a[6] = { FROM, (uint32_t)r | 32u << 10 | (uint32_t)step << 20 | (uint32_t)ph << 24,
						  (uint32_t)w, 0, AREA, PLANE };

				vfrt_menu_blend(a);
			}
		memcpy(ref, f, FRAME);
		for (r = 0; r < PH; r++)
			if (sy[2 * r + 1])
				for (i = sy[2 * r]; i < sy[2 * r + 1]; i++)
					ref[r * PW + i] = (uint8_t)mix(f[r * PW + i], t[r * PW + i], w);
		for (r = 0; r < PH / 2; r++)
			if (sc[2 * r + 1])
				for (i = sc[2 * r]; i < sc[2 * r + 1]; i++) {
					int k = YS + r * PW / 2 + i, l = k + CS;

					ref[k] = (uint8_t)mix(f[k], t[k], w);
					ref[l] = (uint8_t)mix(f[l], t[l], w);
				}
		snprintf(name, sizeof(name), "blend, rows in %d set%s", step, step > 1 ? "s" : "");
		bad |= check(name, ref);
	}
	/* vfrt_menu_wipe: one band of the intro's wipe, as soft.c's blend_wipe */
	memcpy(s, f, FRAME);
	memset(P(PLANE), 0x55, TILE_Y * 3 / 2);
	for (r = 0; r < PH; r += 32) {
		uint32_t a[6] = { FROM, (uint32_t)r | 32u << 10 | 1u << 20, (uint32_t)(edge & 0xffff) | (uint32_t)ramp << 16,
				  (uint32_t)(b0 & 0xffff) | (uint32_t)b1 << 16, AREA, PLANE };

		vfrt_menu_wipe(a);
	}
	for (i = 0; i < PW; i++) {
		int v = (edge - i) * 256 / ramp;

		wy[i] = (uint16_t)(v < 0 ? 0 : v > 256 ? 256 : v);
	}
	memcpy(ref, f, FRAME);
	for (r = 0; r < PH; r++) {
		int x0 = sy[2 * r] > b0 ? sy[2 * r] : b0, x1 = sy[2 * r + 1] < b1 ? sy[2 * r + 1] : b1;

		if (sy[2 * r + 1])
			for (i = x0; i < x1; i++)
				ref[r * PW + i] = (uint8_t)mix(f[r * PW + i], t[r * PW + i], wy[i]);
	}
	for (r = 0; r < PH / 2; r++) {
		int x0 = sc[2 * r] > b0 / 2 ? sc[2 * r] : b0 / 2, x1 = sc[2 * r + 1] < (b1 + 1) / 2 ? sc[2 * r + 1] : (b1 + 1) / 2;

		if (sc[2 * r + 1])
			for (i = x0; i < x1; i++) {
				int k = YS + r * PW / 2 + i, l = k + CS;

				ref[k] = (uint8_t)mix(f[k], t[k], wy[2 * i]);
				ref[l] = (uint8_t)mix(f[l], t[l], wy[2 * i]);
			}
	}
	bad |= check("wipe band", ref);
	{						/* a bad band is refused, nothing written */
		uint32_t a[6] = { FROM, 2u | 32u << 10 | 1u << 20, 100, 0, AREA, PLANE };

		if (vfrt_menu_blend(a))
			printf("unaligned band: not refused\n"), bad = 1;
	}

	/* vfrt_menu_drift: every page, 40-row bands, against the formula of soft.c's plane_out()
	 * written out per pixel (no "nothing here" shortcut: it must not change the result) */
	{
		static const uint8_t d16[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
		struct vfrt_menu_light *L = (struct vfrt_menu_light *)P(VFRT_MENU_LIGHT);
		uint8_t *b = P(VFRT_MENU_BASE);
		int pass, x, k;
#define SAT(v) ((v) < 0 ? 0 : (v) > 255 ? 255 : (v))
		for (pass = 0; pass < 3; pass++) {
			uint32_t page = VFRT_MENU_PAGE0 + (uint32_t)(pass + 1) * VFRT_MENU_PAGESZ;	/* pages 1, 2, 3 */

			for (i = 0; i < FRAME; i++)
				b[i] = (uint8_t)(pass == 2 ? 250 - rand() % 12 : rand());	/* pass 2: near white, to saturate */
			for (k = 0; k < 3; k++) {
				L->luma[k] = pass ? 60 + rand() % 150 : 0;		/* pass 0: no light at all */
				L->cb[k] = pass ? rand() % 300 - 150 : 0;
				L->cr[k] = pass ? rand() % 300 - 150 : 0;
				for (x = 0; x < 640; x++) L->gx[k][x] = (uint8_t)(rand() % (pass == 2 ? 256 : 120));
				for (x = 0; x < 360; x++) L->gy[k][x] = (uint8_t)(x % 50 < 4 && pass == 1 ? 0 : rand());
				for (x = 0; x < 320; x++) L->hx[k][x] = (uint8_t)rand();
				for (x = 0; x < 180; x++) L->hy[k][x] = (uint8_t)(x % 30 < 2 && pass == 1 ? 0 : rand());
			}
			if (pass == 1) L->luma[1] = L->luma[2] = 0;
			memset(P(page), 0x55, TILE_Y * 3 / 2);
			for (r = 0; r < PH; r += 40) {
				uint32_t a[6] = { VFRT_MENU_BASE, (uint32_t)r | 40u << 10, VFRT_MENU_LIGHT, 0, 0, page };

				if (vfrt_menu_drift(a) != 40)
					printf("drift: band at row %d refused\n", r), bad = 1;
			}
			for (r = 0; r < PH; r++)
				for (x = 0; x < PW; x++) {
					int p = r & ~1, xe = x & ~1, fl = 0, o;

					for (k = 0; k < 3; k++) fl += L->luma[k] * L->gy[k][p] * L->gx[k][xe];
					o = SAT(fl >> 17) + (d16[(r & 3) * 4 + (x & 3)] >> 1);
					ref[r * PW + x] = (uint8_t)SAT(b[r * PW + x] + ((o > 255 ? 255 : o) >> 3));
				}
			for (r = 0; r < PH / 2; r++)
				for (x = 0; x < PW / 2; x++) {
					int p = r & ~1, xe = x & ~1, u = 0, v = 0, d = d16[(r & 3) * 4 + (x & 3)] >> 1, pp, mm, o = r * PW / 2 + x;

					for (k = 0; k < 3; k++) {
						u += L->cb[k] * L->hy[k][p] * L->hx[k][xe];
						v += L->cr[k] * L->hy[k][p] * L->hx[k][xe];
					}
					u >>= 17; v >>= 17;
					pp = SAT(u) + d; mm = SAT(-u) + d;
					ref[YS + o] = (uint8_t)SAT(SAT(b[YS + o] + ((pp > 255 ? 255 : pp) >> 3)) - ((mm > 255 ? 255 : mm) >> 3));
					pp = SAT(v) + d; mm = SAT(-v) + d;
					ref[YS + CS + o] = (uint8_t)SAT(SAT(b[YS + CS + o] + ((pp > 255 ? 255 : pp) >> 3)) - ((mm > 255 ? 255 : mm) >> 3));
				}
			snprintf(name, sizeof(name), "drift, page %d%s", pass + 1, pass == 0 ? " (no light)" : pass == 2 ? " (saturating)" : "");
			bad |= check_page(name, ref, P(page));
		}
		{	/* jobs that must be refused: foreign addresses, bands that are not whole rows of four */
			uint32_t good[6] = { VFRT_MENU_BASE, 0u | 40u << 10, VFRT_MENU_LIGHT, 0, 0, VFRT_MENU_PAGE0 }, t[6];
			int refused = 0;

			memcpy(t, good, sizeof(t)); t[0] += 4; refused += vfrt_menu_drift(t) == 0;
			memcpy(t, good, sizeof(t)); t[2] = VFRT_MENU_BASE; refused += vfrt_menu_drift(t) == 0;
			memcpy(t, good, sizeof(t)); t[5] += 512; refused += vfrt_menu_drift(t) == 0;
			memcpy(t, good, sizeof(t)); t[5] = VFRT_MENU_PAGE0 + VFRT_MENU_PAGES * VFRT_MENU_PAGESZ; refused += vfrt_menu_drift(t) == 0;
			memcpy(t, good, sizeof(t)); t[5] = 0x05000000u; refused += vfrt_menu_drift(t) == 0;
			memcpy(t, good, sizeof(t)); t[1] = 2u | 40u << 10; refused += vfrt_menu_drift(t) == 0;
			memcpy(t, good, sizeof(t)); t[1] = 0u | 42u << 10; refused += vfrt_menu_drift(t) == 0;
			memcpy(t, good, sizeof(t)); t[1] = 340u | 40u << 10; refused += vfrt_menu_drift(t) == 0;
			memcpy(t, good, sizeof(t)); t[1] = 0; refused += vfrt_menu_drift(t) == 0;
			printf("drift: %d of 9 bad jobs refused, hello %s\n", refused, vfrt_menu_hello(good) == VFRT_MENU_ABI ? "ok" : "WRONG");
			bad |= refused != 9 || vfrt_menu_hello(good) != VFRT_MENU_ABI;
		}
	}
	return bad;
}
