// SPDX-License-Identifier: GPL-2.0-only
/* Shattered Pixel Dungeon's present on the second CPU (vfrt_spd.h): every pixel of the game's
 * 640x360 picture becomes 2x2 pixels of the 1280x720 page the panel shows, rows in the order the
 * panel scans them. Started by the game right after a refresh begins, it stays ahead of the
 * scan (the panel needs 15.7 ms for a refresh). Reads and writes through KSEG0; the whole D-cache
 * is written back and invalidated before (the source changes every frame: no stale lines) and
 * after (the page must be in memory before the job counts as done). */
#include "vfrt_rt.h"
#include "vfrt_spd.h"

#ifdef VFRT_TEST
extern uint8_t vfrt_spd_test_area[];
#define SPD_CACHED(phys) ((void *)(vfrt_spd_test_area + ((phys) - VFRT_SPD_FB)))
static void flush_cache(void) { }
#define CLAIM(p) ((void)(p))
#else
#define SPD_CACHED(phys) VFRT_KSEG0(phys)
static void flush_cache(void)
{
	/* Index_Writeback_Inv_D over the 16 KiB cache: 1024 operations */
	for (uint32_t a = 0x80000000u; a < 0x80004000u; a += VFRT_LINE)
		__asm__ volatile("cache 0x01, 0(%0)" : : "r"(a) : "memory");
	__asm__ volatile("sync" ::: "memory");
}
/* PrepareForStore: the line is allocated without being read from memory (the whole line is
 * written right after). A core without it treats the hint as a no-op. */
#define CLAIM(p) __asm__ volatile("pref 30, 0(%0)" : : "r"(p) : "memory")
#endif

uint32_t vfrt_spd_hello(const uint32_t *a)
{
	(void)a;
	return VFRT_SPD_ABI;
}

uint32_t vfrt_spd_present(const uint32_t *a)
{
	uint32_t w = a[2] & 0xffffu, h = a[2] >> 16, pitch = a[3], flags = a[4], y, x;
	int claim = (flags & VFRT_SPD_CLAIM) != 0;

	if (!vfrt_spd_valid(a[0], a[1], w, h, pitch, flags) || a[5])
		return UINT32_MAX;
	flush_cache();
	for (y = 0; y < h; y++) {
		uint32_t sy = (flags & VFRT_SPD_FLIP) ? h - 1 - y : y;
		const uint32_t *s = (const uint32_t *)SPD_CACHED(a[0] + sy * w * 2);
		uint32_t *d0 = (uint32_t *)SPD_CACHED(a[1] + 2 * y * pitch);
		uint32_t *d1 = (uint32_t *)SPD_CACHED(a[1] + (2 * y + 1) * pitch);

		/* 4 source pixels -> 16 bytes (one line of this core) of each destination row */
		for (x = 0; x < w / 2; x += 2, d0 += 4, d1 += 4) {
			uint32_t p = s[x], q = s[x + 1];
			uint32_t p0 = (p & 0xffffu) | p << 16, p1 = (p >> 16) | (p & 0xffff0000u);
			uint32_t q0 = (q & 0xffffu) | q << 16, q1 = (q >> 16) | (q & 0xffff0000u);

			if (claim) {
				CLAIM(d0);
				CLAIM(d1);
			}
			d0[0] = p0; d0[1] = p1; d0[2] = q0; d0[3] = q1;
			d1[0] = p0; d1[1] = p1; d1[2] = q0; d1[3] = q1;
		}
	}
	flush_cache();
	return w * h;
}
