/* SPDX-License-Identifier: GPL-2.0-only */
/* Shattered Pixel Dungeon (luxmips/src/luxspd) on the second CPU: what the game (ls_display.c)
 * and the kernel (kernels_spd.c) share. The game draws a 640x360 RGB565 picture (top-down) into
 * a slot in the framebuffer's memory; the kernel doubles every pixel into the 1280x720 page the
 * panel shows (bottom-up: the panel is mounted upside down), so the panel gets sharp pixels
 * instead of the graphics layer's smoothing scaler, and the main CPU does not copy the frame.
 * Both CPUs map the framebuffer memory cached; the game writes its slot back before the job. */
#ifndef VFRT_SPD_H
#define VFRT_SPD_H
#include <stdint.h>
#define VFRT_SPD_HELLO		0x500u
#define VFRT_SPD_PRESENT	0x501u
#define VFRT_SPD_ABI		0x53500001u		/* "SP", layout 1 */

/* the framebuffer's memory (hc16xx-fb: 4 MiB at a fixed address, see the luxcube notes): the
 * only memory a job may read or write */
#define VFRT_SPD_FB		0x04700000u
#define VFRT_SPD_FB_SIZE	0x00400000u

/* job VFRT_SPD_PRESENT: a[0] source (w x h RGB565, w * 2 bytes per row), a[1] destination (2w x 2h
 * RGB565, a[3] bytes per row), a[2] = w | h << 16, a[4] flags. Returns w * h, or 0xffffffff when
 * refused (nothing written). */
#define VFRT_SPD_FLIP		1u	/* source row 0 goes to the last destination rows */
#define VFRT_SPD_CLAIM		2u	/* claim destination lines without reading them (pref 30) */

static inline int vfrt_spd_valid(uint32_t src, uint32_t dst, uint32_t w, uint32_t h, uint32_t pitch, uint32_t flags)
{
	uint64_t s_end = (uint64_t)src + (uint64_t)w * h * 2, d_end = (uint64_t)dst + (uint64_t)pitch * h * 2;

	return w >= 8 && h >= 1 && w <= 1280 && h <= 720 && !(w & 7) && !(src & 15) && !(dst & 15) && !(pitch & 15) &&
	       pitch >= w * 4 && src >= VFRT_SPD_FB && dst >= VFRT_SPD_FB &&
	       s_end <= VFRT_SPD_FB + VFRT_SPD_FB_SIZE && d_end <= VFRT_SPD_FB + VFRT_SPD_FB_SIZE &&
	       (s_end <= dst || d_end <= src) && !(flags & ~(VFRT_SPD_FLIP | VFRT_SPD_CLAIM));
}
#endif
