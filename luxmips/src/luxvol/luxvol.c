/* SPDX-License-Identifier: GPL-2.0-only */
/* luxvol: system volume for LuxMIPS.
 *   luxvol                 print the level
 *   luxvol --apply         apply the remembered level (boot, after snd-vf320 is loaded)
 *   luxvol N | +N | -N     set / change the level (0..30), "mute", "unmute"
 *   luxvol --daemon        follow the remote: VOL+/VOL- (with autorepeat) and MUTE.
 *   luxvol --chime-sync    copy the level to the loader's boot chime (VFBOOT:/vf320.chime)
 * The loader (OmniBoot 2611171204 and later) plays its boot chime at the system volume: "mute"
 * or level 0 = no chime. The CLI updates it at once, the daemon 3 s after the last key and on a
 * 30 s check (apps change the level through luxvol.h without telling the daemon). vf-boot
 * writes the file only when the value differs, so the stick sees a write only when the volume
 * really changed.
 * Apps that need those keys grab the input device (EVIOCGRAB); while grabbed, the daemon gets
 * nothing and the app offers volume in its own "hold MENU" panel (luxvol.h). */
#include <dirent.h>
#include <stdint.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <sys/mman.h>
#include <time.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/wait.h>
#include "luxvol.h"

#include "../luxpadmap.h"

/* ---- on-screen volume capsule ----------------------------------------------------------
 * Matches LuxMenu's frosted dark-glass volume HUD (ui/shared.c), drawn straight into the
 * 1280x720x32 premultiplied ARGB8888 framebuffer (rows bottom-up: the panel is mounted
 * upside down) when luxvol handles the remote directly (e.g. standalone player or console).
 * Pure integer fixed-point SDF rendering: zero floating point (MIPS 74Kc has no FPU). */
#define FB_W	1280
#define FB_H	720
#define OSD_MS	1800
#define OSD_X	40			/* matches disp_dev.c volume OSD slot {40,574,502,658} */
#define OSD_Y	574
#define OSD_W	464
#define OSD_H	84

#define C_INK	0xFFF0DAu
#define C_BEAM	0xFFF4E4u
#define C_LUX	0xFFD696u
#define C_AMBER	0xF5A63Cu
#define C_MUTE	0x948572u
#define C_WHITE	0xFFFFFFu
#define C_CAST	0xFF6054u

static uint32_t *fbm, saved[OSD_W * OSD_H], osd_buf[OSD_W * OSD_H];
static int osd_shown;
static size_t fblen;

