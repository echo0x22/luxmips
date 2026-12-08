/* SPDX-License-Identifier: GPL-2.0-only */
/* HC16xx display engine video plane ("main picture") from user space.
 *
 * The plane takes 4:2:0 YCbCr in two tiled planes (Y, interleaved CbCr), scales it in
 * hardware to the panel and converts the colours itself, so a decoded JPEG/H.264 frame
 * needs no per-pixel colour conversion on the CPU. Register meaning and the tile layout
 * come from docs/linux/reverse/DE_VIDEO_PLANE.md; both were confirmed on the device
 * (frames dumped from the vendor decoder decode with this layout, and a frame written
 * this way appears in the engine's output capture buffer).
 *
 * Tile mode 1: 16x32 pixel tiles of 512 bytes in raster order, rows 1 and 2 of every
 * four swapped:  off(x, y) = (wmb * (y >> 5) + (x >> 4)) * 512 + swz(y & 31) * 16 + (x & 15)
 */
#ifndef LUX_VPLANE_H
#define LUX_VPLANE_H
#include <stdint.h>
#include <string.h>

#define VP_DE_PHYS	0x18808000u
static volatile uint32_t *vp_de;
#define VP_RD(off)	(vp_de[(off) / 4])
#define VP_WR(off, v)	(vp_de[(off) / 4] = (v))

static inline unsigned vp_swz(unsigned dy) { return (dy & ~3u) | ((dy & 1) << 1) | ((dy & 2) >> 1); }
static inline unsigned vp_wmb(unsigned w) { return (w + 15) >> 4; }
/* bytes of a tiled plane with `rows` picture rows */
static inline size_t vp_plane_size(unsigned w, unsigned rows) { return (size_t)vp_wmb(w) * 512 * ((rows + 31) >> 5); }

/* Writing a cache line that is not in the cache makes the CPU read it from DRAM first
 * (~100 MB/s on this board: 14 ms for one 720p frame). "pref 30" (PrepareForStore)
 * claims the line without that read. It zero-fills, so it may only be used on a line
 * that will be written completely: a 32-byte line holds two 16-byte tile rows of one
 * macroblock, picture rows y and y^2. `fresh` must be set for the first of the two to
 * be written (rows are filled bottom-up here, so that is the one with bit 1 set). */
#if defined(__mips__)
#define VP_FRESH(p) __asm__ __volatile__("pref 30, 0(%0)" : : "r"((void *)((uintptr_t)(p) & ~(uintptr_t)31)))
#else
#define VP_FRESH(p) ((void)(p))
#endif

/* One luma row (src holds wmb*16 valid bytes) to picture row y of a tiled plane. */
static inline void vp_put_y_row(uint8_t *plane, unsigned wmb, unsigned y, const uint8_t *src, int fresh)
{
	uint32_t *d = (uint32_t *)(plane + (size_t)wmb * (y >> 5) * 512 + vp_swz(y & 31) * 16);
	const uint32_t *s = (const uint32_t *)src;
	unsigned mb;

	for (mb = 0; mb < wmb; mb++, d += 128, s += 4) {
		if (fresh)
			VP_FRESH(d);
		d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = s[3];
	}
}

/* One chroma row pair (u, v hold wmb*8 valid bytes each) to row y of the CbCr plane. */
static inline void vp_put_c_row(uint8_t *plane, unsigned wmb, unsigned y, const uint8_t *u, const uint8_t *v,
				int fresh)
{
	uint32_t *d = (uint32_t *)(plane + (size_t)wmb * (y >> 5) * 512 + vp_swz(y & 31) * 16);
	const uint32_t *a = (const uint32_t *)u, *b = (const uint32_t *)v;
	unsigned mb, k;

	for (mb = 0; mb < wmb; mb++, d += 128, a += 2, b += 2) {
		if (fresh)
			VP_FRESH(d);
		for (k = 0; k < 2; k++) {
			uint32_t p = a[k], q = b[k];

			d[2 * k] = (p & 0xff) | ((q & 0xff) << 8) | ((p & 0xff00) << 8) | ((q & 0xff00) << 16);
			d[2 * k + 1] = ((p >> 16) & 0xff) | ((q >> 8) & 0xff00) | ((p >> 8) & 0xff0000) | (q & 0xff000000);
		}
	}
}

