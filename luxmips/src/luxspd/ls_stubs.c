/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxspd: corrections around third-party C we link but do not edit.
 *
 * gdx2d (images): SPD's big pictures (title background layers, hero and region splashes; up to
 * 2048x1024, 8 MiB as RGBA) are drawn at 0.4x or less, and the picture is 320x180. The asset
 * build (tools/mkassets.sh) stores them at half size with the trailer "LXSPDSC2" after the
 * image data (PNG and JPEG decoders stop before it). Here the trailer is cut off, the image
 * decoded at its stored size and the factor kept with the pixels: Java sees the original size
 * (SPD cuts frames out of them in original pixels), the renderer samples the small copy.
 * (gdx2d.c is built with -Dgdx2d_load=gdx2d_load_gdx.)
 *
 * FreeType: gdx-teavm's binding (teavm_freetype.c) hands FreeType the address of the font file
 * in a Java byte array. FreeType keeps reading that memory for as long as the face lives, but
 * TeaVM's garbage collector moves arrays: after the first compaction glyphs came back missing
 * (FT_Get_Char_Index found nothing in what was now other data). The build renames their
 * function (-Dc_Library_newMemoryFace=...) and this one gives FreeType a copy in C memory that
 * stays put (one per face; SPD opens its pixel font a handful of times). */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "gdx2d.h"
#include "ls_pix.h"

int64_t c_Library_newMemoryFace_teavm(int64_t library, void *data, int32_t dataSize, int32_t faceIndex);

int64_t c_Library_newMemoryFace(int64_t library, void *data, int32_t dataSize, int32_t faceIndex)
{
	void *copy = dataSize > 0 ? malloc((size_t)dataSize) : NULL;
	int64_t face;

	if (!copy)
		return 0;
	memcpy(copy, data, (size_t)dataSize);
	face = c_Library_newMemoryFace_teavm(library, copy, dataSize, faceIndex);
	if (!face)
		free(copy);
	return face;
}

gdx2d_pixmap *gdx2d_load_gdx(const unsigned char *buffer, uint32_t len);

gdx2d_pixmap *gdx2d_load(const unsigned char *buffer, uint32_t len)
{
	gdx2d_pixmap *p;
	int scale = 1;

	if (len > 8 && !memcmp(buffer + len - 8, "LXSPDSC", 7) && buffer[len - 1] >= '2' && buffer[len - 1] <= '8') {
		scale = buffer[len - 1] - '0';
		len -= 8;
	}
	p = gdx2d_load_gdx(buffer, len);
	if (p && scale > 1)
		ls_pix_set_scale((void *)p->pixels, scale);
	return p;
}
