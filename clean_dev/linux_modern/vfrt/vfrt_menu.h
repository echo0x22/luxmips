/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMenu's ember drift on the second CPU: what the menu (luxmips/src/luxmenu/soft.c) and the
 * kernel (kernels_menu.c, vfrt_menu_drift) share. The menu's soft picture is 640x360 YCbCr
 * 4:2:0; at rest it adds three slowly moving lights to it and writes the sum, tiled, into a
 * video plane page a few times a second. That page write is all of the menu's work at rest. */
#ifndef VFRT_MENU_H
#define VFRT_MENU_H
#include <stdint.h>
#define VFRT_MENU_DRIFT	0x202u
#define VFRT_MENU_HELLO	0x203u
#define VFRT_MENU_ABI	0x4d4e0001u		/* "MN", layout 1 */

#define VFRT_MENU_AREA	0x05380000u		/* the menu's part of the app area, 512 KiB */
#define VFRT_MENU_BASE	(VFRT_MENU_AREA + 0x1000u)	/* the picture without the lights: Y, Cb, Cr */
#define VFRT_MENU_LIGHT	(VFRT_MENU_AREA + 0x60000u)	/* struct vfrt_menu_light */
#define VFRT_MENU_FRAME	(640u * 360u * 3u / 2u)
/* the menu's video plane pages (luxmenu/disp.h: PLANE_PHYS + PLANE_Y(k)): tiled Y, then CbCr */
#define VFRT_MENU_PAGE0	0x04B01000u
#define VFRT_MENU_PAGESZ	(40u * 512u * 18u)
#define VFRT_MENU_PAGES	4u

/* soft.c's drift tables for one instant (drift_tables): per light its peak in 1/16 level and
 * the separable falloff along x and y (luma: per pixel and row; chroma: per sample and row) */
struct vfrt_menu_light {
	int32_t luma[3], cb[3], cr[3];
	uint8_t gx[3][640], gy[3][360], hx[3][320], hy[3][180];
};

/* a job may only name the menu's own buffers */
static inline int vfrt_menu_valid(uint32_t base, uint32_t light, uint32_t page)
{
	return base == VFRT_MENU_BASE && light == VFRT_MENU_LIGHT && page >= VFRT_MENU_PAGE0 &&
	       (page - VFRT_MENU_PAGE0) % VFRT_MENU_PAGESZ == 0 &&
	       (page - VFRT_MENU_PAGE0) / VFRT_MENU_PAGESZ < VFRT_MENU_PAGES;
}
#endif