/* Four picture rows at once, whole cache lines at a time. The row-wise writers above
 * are slow for wide pictures: tiles are 512 bytes apart, so one picture row touches
 * wmb lines that fall into only 16 cache sets; above 64 macroblocks (4-way cache) the
 * half-written lines are evicted before their second half arrives two rows later and
 * every one of them is read back from DRAM (measured: 720p 32.7 ms per frame against
 * 16.7 ms for 1024x576). Here both halves of a line are stored together.
 * g = picture row of the group base (multiple of 4); r[j] = source row for g + j. */
static inline void vp_put_y4(uint8_t *plane, unsigned wmb, unsigned g, const uint8_t *const r[4])
{
	uint32_t *d = (uint32_t *)(plane + (size_t)wmb * (g >> 5) * 512 + (g & 31) * 16);
	const uint32_t *a = (const uint32_t *)r[0], *b = (const uint32_t *)r[1];
	const uint32_t *c = (const uint32_t *)r[2], *e = (const uint32_t *)r[3];
	unsigned mb;

	for (mb = 0; mb < wmb; mb++, d += 128, a += 4, b += 4, c += 4, e += 4) {
		VP_FRESH(d);			/* tile rows 0,1 = picture rows g, g+2 */
		d[0] = a[0]; d[1] = a[1]; d[2] = a[2]; d[3] = a[3];
		d[4] = c[0]; d[5] = c[1]; d[6] = c[2]; d[7] = c[3];
		VP_FRESH(d + 8);		/* tile rows 2,3 = picture rows g+1, g+3 */
		d[8] = b[0]; d[9] = b[1]; d[10] = b[2]; d[11] = b[3];
		d[12] = e[0]; d[13] = e[1]; d[14] = e[2]; d[15] = e[3];
	}
}

static inline void vp_il16(uint32_t *d, const uint32_t *a, const uint32_t *b)
{
	unsigned k;

	for (k = 0; k < 2; k++) {
		uint32_t p = a[k], q = b[k];

		d[2 * k] = (p & 0xff) | ((q & 0xff) << 8) | ((p & 0xff00) << 8) | ((q & 0xff00) << 16);
		d[2 * k + 1] = ((p >> 16) & 0xff) | ((q >> 8) & 0xff00) | ((p >> 8) & 0xff0000) | (q & 0xff000000);
	}
}

/* The same for four chroma rows: u[j], v[j] = source rows for CbCr-plane row g + j. */
static inline void vp_put_c4(uint8_t *plane, unsigned wmb, unsigned g, const uint8_t *const u[4],
			     const uint8_t *const v[4])
{
	uint32_t *d = (uint32_t *)(plane + (size_t)wmb * (g >> 5) * 512 + (g & 31) * 16);
	unsigned mb;

	for (mb = 0; mb < wmb; mb++, d += 128) {
		VP_FRESH(d);
		vp_il16(d, (const uint32_t *)(u[0] + mb * 8), (const uint32_t *)(v[0] + mb * 8));
		vp_il16(d + 4, (const uint32_t *)(u[2] + mb * 8), (const uint32_t *)(v[2] + mb * 8));
		VP_FRESH(d + 8);
		vp_il16(d + 8, (const uint32_t *)(u[1] + mb * 8), (const uint32_t *)(v[1] + mb * 8));
		vp_il16(d + 12, (const uint32_t *)(u[3] + mb * 8), (const uint32_t *)(v[3] + mb * 8));
	}
}

/* 16.16 -> [4:0] int, [18:8] low 11 fraction bits, [28:24] phase */
static inline uint32_t vp_pack_h(uint32_t v) { return ((v >> 16) & 0x1f) | ((v << 8) & 0x7ff00) | ((v << 13) & 0x1f000000); }
/* 20.12 signed -> [5:0] int, [14:8] low 7 fraction bits, [28:24] phase */
static inline uint32_t vp_pack_v(int32_t v) { return (((uint32_t)v >> 12) & 0x3f) | (((uint32_t)v << 8) & 0x7f00) | (((uint32_t)v << 17) & 0x1f000000); }

