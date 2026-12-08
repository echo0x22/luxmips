/* SPDX-License-Identifier: GPL-2.0-only */
/* The music player's picture (viz.c). */
#ifndef LUX_VIZ_H
#define LUX_VIZ_H
#include <stdint.h>

#define VIZ_BANDS 64	/* columns on each side of the centre, bass first */
#define VIZ_PALETTES 4

struct viz_in {
	uint8_t band[VIZ_BANDS];	/* 0..255, already smoothed */
	uint8_t peak[VIZ_BANDS];	/* 0..255 falling peak marks */
	uint8_t kick, snare;		/* 0..255 pulses */
	uint8_t level;			/* 0..255 overall loudness */
	uint8_t palette;		/* 0..VIZ_PALETTES-1 */
};

void viz_reset(void);
/* One frame at time ms into the next free page of the video plane; 0 = no page was free. */
int viz_frame(const struct viz_in *in, uint32_t ms);
/* The same frame as planes (y: 640x360, u, v: 320x180), for tests and the preview. */
void viz_render(const struct viz_in *in, uint32_t ms,
		void (*row_y)(void *ctx, int y, const uint8_t *px),
		void (*row_c)(void *ctx, int yc, const uint8_t *u, const uint8_t *v), void *ctx);
#endif
