/* SPDX-License-Identifier: GPL-2.0-only */
/* kernels_spd.c (built as for the SCPU, -DVFRT_TEST) as a Linux program, run by test_spd.sh:
 * random 640x360 pictures doubled into a 1280x720 page with the game's layout (slot after the
 * page, bottom-up page), compared with the doubling written out per pixel; then jobs that must
 * be refused, each of which must leave the whole window untouched. Exit status 0 = all equal. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../vfrt_spd.h"

uint8_t vfrt_spd_test_area[VFRT_SPD_FB_SIZE] __attribute__((aligned(16)));
uint32_t vfrt_spd_hello(const uint32_t *a), vfrt_spd_present(const uint32_t *a);

#define W	640
#define H	360
#define PITCH	(2 * W * 2)
#define PAGE	VFRT_SPD_FB					/* 1280x720, bottom-up */
#define SLOT	(VFRT_SPD_FB + PITCH * 2 * H)			/* 640x360, top-down */

static uint8_t *P(uint32_t phys) { return vfrt_spd_test_area + (phys - VFRT_SPD_FB); }
static uint32_t rnd_s = 12345;
static uint32_t rnd(void) { rnd_s = rnd_s * 1664525u + 1013904223u; return rnd_s >> 8 ^ rnd_s << 9; }

static int run(uint32_t src, uint32_t dst, uint32_t w, uint32_t h, uint32_t pitch, uint32_t flags, uint32_t a5)
{
	uint32_t a[6] = { src, dst, w | h << 16, pitch, flags, a5 };

	return (int)vfrt_spd_present(a);
}

static int check_page(const char *what, int flip)
{
	const uint16_t *s = (const uint16_t *)P(SLOT);
	int x, y;

	for (y = 0; y < 2 * H; y++) {
		const uint16_t *d = (const uint16_t *)P(PAGE + (uint32_t)y * PITCH);
		int sy = flip ? H - 1 - y / 2 : y / 2;

		for (x = 0; x < 2 * W; x++)
			if (d[x] != s[sy * W + x / 2]) {
				printf("%s: page row %d column %d is %04x, want %04x\n", what, y, x, d[x], s[sy * W + x / 2]);
				return 1;
			}
	}
	return 0;
}

int main(void)
{
	static uint8_t before[VFRT_SPD_FB_SIZE];
	int bad = 0, i, round;
	uint32_t ret;

	if (vfrt_spd_hello(NULL) != VFRT_SPD_ABI) {
		printf("hello: wrong ABI\n");
		return 1;
	}
	for (round = 0; round < 4; round++) {
		uint16_t *s = (uint16_t *)P(SLOT);

		memset(vfrt_spd_test_area, 0x55, sizeof(vfrt_spd_test_area));
		for (i = 0; i < W * H; i++)
			s[i] = (uint16_t)rnd();
		ret = (uint32_t)run(SLOT, PAGE, W, H, PITCH, (round & 1 ? VFRT_SPD_FLIP : 0) | (round & 2 ? VFRT_SPD_CLAIM : 0), 0);
		if (ret != W * H) {
			printf("round %d: returned %u\n", round, ret);
			bad = 1;
		}
		bad |= check_page(round & 1 ? "flipped" : "upright", round & 1);
		for (i = PITCH * 2 * H + W * H * 2; i < (int)VFRT_SPD_FB_SIZE; i++)	/* nothing after the slot */
			if (vfrt_spd_test_area[i] != 0x55) {
				printf("round %d: byte %d after the slot written\n", round, i);
				bad = 1;
				break;
			}
	}
	/* refused jobs: nothing written anywhere */
	memcpy(before, vfrt_spd_test_area, sizeof(before));
	{
		static const struct { uint32_t src, dst, w, h, pitch, flags, a5; const char *why; } no[] = {
			{ SLOT, PAGE, W, H, PITCH, VFRT_SPD_FLIP, 1, "a[5] set" },
			{ SLOT, PAGE, W, H, PITCH, 4, 0, "unknown flag" },
			{ SLOT, PAGE, W - 4, H, PITCH, 0, 0, "width not a multiple of 8" },
			{ SLOT, PAGE, W, H, PITCH - 16, 0, 0, "pitch too small" },
			{ SLOT + 8, PAGE, W, H, PITCH, 0, 0, "source not on a line" },
			{ SLOT, PAGE + 4, W, H, PITCH, 0, 0, "destination not on a line" },
			{ 0x04600000u, PAGE, W, H, PITCH, 0, 0, "source below the window" },
			{ SLOT, VFRT_SPD_FB + VFRT_SPD_FB_SIZE - PITCH, W, H, PITCH, 0, 0, "destination past the window" },
			{ VFRT_SPD_FB + VFRT_SPD_FB_SIZE - 16, PAGE, W, H, PITCH, 0, 0, "source past the window" },
			{ PAGE + PITCH * 100, PAGE, W, H, PITCH, 0, 0, "source inside the destination" },
			{ SLOT, PAGE, 1288, H, 1288 * 4, 0, 0, "too wide" },
			{ SLOT, PAGE, W, 0, PITCH, 0, 0, "no rows" },
		};
		for (i = 0; i < (int)(sizeof(no) / sizeof(no[0])); i++) {
			ret = (uint32_t)run(no[i].src, no[i].dst, no[i].w, no[i].h, no[i].pitch, no[i].flags, no[i].a5);
			if (ret != UINT32_MAX) {
				printf("refusal \"%s\": returned %u\n", no[i].why, ret);
				bad = 1;
			}
		}
		if (memcmp(before, vfrt_spd_test_area, sizeof(before))) {
			printf("a refused job wrote memory\n");
			bad = 1;
		}
	}
	printf(bad ? "spd kernels: FAILED\n" : "spd kernels: 4 pictures doubled exactly (upright, flipped, with and without line claims), 12 jobs refused without writing\n");
	return bad;
}