/* Program the plane for an sw x sh tile-mode-1 source shown in the window dx,dy,dw,dh and
 * switch it on; the engine latches the new state at the next vsync. */
static void vp_show(uint32_t y_phys, uint32_t c_phys, uint32_t coef_phys, unsigned sw, unsigned sh,
		    unsigned dx, unsigned dy, unsigned dw, unsigned dh)
{
	uint32_t ctrl, yh = ((uint64_t)sw << 16) / dw, yv = ((uint64_t)sh << 12) / dh;

	ctrl = VP_RD(0x190);
	VP_WR(0x190, ctrl | 1);				/* hold shadow -> active update */
	VP_WR(0x160, 0);
	VP_WR(0x164, y_phys); VP_WR(0x168, y_phys);
	VP_WR(0x16c, c_phys); VP_WR(0x170, c_phys);
	VP_WR(0x178, (VP_RD(0x178) & 0xfe00ffff) | (vp_wmb(sw) << 16));	/* stride in tiles */
	VP_WR(0x1e0, 0);
	VP_WR(0x194, VP_RD(0x194) & ~1u);
	VP_WR(0x110, vp_pack_h(yh));
	VP_WR(0x114, vp_pack_v((int32_t)yv));
	VP_WR(0x118, vp_pack_h((((uint64_t)(sw / 2)) << 16) / dw));
	VP_WR(0x11c, vp_pack_v((int32_t)(yv / 2)));
	VP_WR(0x100, 0); VP_WR(0x108, 0);
	VP_WR(0x104, 0); VP_WR(0x1c8, 0);
	VP_WR(0x10c, vp_pack_v(-1024)); VP_WR(0x1cc, 0);
	VP_WR(0x134, (dx + dw - 1) << 16); VP_WR(0x138, (dx + dw - 1) << 16);
	VP_WR(0x13c, 0); VP_WR(0x140, 0); VP_WR(0x144, 1); VP_WR(0x148, 1);
	VP_WR(0x174, 0);
	VP_WR(0x17c, (sh << 16) | sw);
	VP_WR(0x178, (VP_RD(0x178) & ~0x1ffu) | vp_wmb(sw));
	VP_WR(0x180, (dx << 16) | (dx + dw - 1));
	VP_WR(0x184, (dy << 16) | (dy + dh - 1));
	VP_WR(0x1bc, VP_RD(0x1bc) & ~1u);
	VP_WR(0x1e4, coef_phys);
	ctrl &= ~((7u << 1) | (1u << 4) | (3u << 6) | (3u << 9) | (1u << 15) | (1u << 16) | (3u << 17) |
		  (1u << 24) | (1u << 26) | (1u << 28));
	ctrl |= (1u << 1) | (1u << 14) | (1u << 17) | (1u << 21) | (1u << 29);
	VP_WR(0x190, ctrl | 1);
	VP_WR(0x190, ctrl & ~1u);
}

/* Point the plane at another frame; atomic for the hardware (taken at the next vsync). */
static inline void vp_flip(uint32_t y_phys, uint32_t c_phys)
{
	uint32_t ctrl = VP_RD(0x190);

	VP_WR(0x190, ctrl | 1);
	VP_WR(0x164, y_phys); VP_WR(0x168, y_phys);
	VP_WR(0x16c, c_phys); VP_WR(0x170, c_phys);
	VP_WR(0x190, ctrl & ~1u);
}
/* Address the engine is fetching from right now (active copy of 0x164). */
static inline uint32_t vp_active_y(void) { return VP_RD(0x964); }

static inline void vp_off(void)
{
	uint32_t ctrl = VP_RD(0x190);

	VP_WR(0x190, ctrl | 1);
	VP_WR(0x190, (ctrl & ~(1u << 21)) | 1);
	VP_WR(0x190, ctrl & ~((1u << 21) | 1u));
}

/* Graphics layer of the same engine (hcfb's registers): on/off under its mask bit. */
static inline void vp_graphics(int on)
{
	VP_WR(0x350, VP_RD(0x350) | 1);
	VP_WR(0x300, on ? (VP_RD(0x300) | 1) : (VP_RD(0x300) & ~1u));
	VP_WR(0x350, VP_RD(0x350) & ~1u);
}
#endif
