// SPDX-License-Identifier: GPL-2.0-only
/* Mirror the rows of the two tile-mode-0 Y/CbCr 4:2:2 planes. Both DMA engines see
 * physical memory, while the 24KE copies through its faster cached DDR alias. */
#include "vfrt_rt.h"
#include "vfrt_hdmi.h"

#ifdef VFRT_TEST
extern uint8_t vfrt_hdmi_test_area[];
#define HDMI_CACHED(phys) (vfrt_hdmi_test_area + ((phys) - VFRT_HDMI_SRC0))
static void flush_cache(void) { }
#else
#define HDMI_CACHED(phys) VFRT_KSEG0(phys)
static void flush_cache(void)
{
	/* Same Index_Writeback_Inv_D operation used by the resident Cube renderer.
	 * 1024 cache lines vs 115200 hit operations per 720p frame. */
	for (uint32_t a = 0x80000000u; a < 0x80004000u; a += VFRT_LINE)
		__asm__ volatile("cache 0x01, 0(%0)" : : "r"(a) : "memory");
	__asm__ volatile("sync" ::: "memory");
}
#endif

uint32_t vfrt_hdmi_hello(const uint32_t *args)
{
	(void)args;
	return VFRT_HDMI_ABI;
}

uint32_t vfrt_hdmi_flip(const uint32_t *a)
{
	if (!vfrt_hdmi_valid(a[0], a[1], a[2], a[3]) || a[4] || a[5]) return UINT32_MAX;
	const uint32_t *src = (const uint32_t *)HDMI_CACHED(a[0]);
	uint32_t *dst = (uint32_t *)HDMI_CACHED(a[1]);
	const unsigned tile_columns = 1280 / 32, tile_rows = 720 / 16;
	flush_cache();
	for (unsigned plane = 0; plane < 2; plane++) {
		for (unsigned ty = 0; ty < tile_rows; ty++) {
			const uint32_t *tile = src + (tile_rows - 1 - ty) * tile_columns * 128;
			for (unsigned tx = 0; tx < tile_columns; tx++, tile += 128) {
				for (unsigned row = 0; row < 16; row++, dst += 8) {
					const uint32_t *s = tile + (15 - row) * 8;
					dst[0] = s[0]; dst[1] = s[1]; dst[2] = s[2]; dst[3] = s[3];
					dst[4] = s[4]; dst[5] = s[5]; dst[6] = s[6]; dst[7] = s[7];
				}
			}
		}
		src += VFRT_HDMI_PLANE / sizeof(*src);
	}
	flush_cache();
	return VFRT_HDMI_FRAME;
}
