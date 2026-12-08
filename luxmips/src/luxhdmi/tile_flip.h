/* SPDX-License-Identifier: GPL-2.0-only */
/* The fixed 720p HDMI capture pool layout, and the CPU version of the vertical mirror of one
 * tiled capture plane for the upside-down panel (luxhdmi watch without --source-vflip). The
 * second CPU does the same through VFRT when its firmware has the opcode. */
#ifndef LUX_HDMI_TILE_FLIP_H
#define LUX_HDMI_TILE_FLIP_H
#include <stdint.h>

#define HDMI_W 1280u
#define HDMI_H 720u
#define HDMI_PLANE_BYTES (HDMI_W * HDMI_H)
#define HDMI_FRAME_BYTES (2u * HDMI_PLANE_BYTES)
#define HDMI_POOL 0x05800000u
#define HDMI_OUTPUT0 (HDMI_POOL + 2u * HDMI_FRAME_BYTES)
#define HDMI_OUTPUT1 (HDMI_OUTPUT0 + HDMI_FRAME_BYTES)

/* VIN tile mode 0: 32 contiguous bytes per tile row, 16 rows per tile.
 * Both the luma and the interleaved 4:2:2 chroma plane have 720 rows.
 * All callers supply separate, word-aligned surfaces of the fixed size. */
static inline void hdmi_flip_plane(uint32_t *restrict dst, const uint32_t *restrict src)
{
	const unsigned tile_words = 512u / sizeof(uint32_t);
	const unsigned row_words = 32u / sizeof(uint32_t);
	const unsigned band_words = (HDMI_W / 32u) * tile_words;

	for (unsigned band = 0; band < HDMI_H / 16u; band++) {
		uint32_t *out = dst + (HDMI_H / 16u - 1u - band) * band_words;
		for (unsigned tile = 0; tile < HDMI_W / 32u; tile++, out += tile_words) {
			for (unsigned row = 0; row < 16; row++, src += row_words) {
				uint32_t *d = out + (15u - row) * row_words;
				for (unsigned i = 0; i < row_words; i++) d[i] = src[i];
			}
		}
	}
}
#endif