static inline int iclamp(int v, int lo, int hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

static inline uint32_t isqrt32(uint32_t v)
{
	uint32_t res = 0, bit = 1u << 30;

	while (bit > v)
		bit >>= 2;
	while (bit) {
		if (v >= res + bit) {
			v -= res + bit;
			res = (res >> 1) + bit;
		} else {
			res >>= 1;
		}
		bit >>= 2;
	}
	return res;
}

static inline uint32_t d255x2(uint32_t x)
{
	return ((x + 0x00800080u + ((x >> 8) & 0x00ff00ffu)) >> 8) & 0x00ff00ffu;
}

/* straight colour c (0xRRGGBB) at alpha a over premultiplied ARGB8888 d */
static inline uint32_t over_px(uint32_t d, uint32_t c, unsigned a)
{
	unsigned ia;
	uint32_t rb, ag;

	if (!a)
		return d;
	ia = 255u - a;
	rb = (c & 0xff00ffu) * a + (d & 0xff00ffu) * ia;
	ag = (((c >> 8) & 0xffu) | 0xff0000u) * a + ((d >> 8) & 0xff00ffu) * ia;
	return d255x2(rb) | (d255x2(ag) << 8);
}

static inline uint32_t mix_rgb(uint32_t a, uint32_t b, int t)
{
	int it;
	uint32_t r, g, bl;

	t = iclamp(t, 0, 256);
	it = 256 - t;
	r = (((a >> 16) & 255u) * (uint32_t)it + ((b >> 16) & 255u) * (uint32_t)t + 128u) >> 8;
	g = (((a >> 8) & 255u) * (uint32_t)it + ((b >> 8) & 255u) * (uint32_t)t + 128u) >> 8;
	bl = ((a & 255u) * (uint32_t)it + (b & 255u) * (uint32_t)t + 128u) >> 8;
	return (r << 16) | (g << 8) | bl;
}

static inline void blend_at(uint32_t *dst, int x, int y, uint32_t c, unsigned a)
{
	if (a && (unsigned)x < OSD_W && (unsigned)y < OSD_H)
		dst[(size_t)y * OSD_W + x] = over_px(dst[(size_t)y * OSD_W + x], c, a);
}

/* Antialiased rounded rectangle (fill when w16 == 0, stroke when w16 > 0).
 * Coordinates in pixels, radius r in pixels, stroke width w16 in 1/16 px. */
static void osd_rrect(uint32_t *dst, int x0, int y0, int x1, int y1, int r, int w16, uint32_t c, unsigned a)
{
	int pad = (w16 + 31) / 16 + 2;
	int bx0 = iclamp(x0 - pad, 0, OSD_W - 1), bx1 = iclamp(x1 + pad, 0, OSD_W - 1);
	int by0 = iclamp(y0 - pad, 0, OSD_H - 1), by1 = iclamp(y1 + pad, 0, OSD_H - 1);
	int cx16 = (x0 + x1) * 8, cy16 = (y0 + y1) * 8;
	int hx16 = (x1 - x0) * 8, hy16 = (y1 - y0) * 8;
	int r16 = r * 16, hw16 = w16 / 2, x, y;

	if (r16 > hx16) r16 = hx16;
	if (r16 > hy16) r16 = hy16;
	hx16 -= r16;
	hy16 -= r16;
	for (y = by0; y <= by1; y++) {
		int py = y * 16 + 8;
		int qy = (py > cy16 ? py - cy16 : cy16 - py) - hy16;

		for (x = bx0; x <= bx1; x++) {
			int px = x * 16 + 8;
			int qx = (px > cx16 ? px - cx16 : cx16 - px) - hx16;
			int ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
			int d16, cov;

			if (ox || oy) {
				d16 = (int)isqrt32((uint32_t)(ox * ox + oy * oy)) - r16;
			} else {
				d16 = (qx > qy ? qx : qy) - r16;
			}
			if (w16 == 0)
				cov = iclamp(8 - d16, 0, 16);
			else {
				int ad = d16 < 0 ? -d16 : d16;
				cov = iclamp(hw16 + 8 - ad, 0, 16);
			}
			if (cov)
				blend_at(dst, x, y, c, (a * (unsigned)cov + 8u) >> 4);
		}
	}
}

static void osd_disc(uint32_t *dst, int cx16, int cy16, int r16, uint32_t c, unsigned a)
{
	int pad = (r16 + 31) / 16 + 2;
	int bx0 = iclamp(cx16 / 16 - pad, 0, OSD_W - 1), bx1 = iclamp(cx16 / 16 + pad, 0, OSD_W - 1);
	int by0 = iclamp(cy16 / 16 - pad, 0, OSD_H - 1), by1 = iclamp(cy16 / 16 + pad, 0, OSD_H - 1);
	int x, y;

	for (y = by0; y <= by1; y++) {
		int dy = y * 16 + 8 - cy16;

		for (x = bx0; x <= bx1; x++) {
			int dx = x * 16 + 8 - cx16;
			int d16 = (int)isqrt32((uint32_t)(dx * dx + dy * dy)) - r16;
			int cov = iclamp(8 - d16, 0, 16);

			if (cov)
				blend_at(dst, x, y, c, (a * (unsigned)cov + 8u) >> 4);
		}
	}
}

static void osd_ring(uint32_t *dst, int cx16, int cy16, int r16, int w16, uint32_t c, unsigned a)
{
	int pad = (r16 + w16 + 31) / 16 + 2;
	int bx0 = iclamp(cx16 / 16 - pad, 0, OSD_W - 1), bx1 = iclamp(cx16 / 16 + pad, 0, OSD_W - 1);
	int by0 = iclamp(cy16 / 16 - pad, 0, OSD_H - 1), by1 = iclamp(cy16 / 16 + pad, 0, OSD_H - 1);
	int hw16 = w16 / 2, x, y;

	for (y = by0; y <= by1; y++) {
		int dy = y * 16 + 8 - cy16;

		for (x = bx0; x <= bx1; x++) {
			int dx = x * 16 + 8 - cx16;
			int d16 = (int)isqrt32((uint32_t)(dx * dx + dy * dy)) - r16;
			int ad = d16 < 0 ? -d16 : d16;
			int cov = iclamp(hw16 + 8 - ad, 0, 16);

			if (cov)
				blend_at(dst, x, y, c, (a * (unsigned)cov + 8u) >> 4);
		}
	}
}

/* Antialiased round-capped line segment; endpoints and stroke width w16 in 1/16 px. */
static void osd_seg(uint32_t *dst, int x0, int y0, int x1, int y1, int w16, uint32_t c, unsigned a)
{
	int r16 = w16 / 2, pad = (r16 + 31) / 16 + 2;
	int lo_x = x0 < x1 ? x0 : x1, hi_x = x0 > x1 ? x0 : x1;
	int lo_y = y0 < y1 ? y0 : y1, hi_y = y0 > y1 ? y0 : y1;
	int bx0 = iclamp(lo_x / 16 - pad, 0, OSD_W - 1), bx1 = iclamp(hi_x / 16 + pad, 0, OSD_W - 1);
	int by0 = iclamp(lo_y / 16 - pad, 0, OSD_H - 1), by1 = iclamp(hi_y / 16 + pad, 0, OSD_H - 1);
	int vx = x1 - x0, vy = y1 - y0;
	int64_t len2 = (int64_t)vx * vx + (int64_t)vy * vy;
	int x, y;

	for (y = by0; y <= by1; y++) {
		int py = y * 16 + 8;

		for (x = bx0; x <= bx1; x++) {
			int px = x * 16 + 8;
			int dx, dy, cov;
			uint32_t d16;

			if (len2 == 0) {
				dx = px - x0;
				dy = py - y0;
			} else {
				int64_t dot = (int64_t)(px - x0) * vx + (int64_t)(py - y0) * vy;

				if (dot <= 0) {
					dx = px - x0;
					dy = py - y0;
				} else if (dot >= len2) {
					dx = px - x1;
					dy = py - y1;
				} else {
					int cx = x0 + (int)((dot * vx + (len2 >> 1)) / len2);
					int cy = y0 + (int)((dot * vy + (len2 >> 1)) / len2);
					dx = px - cx;
					dy = py - cy;
				}
			}
			d16 = isqrt32((uint32_t)(dx * dx + dy * dy));
			cov = iclamp(r16 + 8 - (int)d16, 0, 16);
			if (cov)
				blend_at(dst, x, y, c, (a * (unsigned)cov + 8u) >> 4);
		}
	}
}

/* Antialiased speaker glyph centered at (icx, cy), matching LuxMenu's ("sound", 110, 22) style. */
static void osd_speaker(uint32_t *dst, int icx, int cy, int level, int muted, uint32_t c)
{
	int x, y, sx, sy;

	/* 4x4 supersampled speaker body: rounded box [-10..-5, -4..+4] + flare cone [-5..+1, -4..-9..+9..+4] */
	for (y = cy - 11; y <= cy + 11; y++) {
		for (x = icx - 12; x <= icx + 4; x++) {
			int hits = 0;

			for (sy = 0; sy < 4; sy++) {
				int py4 = (y - cy) * 4 + sy - 2;	/* quarter-px from cy */

				for (sx = 0; sx < 4; sx++) {
					int px4 = (x - icx) * 4 + sx - 2;
					int ay4 = py4 < 0 ? -py4 : py4;

					if (px4 >= -40 && px4 <= -20 && ay4 <= 16)
						hits++;
					else if (px4 > -20 && px4 <= 4) {
						/* linear flare from half-height 16 at px4=-20 to 34 at px4=+4 */
						int hh = 16 + (px4 + 20) * 18 / 24;
						if (ay4 <= hh)
							hits++;
					}
				}
			}
			if (hits)
				blend_at(dst, x, y, c, (unsigned)(hits * 255 + 8) >> 4);
		}
	}
	/* Sound wave arcs on the right when audible (1 arc for low volume, 2 arcs for medium/high) */
	if (!muted && level > 0) {
		int waves = level > 10 ? 2 : 1;
		int w;

		for (w = 0; w < waves; w++) {
			int r16 = w == 0 ? 96 : 156;	/* 6.0 px and 9.75 px */
			int cx16 = (icx + 2) * 16, cy16 = cy * 16;
			int hw16 = 17;			/* ~2.1 px stroke */

			for (y = cy - 11; y <= cy + 11; y++) {
				int dy = y * 16 + 8 - cy16;
				int ady = dy < 0 ? -dy : dy;

				for (x = icx + 3; x <= icx + 15; x++) {
					int dx = x * 16 + 8 - cx16;

					if (dx <= 0 || ady * 10 > dx * 9)
						continue;	/* ~±42° sector */
					int d16 = (int)isqrt32((uint32_t)(dx * dx + dy * dy)) - r16;
					int ad = d16 < 0 ? -d16 : d16;
					int cov = iclamp(hw16 + 8 - ad, 0, 16);

					if (cov)
						blend_at(dst, x, y, c, (255u * (unsigned)cov + 8u) >> 4);
				}
			}
		}
	}
}

/* Smooth geometric vector digits 0..9 (14 px cell advance, 20 px cap height, 3.0 px stroke).
 * Built from subpixel-antialiased polylines rendered into an alpha mask so overlapping strokes
 * never double-alpha; pure integer, zero FPU. */
static void digit_seg_mask(uint8_t *mask, int mw, int mh, int x0, int y0, int x1, int y1, int r16)
{
	int vx = x1 - x0, vy = y1 - y0;
	int64_t len2 = (int64_t)vx * vx + (int64_t)vy * vy;
	int x, y;

	for (y = 0; y < mh; y++) {
		int py = y * 16 + 8;

		for (x = 0; x < mw; x++) {
			int px = x * 16 + 8;
			int dx, dy, cov;
			uint32_t d16;

			if (len2 == 0) {
				dx = px - x0;
				dy = py - y0;
			} else {
				int64_t dot = (int64_t)(px - x0) * vx + (int64_t)(py - y0) * vy;

				if (dot <= 0) {
					dx = px - x0;
					dy = py - y0;
				} else if (dot >= len2) {
					dx = px - x1;
					dy = py - y1;
				} else {
					int cx = x0 + (int)((dot * vx + (len2 >> 1)) / len2);
					int cy = y0 + (int)((dot * vy + (len2 >> 1)) / len2);
					dx = px - cx;
					dy = py - cy;
				}
			}
			d16 = isqrt32((uint32_t)(dx * dx + dy * dy));
			cov = iclamp(r16 + 8 - (int)d16, 0, 16);
			if (cov) {
				uint8_t v = (uint8_t)((cov * 255 + 8) >> 4);

				if (v > mask[y * mw + x])
					mask[y * mw + x] = v;
			}
		}
	}
}

/* Coordinates in 1/2-pixel units on a 12x20 box (shifted by +2 px margin into 18x26 mask).
 * Negative x (-1) starts a new stroke; (-2) ends the glyph. */
static void osd_digit(uint32_t *dst, int ox, int oy, char ch, uint32_t c, unsigned a)
{
	static const int8_t g0[] = {
		12,0, 18,1, 22,5, 24,11, 24,29, 22,35, 18,39, 12,40,
		6,39, 2,35, 0,29, 0,11, 2,5, 6,1, 12,0, -2,0
	};
	static const int8_t g1[] = {
		5,7, 13,0, 13,40, -1,0, 5,40, 21,40, -2,0
	};
	static const int8_t g2[] = {
		1,10, 3,4, 8,1, 13,0, 19,2, 23,6, 23,12, 20,18, 1,40, 24,40, -2,0
	};
	static const int8_t g3[] = {
		2,6, 6,1, 13,0, 19,2, 23,6, 23,12, 19,17, 13,19, 10,19,
		-1,0, 13,19, 20,21, 24,26, 24,33, 20,38, 13,40, 6,39, 1,34, -2,0
	};
	static const int8_t g4[] = {
		18,40, 18,0, 0,27, 25,27, -2,0
	};
	static const int8_t g5[] = {
		22,0, 3,0, 2,17, 8,14, 15,14, 21,17, 24,23, 24,31, 20,37, 13,40, 6,39, 1,34, -2,0
	};
	static const int8_t g6[] = {
		21,4, 16,0, 10,1, 4,6, 1,15, 1,28, 4,36, 10,40, 17,40, 22,36, 24,29,
		22,22, 17,18, 10,18, 4,21, 1,26, -2,0
	};
	static const int8_t g7[] = {
		1,0, 24,0, 9,40, -2,0
	};
	static const int8_t g8[] = {
		12,19, 6,17, 2,13, 2,7, 6,2, 12,0, 18,2, 22,7, 22,13, 18,17, 12,19,
		5,21, 1,26, 1,33, 5,38, 12,40, 19,38, 23,33, 23,26, 19,21, 12,19, -2,0
	};
	static const int8_t g9[] = {
		3,36, 8,40, 14,39, 20,34, 23,25, 23,12, 20,4, 14,0, 7,0, 2,4, 0,11,
		2,18, 7,22, 14,22, 20,19, 23,14, -2,0
	};
	static const int8_t gdash[] = { 3,21, 21,21, -2,0 };
	static const int8_t *const tbl[10] = { g0, g1, g2, g3, g4, g5, g6, g7, g8, g9 };
	const int8_t *p = (ch >= '0' && ch <= '9') ? tbl[ch - '0'] : gdash;
	uint8_t mask[18 * 26];
	int have = 0, px = 0, py = 0, x, y;

	memset(mask, 0, sizeof(mask));
	for (; p[0] != -2; p += 2) {
		if (p[0] == -1) {
			have = 0;
			continue;
		}
		int nx = 3 * 16 + p[0] * 8;	/* 3 px left margin + 1/2-px coords */
		int ny = 3 * 16 + p[1] * 8;	/* 3 px top margin */

		if (have)
			digit_seg_mask(mask, 18, 26, px, py, nx, ny, 22);	/* 2.75 px bold stroke */
		px = nx;
		py = ny;
		have = 1;
	}
	for (y = 0; y < 26; y++)
		for (x = 0; x < 18; x++)
			if (mask[y * 18 + x])
				blend_at(dst, ox + x - 3, oy + y - 3, c,
					 (a * (unsigned)mask[y * 18 + x] + 127u) / 255u);
}

static void osd_render_capsule(uint32_t *dst, const uint32_t *bg, int level, int muted)
{
	/* Matches luxmenu/ui/shared.c vol_hud_draw() geometry & palette */
	const int x0 = 8, y0 = 8, x1 = 452, y1 = 74;
	const int cy = (y0 + y1) / 2;		/* 41 */
	const int icx = x0 + 35;		/* 43 */
	const int tx0 = x0 + 74, tx1 = x1 - 80;	/* 82 .. 372, span = 290 */
	const int span = tx1 - tx0;
	const int eff = muted ? 0 : iclamp(level, 0, LUXVOL_MAX);
	const int fw = (eff * span + LUXVOL_MAX / 2) / LUXVOL_MAX;
	const int boosted = !muted && level > LUXVOL_UNITY;
	const int warm_t = eff * 256 / LUXVOL_MAX;
	uint32_t rim_c, pill_c, ring_c, fill_c;
	char num[4];
	int t, nlen, nx, i;

	memcpy(dst, bg, (size_t)OSD_W * OSD_H * sizeof(uint32_t));

	/* Soft elevation shadow */
	osd_rrect(dst, x0 - 3, y0 - 1, x1 + 3, y1 + 4, 35, 0, 0x050609u, 130);

	/* Frosted dark-glass stadium capsule */
	osd_rrect(dst, x0, y0, x1, y1, 33, 0, 0x13161Eu, 242);
	rim_c = muted ? 0x4C5361u : mix_rgb(0x545C6Au, boosted ? C_CAST : C_LUX, 64 + level * 44 / LUXVOL_MAX);
	osd_rrect(dst, x0, y0, x1, y1, 33, 20, rim_c, 220);

	/* Expressive speaker medallion */
	pill_c = (muted || !level) ? 0x252933u : mix_rgb(0x322619u, boosted ? C_CAST : C_AMBER, 52 + level * 92 / LUXVOL_MAX);
	ring_c = muted ? 0x4E5564u : mix_rgb(C_LUX, C_WHITE, 50);
	osd_disc(dst, icx * 16, cy * 16, 22 * 16, pill_c, 255);
	osd_ring(dst, icx * 16, cy * 16, 22 * 16, 20, ring_c, muted ? 150 : 128);
	osd_speaker(dst, icx, cy, level, muted, muted ? C_MUTE : mix_rgb(C_INK, C_WHITE, 60));
	if (muted) {
		osd_seg(dst, (icx - 11) * 16, (cy + 11) * 16, (icx + 11) * 16, (cy - 11) * 16, 64, 0x252933u, 255);
		osd_seg(dst, (icx - 10) * 16, (cy + 10) * 16, (icx + 10) * 16, (cy - 10) * 16, 36, C_CAST, 255);
	}

	/* Expressive rounded track + micro-ticks */
	osd_rrect(dst, tx0, cy - 8, tx1, cy + 8, 8, 0, 0x252A34u, 245);
	osd_rrect(dst, tx0, cy - 8, tx1, cy + 8, 8, 16, 0x3D4454u, 150);
	for (t = 1; t < 10; t++) {
		int mx = tx0 + span * t / 10;

		if (mx > tx0 + fw + 6 && mx < tx1 - 6)
			osd_seg(dst, mx * 16, (cy - 3) * 16, mx * 16, (cy + 3) * 16, 20, 0x5B6475u, 115);
	}
	if (!muted && fw > 0) {
		int rfill = fw < 16 ? fw / 2 : 8;

		fill_c = boosted ? mix_rgb(C_AMBER, C_CAST, (level - LUXVOL_UNITY) * 140 / (LUXVOL_MAX - LUXVOL_UNITY))
				 : mix_rgb(C_AMBER, C_LUX, (warm_t * 115) >> 8);
		osd_rrect(dst, tx0, cy - 8, tx0 + fw, cy + 8, rfill, 0, fill_c, 255);
		if (fw > 18)
			osd_seg(dst, (tx0 + 7) * 16, (cy - 4) * 16, (tx0 + fw - 7) * 16, (cy - 4) * 16, 28, C_WHITE, 85);
	}
	if (!muted) {
		int hx = iclamp(tx0 + fw, tx0 + 5, tx1 - 5);

		osd_rrect(dst, hx - 4, cy - 12, hx + 4, cy + 12, 4, 0, 0x0B0D12u, 185);
		osd_rrect(dst, hx - 2, cy - 11, hx + 2, cy + 11, 2, 0, C_BEAM, 255);
	}

	/* Crisp right-aligned level readout */
	if (muted)
		snprintf(num, sizeof(num), "-");
	else
		snprintf(num, sizeof(num), "%d", level);
	nlen = (int)strlen(num);
	nx = x1 - 22 - nlen * 16;
	for (i = 0; i < nlen; i++)
		osd_digit(dst, nx + i * 16, cy - 10, num[i], muted ? C_MUTE : (boosted ? C_LUX : C_INK), 255);
}

static uint32_t *fb_at(int x, int y)		/* screen coordinates; the rows are stored bottom-up */
{
	return &fbm[(size_t)(FB_H - 1 - y) * FB_W + x];
}

static int fb_ready(void)
{
	struct fb_var_screeninfo v;
	int fd;

	if (fbm)
		return 1;
	fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (fd < 0)
		return 0;
	if (ioctl(fd, FBIOGET_VSCREENINFO, &v) || v.bits_per_pixel != 32 || v.xres != FB_W || v.yres != FB_H) {
		close(fd);
		return 0;
	}
	fblen = FB_W * FB_H * 4;
	fbm = mmap(NULL, fblen, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	close(fd);
	if (fbm == MAP_FAILED)
		fbm = NULL;
	return fbm != NULL;
}

static void osd_hide(void)
{
	int y;

	if (!osd_shown || !fbm)
		return;
	for (y = 0; y < OSD_H; y++)
		memcpy(fb_at(OSD_X, OSD_Y + y), &saved[y * OSD_W], OSD_W * 4);
	osd_shown = 0;
	munmap(fbm, fblen);		/* re-check the mode next time: an app may have changed it */
	fbm = NULL;
}

static void osd_show(int level, int muted)
{
	int y;

	if (!fb_ready())
		return;
	if (!osd_shown)
		for (y = 0; y < OSD_H; y++)
			memcpy(&saved[y * OSD_W], fb_at(OSD_X, OSD_Y + y), OSD_W * 4);
	osd_shown = 1;
	osd_render_capsule(osd_buf, saved, level, muted);
	for (y = 0; y < OSD_H; y++)
		memcpy(fb_at(OSD_X, OSD_Y + y), &osd_buf[y * OSD_W], OSD_W * 4);
}

static void show(int level, int muted)
{
	int d = luxvol_table[level].ddb;	/* tenths of a dB; integer only (no FPU) */

	if (level)
		printf("volume %d/%d%s (%c%d.%d dB)\n", level, LUXVOL_MAX, muted ? " muted" : "",
		       d < 0 ? '-' : '+', (d < 0 ? -d : d) / 10, (d < 0 ? -d : d) % 10);
	else
		printf("volume 0/%d (silent)\n", LUXVOL_MAX);
}

/* ---- boot chime level on the stick ------------------------------------------------------ */
#ifndef CHIME_TOOL
#define CHIME_TOOL	"/usr/local/bin/vf-boot"
#endif
#define CHIME_DEBOUNCE_MS 3000
#define CHIME_CHECK_MS	30000
#define CHIME_BOOST	2	/* +5.5 dB: level 15 -> chime level 17, peak 1264 */

/* 64-bit: a 32-bit long wraps after 24.8 days of uptime, and from then on every deadline below
 * would lie in the "future" for another 24.8 days (poll timeout 0: the daemon spins, the bar stays). */
static long long now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000LL + t.tv_nsec / 1000000L;
}

/* "mute" when muted or silent, else the level; runs vf-boot, which writes only on change. */
static int chime_sync(int level, int muted)
{
	static char last[8];
	char word[8];
	pid_t pid;
	int st;

	if (muted || level <= 0)
		snprintf(word, sizeof(word), "mute");
	else
		/* the loader chime sits CHIME_BOOST steps above the system volume: without the
		 * boost the default level 15 gives the chime a peak of only 671, barely audible */
		snprintf(word, sizeof(word), "%d", level + CHIME_BOOST > LUXVOL_MAX ? LUXVOL_MAX :
			 level + CHIME_BOOST);
	if (!strcmp(word, last) || access(CHIME_TOOL, X_OK))
		return 0;
	pid = fork();
	if (pid < 0)
		return -1;
	if (!pid) {
		int fd = open("/dev/null", O_RDWR);

		if (fd >= 0) {
			dup2(fd, 0);
			dup2(fd, 1);
			dup2(fd, 2);
		}
		execl(CHIME_TOOL, "vf-boot", "chime", word, (char *)NULL);
		_exit(127);
	}
	if (waitpid(pid, &st, 0) == pid && WIFEXITED(st) && !WEXITSTATUS(st)) {
		snprintf(last, sizeof(last), "%s", word);
		return 0;
	}
	return -1;	/* stick absent or busy: the next change or check tries again */
}

/* Input devices come and go: luxremote recreates its uinput devices on every restart, and
 * the remote/HID modules load in the background after this daemon starts. A removed device's
 * fd polls as POLLERR|POLLHUP forever, which would spin a plain poll loop at 100 % CPU. So: watch
 * /dev/input with inotify, drop dead fds, and rescan when nodes appear. */
#include <sys/inotify.h>

#define MAXDEV	16
static struct pollfd pfd[MAXDEV + 1];	/* pfd[0] = inotify on /dev/input, then the input devices */
static int npfd;

static void rescan(void)
{
	struct dirent *de;
	DIR *d;
	int i;

	for (i = 1; i < npfd; i++)
		close(pfd[i].fd);
	npfd = 1;
	d = opendir("/dev/input");
	while (d && (de = readdir(d)) && npfd < MAXDEV + 1) {
		char path[300];

		if (strncmp(de->d_name, "event", 5))
			continue;
		snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
		pfd[npfd].fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
		pfd[npfd].events = POLLIN;
		pfd[npfd].revents = 0;
		if (pfd[npfd].fd >= 0 && luxpad_is_motion_sensor(pfd[npfd].fd))
			close(pfd[npfd].fd);	/* a controller's accelerometer: a flood of events for nobody */
		else if (pfd[npfd].fd >= 0)
			npfd++;
	}
	if (d)
		closedir(d);
}

static int daemon_loop(void)
{
	long long osd_until = 0, chime_due = 0, next_check;
	int level, muted, i;

	pfd[0].fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	pfd[0].events = POLLIN;
	if (pfd[0].fd >= 0)
		inotify_add_watch(pfd[0].fd, "/dev/input", IN_CREATE | IN_DELETE | IN_ATTRIB);
	npfd = 1;
	rescan();
	luxvol_load(&level, &muted);
	luxvol_set(level, muted);
	chime_sync(level, muted);
	next_check = now_ms() + CHIME_CHECK_MS;
	for (;;) {
		long long now = now_ms(), wait = next_check - now;
		int r;

		if (osd_shown && osd_until - now < wait)
			wait = osd_until - now;
		if (chime_due && chime_due - now < wait)
			wait = chime_due - now;
		r = poll(pfd, npfd, wait < 0 ? 0 : (int)wait);
		if (r > 0 && (pfd[0].revents & POLLIN)) {	/* a node appeared or vanished */
			char buf[512];

			while (read(pfd[0].fd, buf, sizeof(buf)) > 0)
				;
			usleep(100000);	/* let mdev/devtmpfs settle the permissions */
			rescan();
			continue;
		}
		now = now_ms();
		if (osd_shown && now >= osd_until)
			osd_hide();
		if ((chime_due && now >= chime_due) || now >= next_check) {
			luxvol_load(&level, &muted);	/* an app may have changed it */
			chime_sync(level, muted);
			chime_due = 0;
			next_check = now + CHIME_CHECK_MS;
		}
		if (r <= 0)
			continue;
		for (i = 1; i < npfd; i++) {
			struct input_event ev;
			int old, oldm;

			if (pfd[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {	/* device gone */
				close(pfd[i].fd);
				pfd[i] = pfd[--npfd];
				i--;
				continue;
			}
			if (!(pfd[i].revents & POLLIN) || read(pfd[i].fd, &ev, sizeof(ev)) != sizeof(ev))
				continue;
			if (ev.type != EV_KEY || !ev.value)
				continue;
			if (ev.code != KEY_VOLUMEUP && ev.code != KEY_VOLUMEDOWN &&
			    !(ev.code == KEY_MUTE && ev.value == 1))
				continue;
			luxvol_load(&old, &oldm);	/* a game or the phone may have changed it */
			level = old;
			muted = ev.code == KEY_MUTE && !oldm;
			if (ev.code == KEY_VOLUMEUP && level < LUXVOL_MAX)
				level++;
			if (ev.code == KEY_VOLUMEDOWN && level > 0)
				level--;
			if (level != old || muted != oldm) {
				luxvol_set(level, muted);
				chime_due = now_ms() + CHIME_DEBOUNCE_MS;
			}
			osd_show(level, muted);	/* also at the ends of the range */
			osd_until = now_ms() + OSD_MS;
		}
	}
	return 0;
}

int main(int argc, char **argv)
{
	int level, muted;

	luxvol_load(&level, &muted);
	if (argc < 2) {
		show(level, muted);
		return 0;
	}
	if (!strcmp(argv[1], "--daemon"))
		return daemon_loop();
	if (!strcmp(argv[1], "--osd-test")) {	/* draw the bar for 3 s (screenshots, checks) */
		osd_show(level, muted);
		sleep(3);
		osd_hide();
		return 0;
	}
	if (!strcmp(argv[1], "--apply"))
		return luxvol_set(level, muted) ? 1 : 0;
	if (!strcmp(argv[1], "--chime-sync"))
		return chime_sync(level, muted) ? 1 : 0;
	if (!strcmp(argv[1], "mute"))
		muted = 1;
	else if (!strcmp(argv[1], "unmute"))
		muted = 0;
	else {
		char *end;
		long v = strtol(argv[1], &end, 10);

		/* strict: atoi() would read "--help" or a typo as 0 and silence the volume */
		if (end == argv[1] || *end) {
			fprintf(stderr, "usage: luxvol [N | +N | -N | mute | unmute | --apply | --daemon |"
				" --chime-sync | --osd-test]   (N = 0..%d)\n", LUXVOL_MAX);
			return 2;
		}
		if (v > LUXVOL_MAX) v = LUXVOL_MAX;
		if (v < -LUXVOL_MAX) v = -LUXVOL_MAX;
		level = (argv[1][0] == '+' || argv[1][0] == '-') ? level + (int)v : (int)v;
		muted = 0;
	}
	if (level < 0) level = 0;
	if (level > LUXVOL_MAX) level = LUXVOL_MAX;
	if (luxvol_set(level, muted))
		fprintf(stderr, "luxvol: driver not ready?\n");
	chime_sync(level, muted);
	show(level, muted);
	return 0;
}
