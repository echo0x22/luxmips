// SPDX-License-Identifier: GPL-2.0-only
/* Exercise the actual firmware entry points against an independent per-byte tiled address oracle. */
#include "../vfrt_hdmi.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

_Alignas(16) uint8_t vfrt_hdmi_test_area[4 * VFRT_HDMI_FRAME];
uint32_t vfrt_hdmi_hello(const uint32_t *);
uint32_t vfrt_hdmi_flip(const uint32_t *);

static unsigned position(unsigned x, unsigned y)
{
	return (y / 16 * 40 + x / 32) * 512 + y % 16 * 32 + x % 32;
}

int main(void)
{
	uint32_t a[6] = {VFRT_HDMI_SRC0, VFRT_HDMI_DST0, 1280, 720};
	uint32_t seed = 42;
	assert(vfrt_hdmi_hello(a) == VFRT_HDMI_ABI);
	for (unsigned i = 0; i < 2 * VFRT_HDMI_FRAME; i++) {
		seed = 1664525 * seed + 1013904223;
		vfrt_hdmi_test_area[i] = seed >> 24;
	}
	memset(vfrt_hdmi_test_area + 2 * VFRT_HDMI_FRAME, 0xa5, 2 * VFRT_HDMI_FRAME);
	const uint32_t bad[][6] = {
		{VFRT_HDMI_SRC0, VFRT_HDMI_SRC1, 1280, 720}, {VFRT_HDMI_SRC0, VFRT_HDMI_DST1+4, 1280, 720},
		{0x80000000, VFRT_HDMI_DST1, 1280, 720}, {VFRT_HDMI_SRC0, VFRT_HDMI_DST0, 1280, 721},
		{VFRT_HDMI_SRC0, VFRT_HDMI_DST0, UINT32_MAX, 720}, {VFRT_HDMI_SRC0, VFRT_HDMI_DST0, 1280, 720, 1, 0},
	};
	for (unsigned i = 0; i < sizeof(bad)/sizeof(bad[0]); i++) assert(vfrt_hdmi_flip(bad[i]) == UINT32_MAX);
	for (unsigned i = 2 * VFRT_HDMI_FRAME; i < sizeof(vfrt_hdmi_test_area); i++) assert(vfrt_hdmi_test_area[i] == 0xa5);
	for (unsigned src = 0; src < 2; src++) {
		for (unsigned dst = 0; dst < 2; dst++) {
			a[0] = VFRT_HDMI_SRC0 + src * VFRT_HDMI_FRAME;
			a[1] = VFRT_HDMI_DST0 + dst * VFRT_HDMI_FRAME;
			assert(vfrt_hdmi_flip(a) == VFRT_HDMI_FRAME);
			for (unsigned p = 0; p < 2; p++) {
				const uint8_t *s = vfrt_hdmi_test_area + src * VFRT_HDMI_FRAME + p * VFRT_HDMI_PLANE;
				const uint8_t *d = vfrt_hdmi_test_area + (2 + dst) * VFRT_HDMI_FRAME + p * VFRT_HDMI_PLANE;
				for (unsigned y = 0; y < 720; y++)
					for (unsigned x = 0; x < 1280; x++) assert(d[position(x, y)] == s[position(x, 719-y)]);
			}
		}
	}
	puts("PASS tile0-422 vertical flip, 7372800 bytes across four source/destination combinations; invalid jobs leave both destinations unchanged");
}
