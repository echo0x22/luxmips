// SPDX-License-Identifier: GPL-2.0-only
/* The default vfrt image's kernel table (/usr/lib/vfrt/vfrt.bin), merged from several kernel files:
 *
 *   0x000-0x0FF  demo kernels (kernels_demo.c, included here)
 *   0x100-0x1FF  audio decoders (kernels_audio.c, vfrt_audio.h)
 *   0x200-0x2FF  LuxMenu background effects (kernels_menu.c)
 *   0x300-0x303  ClassiCube split renderer and ABI probe (lc_scpu_kern.c)
 *   0x400-0x401  HDMI tiled 4:2:2 frame flip
 *   0x500-0x501  Shattered Pixel Dungeon: present, 640x360 doubled into the 1280x720 page (kernels_spd.c)
 *
 * Build: make all r1-check.
 * Each kernel file exports plain functions; they are declared weak here, so a file left out of the
 * build leaves NULL slots, which the firmware answers with 0xffffffff (main.c). ClassiCube selects the resident service by its ABI probe.
 * Memory: audio uses 0x05300000-0x0537FFFF, the menu 0x05380000-0x053FFFFF. */
#define VFRT_DEMO_NO_TABLE
#include "kernels_demo.c"
#include "vfrt_hdmi.h"
#include "vfrt_spd.h"

#define WEAK(name) uint32_t name(const uint32_t *a) __attribute__((weak));
WEAK(vfrt_audio_hello)
WEAK(vfrt_audio_open)
WEAK(vfrt_audio_decode)
WEAK(vfrt_audio_close)
WEAK(vfrt_audio_info)
WEAK(vfrt_menu_blend)
WEAK(vfrt_menu_wipe)
WEAK(vfrt_menu_drift)
WEAK(vfrt_menu_hello)
WEAK(vfrt_cube_begin)
WEAK(vfrt_cube_draw)
WEAK(vfrt_cube_end)
WEAK(vfrt_cube_hello)
WEAK(vfrt_hdmi_hello)
WEAK(vfrt_hdmi_flip)
WEAK(vfrt_spd_hello)
WEAK(vfrt_spd_present)

const vfrt_kernel_t vfrt_kernels[VFRT_SPD_PRESENT + 1] = {
	[0x000] = k_echo, [0x001] = k_fill, [0x002] = k_sum, [0x003] = k_spin,
	[0x100] = vfrt_audio_hello,
	[0x101] = vfrt_audio_open,
	[0x102] = vfrt_audio_decode,
	[0x103] = vfrt_audio_close,
	[0x104] = vfrt_audio_info,
	[0x200] = vfrt_menu_blend,
	[0x201] = vfrt_menu_wipe,
	[0x202] = vfrt_menu_drift,
	[0x203] = vfrt_menu_hello,
	[VFRT_CUBE_BASE] = vfrt_cube_begin,
	[VFRT_CUBE_BASE + 1] = vfrt_cube_draw,
	[VFRT_CUBE_BASE + 2] = vfrt_cube_end,
	[VFRT_CUBE_HELLO] = vfrt_cube_hello,
	[VFRT_HDMI_HELLO] = vfrt_hdmi_hello,
	[VFRT_HDMI_FLIP] = vfrt_hdmi_flip,
	[VFRT_SPD_HELLO] = vfrt_spd_hello,
	[VFRT_SPD_PRESENT] = vfrt_spd_present,
};
const uint32_t vfrt_nkernels = sizeof(vfrt_kernels) / sizeof(vfrt_kernels[0]);
