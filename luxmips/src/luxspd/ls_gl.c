/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxspd software renderer: the part of OpenGL ES 2.0 that SPD's Noosa engine uses, on the
 * CPU, without floating point per vertex or pixel (the 74Kc has no FPU).
 *
 * Everything SPD draws is a textured quad: gl_FragColor = texture2D(uTex, vUV) * uColorM +
 * uColorA, positions through uCamera * uModel (orthographic, 2D), blending SRC_ALPHA with
 * ONE_MINUS_SRC_ALPHA ("normal") or ONE ("light"), scissor for partial cameras. Index buffers
 * are always quads (0,1,2,0,2,3 + 4k; libGDX's SpriteBatch: 0,1,2,2,3,0). So:
 *  - vertex buffers (tilemaps: thousands of quads, rarely changed) are converted to 16.16
 *    fixed point once when uploaded (IEEE bits -> shifts); client-side arrays per draw;
 *  - per draw call the camera*model*viewport transform is folded into one 2D affine map
 *    (a handful of soft-float operations), then converted to fixed point;
 *  - per quad: two corners transformed first and the quad rejected when off screen (most of a
 *    tilemap), else all four, the screen->texel map set up (axis-aligned quads: two divisions),
 *    and the quad scan-converted as a convex polygon (pixel centres), texels fetched nearest;
 *  - per pixel, specialised loops: plain texture with normal blending (most), colour
 *    transform, light blending, opaque.
 * The target is the RGB565 back buffer of ls_display.c; blending is done in 5/6/5 bits.
 *
 * Textures are RGBA8888 (as gdx2d stores them). A texture made from a pixmap shares its pixels
 * (refcounted blocks: gdx2d's allocations go through ls_pix_malloc/ls_pix_free), so SPD's
 * habit of keeping every texture's Pixmap does not cost the memory twice. */
#include "luxspd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- GL constants (GLES2) ---- */
#define GL_TRIANGLES		0x0004
#define GL_TRIANGLE_STRIP	0x0005
#define GL_TRIANGLE_FAN		0x0006
#define GL_ZERO			0
#define GL_ONE			1
#define GL_SRC_ALPHA		0x0302
#define GL_ONE_MINUS_SRC_ALPHA	0x0303
#define GL_BLEND		0x0BE2
#define GL_SCISSOR_TEST		0x0C11
#define GL_UNPACK_ALIGNMENT	0x0CF5
#define GL_UNSIGNED_BYTE	0x1401
#define GL_UNSIGNED_SHORT	0x1403
#define GL_FLOAT		0x1406
#define GL_ALPHA		0x1906
#define GL_RGB			0x1907
#define GL_RGBA			0x1908
#define GL_LUMINANCE		0x1909
#define GL_LUMINANCE_ALPHA	0x190A
#define GL_UNSIGNED_SHORT_4_4_4_4 0x8033
#define GL_UNSIGNED_SHORT_5_5_5_1 0x8034
#define GL_UNSIGNED_SHORT_5_6_5	0x8363
#define GL_NEAREST		0x2600
#define GL_LINEAR		0x2601
#define GL_TEXTURE_MAG_FILTER	0x2800
#define GL_TEXTURE_MIN_FILTER	0x2801
#define GL_TEXTURE_WRAP_S	0x2802
#define GL_TEXTURE_WRAP_T	0x2803
#define GL_REPEAT		0x2901
#define GL_ARRAY_BUFFER		0x8892
#define GL_ELEMENT_ARRAY_BUFFER	0x8893
#define GL_COLOR_BUFFER_BIT	0x4000

/* program kinds (LuxGL20.java) and uniform slots */
enum { PROG_TEXTURE, PROG_NOOSA, PROG_NOOSA_PLAIN, PROG_BATCH };
enum { U_CAMERA, U_MODEL, U_TEX, U_COLORM, U_COLORA };

/*########################################################################################################################*
*---------------------------------------------Pixel blocks shared with gdx2d---------------------------------------------*
*#########################################################################################################################*/
#define PIX_MAGIC 0x7870736Cu		/* "lspx" */
/* 24 bytes: keeps malloc's 8-byte alignment. scale: the picture was stored that many times
 * smaller than the game believes (ls_stubs.c, gdx2d_load); its texture is made at the real size */
struct pixhdr { uint32_t magic, check, refs, size, scale, pad; };
static long pix_bytes;

void *ls_pix_malloc(size_t n)
{
	struct pixhdr *h = malloc(sizeof(*h) + n);

	if (!h)
		return NULL;
	h->magic = PIX_MAGIC;
	h->check = ~PIX_MAGIC;
	h->refs = 1;
	h->size = (uint32_t)n;
	h->scale = 1;
	pix_bytes += (long)n;
	return h + 1;
}

void *ls_pix_calloc(size_t n, size_t m)
{
	void *p = ls_pix_malloc(n * m);

	if (p)
		memset(p, 0, n * m);
	return p;
}

void ls_pix_free(void *p)
{
	struct pixhdr *h;

	if (!p)
		return;
	h = (struct pixhdr *)p - 1;
	if (h->magic != PIX_MAGIC || h->check != ~PIX_MAGIC) {	/* not ours: a plain block */
		free(p);
		return;
	}
	if (--h->refs)
		return;
	h->magic = 0;
	pix_bytes -= (long)h->size;
	free(h);
}

void *ls_pix_realloc(void *p, size_t n)
{
	struct pixhdr *h;
	void *q;

	if (!p)
		return ls_pix_malloc(n);
	h = (struct pixhdr *)p - 1;
	q = ls_pix_malloc(n);
	if (q) {
		memcpy(q, p, h->size < n ? h->size : n);
		ls_pix_free(p);
	}
	return q;
}

/* the header of a block made by ls_pix_malloc, or NULL (no pointer, or not one of ours) */
static struct pixhdr *pix_hdr(const void *p)
{
	struct pixhdr *h;

	if (!p || ((uintptr_t)p & 7))
		return NULL;
	h = (struct pixhdr *)p - 1;
	return h->magic == PIX_MAGIC && h->check == ~PIX_MAGIC ? h : NULL;
}

/* a block of exactly `size` bytes starting at p, made by ls_pix_malloc? */
static struct pixhdr *pix_block(const void *p, size_t size)
{
	struct pixhdr *h = pix_hdr(p);

	return h && h->size == size ? h : NULL;
}

int32_t ls_pix_scale(void *p)
{
	const struct pixhdr *h = pix_hdr(p);

	return h ? (int32_t)h->scale : 1;
}

void ls_pix_set_scale(void *p, int32_t scale)
{
	struct pixhdr *h = pix_hdr(p);

	if (h && scale >= 1)
		h->scale = (uint32_t)scale;
}

/*########################################################################################################################*
*--------------------------------------------------------State-----------------------------------------------------------*
*#########################################################################################################################*/
struct tex {
	uint32_t *px;			/* RGBA8888: little-endian word 0xAABBGGRR */
	uint32_t *fast;			/* small textures: RGB565 spread over 32 bits + 5-bit alpha (FAST_*) */
	int w, h, wmask, hmask;		/* masks: power-of-two sizes, else 0 */
	uint8_t used, shared, repeat_s, repeat_t, linear, fast_stale;
	uint8_t ui;			/* a font page (sgl_tex_ui): its first draw moves the frame to the UI target */
	uint32_t pend;			/* == sbatch: draws kept in the strip bins read this texture */
	/* with the fast copy: what each block of 16x16 texels holds (a tile of the level's atlases).
	 * A quad that lies in empty blocks is not drawn at all, one in opaque blocks without the
	 * per-pixel alpha test: the level is drawn as five full-screen layers of such tiles. */
	uint8_t *blk;
	int blk_w;
};
#define BLK_SHIFT	4
#define BLK_EMPTY	1	/* every texel transparent (alpha/8 == 0) */
#define BLK_OPAQUE	2	/* every texel opaque */
/* The tile atlases, water, fog of war... (up to 256x256) are drawn over most of the screen every
 * frame: they get a second copy in the format the blender works in, RGB565 spread as
 * 0x07E0F81F (each channel with room to multiply) and alpha/8 in the top five bits, so an
 * opaque texel is 3 operations and a blended one about 10. Pictures (title, splashes) are
 * drawn rarely and stay RGBA8888 only. */
#define FAST_MAX_TEXELS	(512 * 512)
#define FAST_MASK	0x07E0F81Fu
#define FAST_OPAQUE	(31u << 27)
/* A vertex buffer drawn as quads in the standard order (SPD's tilemaps: every cell of the level,
 * 1 000-8 000 quads per frame, of which a few hundred are on screen) gets a culling summary per
 * block of 16 quads: the bounding box of its quads that have a size, and which those are. Culling
 * quad by quad read two corners of each, a DRAM line fill per quad (~28 000 load misses per
 * frame in a fight, cache model): a block off screen, or of empty cells, is now passed over
 * without touching its vertices or indices. */
/* rows per band of the world target when it is drawn in strips (LUXSPD_STRIP; see ls_gl_flush) */
#ifndef STRIP_ROWS	/* off by default: ~0.5 ms a frame (estimate) against an untested case, a
			 * pixmap rewritten in place without an upload; LUXSPD_STRIP=32 to try it */
#define STRIP_ROWS	0
#endif
#define QB_SHIFT	4
#define QB_QUADS	(1 << QB_SHIFT)
struct qblk { int32_t x0, x1, y0, y1; uint32_t live; };	/* live: bit j = quad j has a size */
struct buf {
	uint8_t *data;			/* ARRAY_BUFFER: floats converted to 16.16 fixed; ELEMENT: as given */
	int size, used, is_array;
	int std_quads;			/* ELEMENT: leading quads in the order 4q + 0,1,2,0,2,3 */
	struct qblk *qb;		/* ARRAY: the summary, for positions at qb_off with qb_stride */
	int qb_n, qb_off, qb_stride;
	int dirty_lo, dirty_hi;		/* ARRAY: bytes written since the summary was made */
};
struct attr {
	const uint8_t *ptr;		/* client memory (floats), or NULL: offset into the bound VBO */
	int buffer, offset, stride, size;
};

static struct tex *texs;
static int ntex = 1, captex;		/* id 0 = none */
static struct buf *bufs;
static int nbuf = 1, capbuf;
static int cur_tex, bound_array, bound_element, program, unpack_align = 4;
static struct attr attrs[3];
static float mat[2][16] = { { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 }, { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 } };
static float col_m[4] = { 1, 1, 1, 1 }, col_a[4];
static int blend_on, blend_light, scissor_on;
static int sc_x, sc_y, sc_w, sc_h, vp_x, vp_y, vp_w = 1, vp_h = 1;
static uint16_t clear565;
static long tex_bytes;
static int warned_mode;
static void strip_touch(const struct tex *t);	/* the world target in strips (below) */

/* ---- float -> 16.16 fixed, integer only (IEEE single bits) ---- */
static inline int32_t f2x(uint32_t b)
{
	int e = (int)((b >> 23) & 0xFF), sh;
	uint32_t m;
	int32_t v;

	if (e < 127 - 17)
		return 0;
	m = (b & 0x7FFFFF) | 0x800000;
	sh = e - 134;			/* value * 65536 = m * 2^(e - 127 - 23 + 16) */
	if (sh >= 0)
		v = sh > 7 ? 0x7FFFFFFF : (int32_t)(m << sh);
	else
		v = sh < -24 ? 0 : (int32_t)((m + (1u << (-sh - 1))) >> -sh);
	return (b >> 31) ? -v : v;
}

static inline uint32_t fbits(float f)
{
	union { float f; uint32_t u; } c;

	c.f = f;
	return c.u;
}

static inline int32_t fx(float f) { return f2x(fbits(f)); }

/*########################################################################################################################*
*-------------------------------------------------------Textures---------------------------------------------------------*
*#########################################################################################################################*/
int32_t sgl_gen_texture(void)
{
	int i;

	for (i = 1; i < ntex; i++)
		if (!texs[i].used)
			break;
	if (i == ntex) {
		if (ntex >= captex) {
			struct tex *n = realloc(texs, sizeof(*texs) * (size_t)(captex = captex ? captex * 2 : 64));

			if (!n)
				return 0;
			texs = n;
		}
		ntex++;
	}
	memset(&texs[i], 0, sizeof(texs[i]));
	texs[i].used = 1;
	return i;
}

static long fast_bytes;

static void tex_release(struct tex *t)
{
	if (t->px) {
		tex_bytes -= (long)t->w * t->h * 4;
		ls_pix_free(t->px);
	}
	if (t->fast) {
		fast_bytes -= (long)t->w * t->h * 4;
		free(t->fast);
	}
	free(t->blk);
	t->blk = NULL;
	t->px = NULL;
	t->fast = NULL;
	t->w = t->h = 0;
}

/* (re)build the fast copy of a small texture when it is drawn after a change */
static void tex_fast(struct tex *t)
{
	size_t i, n = (size_t)t->w * t->h;

	if (!t->px || n > FAST_MAX_TEXELS || (t->fast && !t->fast_stale))
		return;
	if (!t->fast) {
		t->fast = malloc(n * 4);
		if (!t->fast)
			return;
		fast_bytes += (long)n * 4;
	}
	for (i = 0; i < n; i++) {
		uint32_t c = t->px[i];
		uint32_t s = ((c & 0xF8) << 8) | ((c >> 5) & 0x7E0) | ((c >> 19) & 0x1F);

		t->fast[i] = ((s | s << 16) & FAST_MASK) | (c >> 27) << 27;
	}
	t->fast_stale = 0;
	{
		int bw = (t->w + 15) >> BLK_SHIFT, bh = (t->h + 15) >> BLK_SHIFT, bx, by, x, y;

		if (!t->blk || t->blk_w != bw) {
			free(t->blk);
			t->blk = malloc((size_t)bw * bh);
			t->blk_w = bw;
		}
		for (by = 0; t->blk && by < bh; by++)
			for (bx = 0; bx < bw; bx++) {
				uint32_t all = ~0u, any = 0;

				for (y = by << BLK_SHIFT; y < (by + 1) << BLK_SHIFT && y < t->h; y++)
					for (x = bx << BLK_SHIFT; x < (bx + 1) << BLK_SHIFT && x < t->w; x++) {
						all &= t->fast[(size_t)y * t->w + x];
						any |= t->fast[(size_t)y * t->w + x];
					}
				t->blk[by * bw + bx] = (uint8_t)(any < (1u << 27) ? BLK_EMPTY : all >= FAST_OPAQUE ? BLK_OPAQUE : 0);
			}
	}
}

void sgl_delete_texture(int32_t id)
{
	if (id <= 0 || id >= ntex || !texs[id].used)
		return;
	strip_touch(&texs[id]);
	tex_release(&texs[id]);
	texs[id].used = 0;
	if (cur_tex == id)
		cur_tex = 0;
}

void sgl_bind_texture(int32_t id) { cur_tex = id > 0 && id < ntex && texs[id].used ? id : 0; }

void sgl_tex_parameter(int32_t pname, int32_t value)
{
	struct tex *t = cur_tex ? &texs[cur_tex] : NULL;

	if (!t)
		return;
	strip_touch(t);
	if (pname == GL_TEXTURE_WRAP_S)
		t->repeat_s = value == GL_REPEAT;
	else if (pname == GL_TEXTURE_WRAP_T)
		t->repeat_t = value == GL_REPEAT;
	else if (pname == GL_TEXTURE_MAG_FILTER)
		t->linear = value == GL_LINEAR;
}

void sgl_pixel_store(int32_t pname, int32_t value)
{
	if (pname == GL_UNPACK_ALIGNMENT && (value == 1 || value == 2 || value == 4 || value == 8))
		unpack_align = value;
}

static int src_bpp(int fmt, int type)
{
	if (type == GL_UNSIGNED_SHORT_5_6_5 || type == GL_UNSIGNED_SHORT_4_4_4_4 || type == GL_UNSIGNED_SHORT_5_5_5_1)
		return 2;
	switch (fmt) {
	case GL_RGBA: return 4;
	case GL_RGB: return 3;
	case GL_LUMINANCE_ALPHA: return 2;
	default: return 1;		/* ALPHA, LUMINANCE */
	}
}

/* one row of the given format -> RGBA8888 words */
static void convert_row(uint32_t *d, const uint8_t *s, int n, int fmt, int type)
{
	int i;

	if (type == GL_UNSIGNED_SHORT_5_6_5) {
		for (i = 0; i < n; i++) {
			unsigned c = s[2 * i] | s[2 * i + 1] << 8, r = c >> 11, g = (c >> 5) & 63, b = c & 31;

			d[i] = 0xFF000000u | (b << 3 | b >> 2) << 16 | (g << 2 | g >> 4) << 8 | (r << 3 | r >> 2);
		}
	} else if (type == GL_UNSIGNED_SHORT_4_4_4_4) {
		for (i = 0; i < n; i++) {
			unsigned c = s[2 * i] | s[2 * i + 1] << 8;

			d[i] = ((c & 15) * 17) << 24 | ((c >> 4 & 15) * 17) << 16 | ((c >> 8 & 15) * 17) << 8 | (c >> 12) * 17;
		}
	} else if (type == GL_UNSIGNED_SHORT_5_5_5_1) {
		for (i = 0; i < n; i++) {
			unsigned c = s[2 * i] | s[2 * i + 1] << 8, r = c >> 11, g = (c >> 6) & 31, b = (c >> 1) & 31;

			d[i] = (c & 1 ? 0xFF000000u : 0) | (b << 3 | b >> 2) << 16 | (g << 3 | g >> 2) << 8 | (r << 3 | r >> 2);
		}
	} else {
		switch (fmt) {
		case GL_RGBA: memcpy(d, s, (size_t)n * 4); break;
		case GL_RGB:
			for (i = 0; i < n; i++)
				d[i] = 0xFF000000u | (uint32_t)s[3 * i + 2] << 16 | (uint32_t)s[3 * i + 1] << 8 | s[3 * i];
			break;
		case GL_LUMINANCE_ALPHA:
			for (i = 0; i < n; i++)
				d[i] = (uint32_t)s[2 * i + 1] << 24 | (uint32_t)s[2 * i] * 0x010101u;
			break;
		case GL_LUMINANCE:
			for (i = 0; i < n; i++)
				d[i] = 0xFF000000u | (uint32_t)s[i] * 0x010101u;
			break;
		default:			/* GL_ALPHA: white with that alpha */
			for (i = 0; i < n; i++)
				d[i] = (uint32_t)s[i] << 24 | 0xFFFFFFu;
		}
	}
}

static int row_bytes(int w, int fmt, int type)
{
	int rb = w * src_bpp(fmt, type);

	return (rb + unpack_align - 1) / unpack_align * unpack_align;
}

void sgl_tex_image(int32_t ifmt, int32_t w, int32_t h, int32_t fmt, int32_t type, void *pixels)
{
	struct tex *t = cur_tex ? &texs[cur_tex] : NULL;
	size_t bytes = (size_t)w * h * 4;
	int y;

	(void)ifmt;
	if (!t || w <= 0 || h <= 0)
		return;
	strip_touch(t);
	/* a picture stored smaller (pixhdr.scale): the texture at its real size; the game's texture
	 * coordinates are fractions of the texture, so nothing else changes */
	if (pixels) {			/* (any format: the region splashes are RGB JPEGs) */
		int sc = ls_pix_scale(pixels);

		const struct pixhdr *ph = (const struct pixhdr *)pixels - 1;
		size_t need = sc > 1 ? (size_t)row_bytes(w / sc, fmt, type) * (h / sc) : 0;

		/* (stb_image allocates a byte more than a JPEG's pixels) */
		if (sc > 1 && !(w % sc) && !(h % sc) && ph->size >= need && ph->size <= need + 16) {
			w /= sc;
			h /= sc;
			bytes = (size_t)w * h * 4;
		}
	}
	t->fast_stale = 1;
	/* the same pixmap uploaded again: nothing to do (we already look at its pixels) */
	if (t->px == pixels && t->w == w && t->h == h && t->shared)
		return;
	tex_release(t);
	t->w = w;
	t->h = h;
	t->wmask = (w & (w - 1)) ? 0 : w - 1;
	t->hmask = (h & (h - 1)) ? 0 : h - 1;
	tex_bytes += (long)bytes;
	if (pixels && fmt == GL_RGBA && type == GL_UNSIGNED_BYTE && pix_block(pixels, bytes)) {
		pix_block(pixels, bytes)->refs++;	/* share the pixmap's pixels */
		t->px = pixels;
		t->shared = 1;
		return;
	}
	t->shared = 0;
	t->px = ls_pix_malloc(bytes);
	if (!t->px) {
		fprintf(stderr, LS_NAME ": out of memory for a %dx%d texture\n", w, h);
		t->w = t->h = 0;
		tex_bytes -= (long)bytes;
		return;
	}
	if (!pixels) {
		memset(t->px, 0, bytes);
		return;
	}
	for (y = 0; y < h; y++)
		convert_row(t->px + (size_t)y * w, (const uint8_t *)pixels + (size_t)y * row_bytes(w, fmt, type), w, fmt, type);
}

void sgl_tex_sub_image(int32_t x, int32_t y, int32_t w, int32_t h, int32_t fmt, int32_t type, void *pixels)
{
	struct tex *t = cur_tex ? &texs[cur_tex] : NULL;
	int r;

	if (!t || !t->px || !pixels || x < 0 || y < 0 || x + w > t->w || y + h > t->h)
		return;
	strip_touch(t);
	t->fast_stale = 1;
	for (r = 0; r < h; r++) {
		uint32_t *d = t->px + (size_t)(y + r) * t->w + x;
		const uint8_t *s = (const uint8_t *)pixels + (size_t)r * row_bytes(w, fmt, type);

		if (d != (const uint32_t *)s)	/* a shared pixmap updated in place */
			convert_row(d, s, w, fmt, type);
	}
}

/*########################################################################################################################*
*--------------------------------------------------------Buffers---------------------------------------------------------*
*#########################################################################################################################*/
int32_t sgl_gen_buffer(void)
{
	int i;

	for (i = 1; i < nbuf; i++)
		if (!bufs[i].used)
			break;
	if (i == nbuf) {
		if (nbuf >= capbuf) {
			struct buf *n = realloc(bufs, sizeof(*bufs) * (size_t)(capbuf = capbuf ? capbuf * 2 : 64));

			if (!n)
				return 0;
			bufs = n;
		}
		nbuf++;
	}
	memset(&bufs[i], 0, sizeof(bufs[i]));
	bufs[i].used = 1;
	return i;
}

void sgl_delete_buffer(int32_t id)
{
	if (id <= 0 || id >= nbuf || !bufs[id].used)
		return;
	free(bufs[id].data);
	free(bufs[id].qb);
	memset(&bufs[id], 0, sizeof(bufs[id]));
	if (bound_array == id)
		bound_array = 0;
	if (bound_element == id)
		bound_element = 0;
}

void sgl_bind_buffer(int32_t target, int32_t id)
{
	if (id < 0 || id >= nbuf)
		id = 0;
	if (target == GL_ARRAY_BUFFER)
		bound_array = id;
	else if (target == GL_ELEMENT_ARRAY_BUFFER)
		bound_element = id;
}

static void buf_store(struct buf *b, int offset, int size, const uint8_t *src)
{
	int i;

	if (!src)
		return;
	/* marked for the culling summary whatever the target (GL allows rebinding a buffer) */
	b->dirty_lo = offset < b->dirty_lo || b->dirty_lo >= b->dirty_hi ? offset : b->dirty_lo;
	b->dirty_hi = offset + size > b->dirty_hi ? offset + size : b->dirty_hi;
	if (!b->is_array) {
		memcpy(b->data + offset, src, (size_t)size);
		return;
	}
	for (i = 0; i + 4 <= size; i += 4) {	/* vertex data: floats -> 16.16 */
		uint32_t bits;

		memcpy(&bits, src + i, 4);
		*(int32_t *)(b->data + offset + i) = f2x(bits);
	}
}

/* an index buffer: how many of its quads, from the first, are 4q + 0,1,2,0,2,3 (Noosa's Quad indices) */
static void std_quads_update(struct buf *b)
{
	const uint16_t *e = (const uint16_t *)(const void *)b->data;
	int q, n = b->size / 12;

	for (q = 0; q < n && 4 * q + 3 <= 0xFFFF; q++, e += 6) {
		uint32_t v = 4u * (uint32_t)q;

		if (e[0] != v || e[1] != v + 1 || e[2] != v + 2 || e[3] != v || e[4] != v + 2 || e[5] != v + 3)
			break;
	}
	b->std_quads = q;
}

void sgl_buffer_data(int32_t target, int32_t size, void *data)
{
	int id = target == GL_ARRAY_BUFFER ? bound_array : bound_element;
	struct buf *b;
	uint8_t *n;

	if (!id || size < 0)
		return;
	b = &bufs[id];
	n = size > b->size ? realloc(b->data, (size_t)size) : b->data;
	if (!n && size)
		return;
	b->data = n;
	b->size = size;
	b->is_array = target == GL_ARRAY_BUFFER;
	b->dirty_lo = 0;
	b->dirty_hi = size;
	buf_store(b, 0, size, data);
	b->std_quads = 0;		/* also when it becomes a vertex buffer: no stale pattern count */
	if (!b->is_array && data)
		std_quads_update(b);
}

void sgl_buffer_sub_data(int32_t target, int32_t offset, int32_t size, void *data)
{
	int id = target == GL_ARRAY_BUFFER ? bound_array : bound_element;

	if (!id || offset < 0 || offset + size > bufs[id].size)
		return;
	buf_store(&bufs[id], offset, size, data);
	if (!bufs[id].is_array && data)
		std_quads_update(&bufs[id]);
}

void sgl_attrib_pointer(int32_t index, int32_t size, int32_t type, int32_t stride, void *ptr)
{
	if (index < 0 || index > 2)
		return;
	(void)type;
	attrs[index].ptr = ptr;
	attrs[index].buffer = 0;
	attrs[index].size = size;
	attrs[index].stride = stride ? stride : size * 4;
}

void sgl_attrib_offset(int32_t index, int32_t size, int32_t type, int32_t stride, int32_t offset)
{
	if (index < 0 || index > 2)
		return;
	(void)type;
	attrs[index].ptr = NULL;
	attrs[index].buffer = bound_array;
	attrs[index].offset = offset;
	attrs[index].size = size;
	attrs[index].stride = stride ? stride : size * 4;
}

/*########################################################################################################################*
*---------------------------------------------------Uniforms, state------------------------------------------------------*
*#########################################################################################################################*/
void sgl_use_program(int32_t kind) { program = kind; }

void sgl_uniform_matrix(int32_t which, void *m16)
{
	if (which == U_CAMERA || which == U_MODEL)
		memcpy(mat[which], m16, sizeof(mat[0]));
}

void sgl_uniform4(int32_t which, float x, float y, float z, float w)
{
	float *d = which == U_COLORM ? col_m : which == U_COLORA ? col_a : NULL;

	if (d) {
		d[0] = x; d[1] = y; d[2] = z; d[3] = w;
	}
}

void sgl_enable(int32_t cap, int32_t on)
{
	if (cap == GL_BLEND)
		blend_on = on;
	else if (cap == GL_SCISSOR_TEST)
		scissor_on = on;
}

void sgl_blend_func(int32_t src, int32_t dst)
{
	(void)src;
	blend_light = dst == GL_ONE;
}

void sgl_scissor(int32_t x, int32_t y, int32_t w, int32_t h) { sc_x = x; sc_y = y; sc_w = w; sc_h = h; }
void sgl_viewport(int32_t x, int32_t y, int32_t w, int32_t h) { vp_x = x; vp_y = y; vp_w = w > 0 ? w : 1; vp_h = h > 0 ? h : 1; }

static int c255(float f)
{
	int v = fx(f) >> 8;		/* 0..256 */

	return v < 0 ? 0 : v > 255 ? 255 : v;
}

void sgl_clear_color(float r, float g, float b, float a)
{
	(void)a;
	clear565 = RGB565(c255(r), c255(g), c255(b));
}

/* the clip rectangle in target pixels (top-down): viewport/screen, scissor */
struct clip { int x0, y0, x1, y1; };

static struct clip clip_rect(void)
{
	struct clip c = { 0, 0, ls_tw, ls_th };

	if (scissor_on) {			/* game pixels (y up) -> target pixels (y down) */
		int S = ls_tscale, x0 = sc_x / S, x1 = (sc_x + sc_w + S - 1) / S;
		int y0 = (ls_game_h - (sc_y + sc_h)) / S, y1 = (ls_game_h - sc_y + S - 1) / S;

		c.x0 = x0 > c.x0 ? x0 : c.x0;
		c.y0 = y0 > c.y0 ? y0 : c.y0;
		c.x1 = x1 < c.x1 ? x1 : c.x1;
		c.y1 = y1 < c.y1 ? y1 : c.y1;
	}
	return c;
}

/* n pixels of colour c from d: the whole 32-byte lines in between are claimed (pref 30), not read
 * from DRAM before they are overwritten (the clear at the start of every frame) */
static void fill_span(uint16_t *d, int n, uint16_t c)
{
	uint16_t *e = d + n;
	uint32_t c32 = (uint32_t)c | (uint32_t)c << 16;

	if (((uintptr_t)d & 2) && d < e)
		*d++ = c;
	for (; ((uintptr_t)d & 31) && e - d >= 2; d += 2)
		*(uint32_t *)(void *)d = c32;
	for (; e - d >= 16; d += 16) {
		uint32_t *w = (uint32_t *)(void *)d;

		LS_PREPARE_FOR_STORE(w);
		w[0] = c32; w[1] = c32; w[2] = c32; w[3] = c32;
		w[4] = c32; w[5] = c32; w[6] = c32; w[7] = c32;
	}
	for (; e - d >= 2; d += 2)
		*(uint32_t *)(void *)d = c32;
	if (d < e)
		*d = c;
}

static int strip_keep_clear(struct clip c, uint16_t color);

void sgl_clear(int32_t mask)
{
	struct clip c = clip_rect();
	int y;

	if (!(mask & GL_COLOR_BUFFER_BIT) || c.x0 >= c.x1 || c.y0 >= c.y1 || strip_keep_clear(c, clear565))
		return;
	for (y = c.y0; y < c.y1; y++)
		fill_span(ls_target + (size_t)y * ls_tw + c.x0, c.x1 - c.x0, clear565);
}

void sgl_read_pixels(int32_t x, int32_t y, int32_t w, int32_t h, void *out)
{
	uint8_t *o = out;
	int r, c;

	ls_gl_flush(NULL);

	for (r = 0; r < h; r++)
		for (c = 0; c < w; c++) {
			int sx = (x + c) / ls_tscale, sy = ls_th - 1 - (y + r) / ls_tscale;
			unsigned p = sx >= 0 && sx < ls_tw && sy >= 0 && sy < ls_th ? ls_target[sy * ls_tw + sx] : 0;
			unsigned rr = p >> 11, gg = (p >> 5) & 63, bb = p & 31;

			*o++ = (uint8_t)(rr << 3 | rr >> 2);
			*o++ = (uint8_t)(gg << 2 | gg >> 4);
			*o++ = (uint8_t)(bb << 3 | bb >> 2);
			*o++ = 255;
		}
}

/*########################################################################################################################*
*-------------------------------------------------------Rasterizer-------------------------------------------------------*
*#########################################################################################################################*/
struct vtx { int32_t x, y, u, v; };	/* screen pixels 16.16 (top-down), texels 16.16 */

/* per draw call */
static struct dstate {
	int32_t ax, cx, tx, ay, cy, ty;		/* screen = (ax*x + cx*y + tx, ay*x + cy*y + ty), 16.16 */
	int axis_aligned;			/* cx == 0 && ay == 0: rectangles stay rectangles */
	struct tex *t;
	int mode;				/* MODE_* */
	int cm[4], ca[4];			/* colour: c*cm/256 + ca (rgba) */
	unsigned am;				/* MODE_ALPHA/GRAY: alpha factor 0..256 */
	unsigned gm;				/* MODE_GRAY: colour factor 0..32 (on 565) */
	struct clip clip;
	uint32_t px0;				/* a 1x1 texture's texel (as it was at the draw call) */
} D;

/* PLAIN: texture as it is (most); ALPHA: faded (alpha * am); GRAY: darkened/faded (rgb * gm,
 * alpha * am: SPD's brightness()); COLOR: any colour transform; LIGHT: additive;
 * OPAQUE / OPAQUE_COLOR: blending off; SOLID: no texture */
enum { MODE_PLAIN, MODE_ALPHA, MODE_GRAY, MODE_COLOR, MODE_LIGHT, MODE_OPAQUE, MODE_OPAQUE_COLOR, MODE_SOLID, MODE_N };

static inline uint16_t to565(uint32_t t)
{
	return (uint16_t)(((t & 0xF8) << 8) | ((t >> 5) & 0x7E0) | ((t >> 19) & 0x1F));
}

/* d + (s - d) * a / 32 on all three channels at once (RGB565 spread over 32 bits) */
static inline uint16_t blend565(uint16_t d, uint16_t s, unsigned a)
{
	uint32_t dd = (d | (uint32_t)d << 16) & 0x07E0F81Fu, ss = (s | (uint32_t)s << 16) & 0x07E0F81Fu;
	uint32_t a5 = (a + 4) >> 3;

	dd = (dd + (((ss - dd) * a5) >> 5)) & 0x07E0F81Fu;
	return (uint16_t)(dd | dd >> 16);
}

/* colour transform of one texel (MODE_COLOR / LIGHT / OPAQUE): rgba out, 0..255 */
static inline uint32_t colorize(uint32_t t)
{
	int r = (int)(((t & 255) * (unsigned)D.cm[0]) >> 8) + D.ca[0];
	int g = (int)(((t >> 8 & 255) * (unsigned)D.cm[1]) >> 8) + D.ca[1];
	int b = (int)(((t >> 16 & 255) * (unsigned)D.cm[2]) >> 8) + D.ca[2];
	int a = (int)(((t >> 24) * (unsigned)D.cm[3]) >> 8) + D.ca[3];

	r = r < 0 ? 0 : r > 255 ? 255 : r;
	g = g < 0 ? 0 : g > 255 ? 255 : g;
	b = b < 0 ? 0 : b > 255 ? 255 : b;
	a = a < 0 ? 0 : a > 255 ? 255 : a;
	return (uint32_t)a << 24 | (uint32_t)b << 16 | (uint32_t)g << 8 | (uint32_t)r;
}

static inline uint16_t add565(uint16_t d, uint32_t c, unsigned a)
{
	int r = (d >> 11) * 8 + (int)((c & 255) * a >> 8);
	int g = (d >> 5 & 63) * 4 + (int)((c >> 8 & 255) * a >> 8);
	int b = (d & 31) * 8 + (int)((c >> 16 & 255) * a >> 8);

	r = r > 255 ? 255 : r;
	g = g > 255 ? 255 : g;
	b = b > 255 ? 255 : b;
	return RGB565(r, g, b);
}

/* one pixel per mode; the loops below are specialised per mode (the switch is outside) */
static inline void px_plain(uint16_t *d, uint32_t t)
{
	unsigned a = t >> 24;

	if (a >= 252)
		*d = to565(t);
	else if (a > 3)
		*d = blend565(*d, to565(t), a);
}

static inline void px_alpha(uint16_t *d, uint32_t t)
{
	unsigned a = ((t >> 24) * D.am) >> 8;

	if (a >= 252)
		*d = to565(t);
	else if (a > 3)
		*d = blend565(*d, to565(t), a);
}

static inline void px_gray(uint16_t *d, uint32_t t)
{
	unsigned a = ((t >> 24) * D.am) >> 8;

	if (a > 3) {
		uint32_t s = to565(t), ss = ((s | s << 16) & 0x07E0F81Fu) * D.gm >> 5 & 0x07E0F81Fu;

		s = (uint16_t)(ss | ss >> 16);
		*d = a >= 252 ? (uint16_t)s : blend565(*d, (uint16_t)s, a);
	}
}

/* the alpha colorize() gives t, before clamping: a texel it makes (nearly) transparent changes
 * nothing, so its colour is not worked out (most texels of a sprite) */
static inline int color_alpha(uint32_t t) { return (int)(((t >> 24) * (unsigned)D.cm[3]) >> 8) + D.ca[3]; }

/* MODE_COLOR: colorize() as one table per channel (made at the draw call's first span: a tinted
 * sprite cost four multiplications and clamps per texel), the RGB565 bits of each channel */
static struct {
	const uint16_t *r, *g, *b;
	const uint8_t *a;
	uint16_t tr[256], tg[256], tb[256];	/* a channel's own table; unchanged channels use id_* */
	uint8_t ta[256];
	int ok;
} CL;
static uint16_t id_r[256], id_g[256], id_b[256];
static uint8_t id_a[256];

/* one channel's table: v * cm / 256 + ca, clamped (colorize()), shifted to its RGB565 bits */
static void color_table(uint16_t *o, int cm, int ca, int mask, int shift)
{
	unsigned v;

	for (v = 0; v < 256; v++) {
		int c = (int)((v * (unsigned)cm) >> 8) + ca;

		c = c < 0 ? 0 : c > 255 ? 255 : c;
		o[v] = (uint16_t)(shift >= 0 ? (c & mask) << shift : (c & mask) >> -shift);
	}
}

static void color_tables(void)
{
	unsigned v;

	if (!id_a[255]) {
		color_table(id_r, 256, 0, 0xF8, 8);
		color_table(id_g, 256, 0, 0xFC, 3);
		color_table(id_b, 256, 0, 0xF8, -3);
		for (v = 0; v < 256; v++)
			id_a[v] = (uint8_t)v;
	}
#define CHANNEL(K, I, MASK, SHIFT)								\
	if (D.cm[I] == 256 && !D.ca[I])							\
		CL.K = id_##K;									\
	else {										\
		color_table(CL.t##K, D.cm[I], D.ca[I], MASK, SHIFT);			\
		CL.K = CL.t##K;								\
	}
	CHANNEL(r, 0, 0xF8, 8)
	CHANNEL(g, 1, 0xFC, 3)
	CHANNEL(b, 2, 0xF8, -3)
#undef CHANNEL
	if (D.cm[3] == 256 && !D.ca[3]) {
		CL.a = id_a;
	} else {
		for (v = 0; v < 256; v++) {
			int a = (int)((v * (unsigned)D.cm[3]) >> 8) + D.ca[3];

			CL.ta[v] = (uint8_t)(a < 0 ? 0 : a > 255 ? 255 : a);
		}
		CL.a = CL.ta;
	}
	CL.ok = 1;
}

/* px_plain(d, colorize(t)) */
static inline void px_color(uint16_t *d, uint32_t t)
{
	unsigned a = CL.a[t >> 24];

	if (a > 3) {
		uint16_t s = (uint16_t)(CL.r[t & 255] | CL.g[(t >> 8) & 255] | CL.b[(t >> 16) & 255]);

		*d = a >= 252 ? s : blend565(*d, s, a);
	}
}

static inline void px_light(uint16_t *d, uint32_t t)
{
	unsigned a;

	if (color_alpha(t) <= 0)
		return;
	t = colorize(t);
	a = t >> 24;
	*d = add565(*d, t, a + (a >> 7));
}

static inline void px_opaque(uint16_t *d, uint32_t t) { *d = to565(t); }
static inline void px_opaque_color(uint16_t *d, uint32_t t) { *d = to565(colorize(t)); }

static inline int wrapc(int v, int n, int mask, int repeat)
{
	if (repeat) {
		if (mask)
			return v & mask;
		v %= n;
		return v < 0 ? v + n : v;
	}
	return v < 0 ? 0 : v >= n ? n - 1 : v;
}

/* the three ways to walk a span (texels: one row / any direction inside / wrapped) for one mode */
#define SPAN_LOOPS(NAME, PX)									\
static void NAME(uint16_t *d, int n, const struct tex *t, int32_t u, int32_t v, int32_t du, int32_t dv, int inside) \
{												\
	if (inside && dv == 0) {								\
		const uint32_t *row = t->px + (size_t)(v >> 16) * t->w;				\
		for (; n > 0; n--, d++, u += du)						\
			PX(d, row[u >> 16]);							\
	} else if (inside) {									\
		for (; n > 0; n--, d++, u += du, v += dv)					\
			PX(d, t->px[(size_t)(v >> 16) * t->w + (u >> 16)]);			\
	} else {										\
		for (; n > 0; n--, d++, u += du, v += dv) {					\
			int tx = wrapc(u >> 16, t->w, t->wmask, t->repeat_s);			\
			int ty = wrapc(v >> 16, t->h, t->hmask, t->repeat_t);			\
			PX(d, t->px[(size_t)ty * t->w + tx]);					\
		}										\
	}											\
}
SPAN_LOOPS(span_plain, px_plain)
SPAN_LOOPS(span_alpha, px_alpha)
SPAN_LOOPS(span_gray, px_gray)
SPAN_LOOPS(span_color, px_color)
SPAN_LOOPS(span_light, px_light)
SPAN_LOOPS(span_opaque, px_opaque)
SPAN_LOOPS(span_opaque_color, px_opaque_color)

static void span_color_t(uint16_t *d, int n, const struct tex *t, int32_t u, int32_t v, int32_t du, int32_t dv, int inside)
{
	if (!CL.ok)
		color_tables();
	span_color(d, n, t, u, v, du, dv, inside);
}

/* the same on a fast copy (tex_fast) */
static inline void fpx_blend(uint16_t *d, uint32_t t, uint32_t a5)
{
	uint32_t c = t & FAST_MASK, dd = (*d | (uint32_t)*d << 16) & FAST_MASK;

	dd = (dd + (((c - dd) * a5) >> 5)) & FAST_MASK;
	*d = (uint16_t)(dd | dd >> 16);
}

static inline void fpx_plain(uint16_t *d, uint32_t t)
{
	if (t >= FAST_OPAQUE) {
		uint32_t c = t & FAST_MASK;

		*d = (uint16_t)(c | c >> 16);
	} else if (t >= (1u << 27)) {
		fpx_blend(d, t, t >> 27);
	}
}

static inline void fpx_alpha(uint16_t *d, uint32_t t)
{
	uint32_t a5 = ((t >> 27) * D.am) >> 8;

	if (a5)
		fpx_blend(d, t, a5);
}

static inline void fpx_gray(uint16_t *d, uint32_t t)
{
	uint32_t a5 = ((t >> 27) * D.am) >> 8;

	if (a5) {
		uint32_t c = ((t & FAST_MASK) * D.gm >> 5) & FAST_MASK;

		if (a5 >= 31)
			*d = (uint16_t)(c | c >> 16);
		else
			fpx_blend(d, c, a5);
	}
}

static inline void fpx_opaque(uint16_t *d, uint32_t t)
{
	uint32_t c = t & FAST_MASK;

	*d = (uint16_t)(c | c >> 16);
}

/* k pixels of one texel c (magnified texels: the fog of war, stretched 4x4 shades): what PX
 * would do to each, with the per-texel part worked out once */
static inline void frun_fill(uint16_t *d, int k, uint32_t c)
{
	uint16_t v;

	c &= FAST_MASK;
	v = (uint16_t)(c | c >> 16);
	for (; k > 0; k--)
		*d++ = v;
}

static inline void frun_blend(uint16_t *d, int k, uint32_t c, uint32_t a5)
{
	c &= FAST_MASK;
	for (; k > 0; k--, d++) {
		uint32_t dd = (*d | (uint32_t)*d << 16) & FAST_MASK;

		dd = (dd + (((c - dd) * a5) >> 5)) & FAST_MASK;
		*d = (uint16_t)(dd | dd >> 16);
	}
}

static inline void frun_plain(uint16_t *d, int k, uint32_t c)
{
	if (c >= FAST_OPAQUE)
		frun_fill(d, k, c);
	else if (c >= (1u << 27))
		frun_blend(d, k, c, c >> 27);
}

static inline void frun_alpha(uint16_t *d, int k, uint32_t c)
{
	uint32_t a5 = ((c >> 27) * D.am) >> 8;

	if (a5)
		frun_blend(d, k, c, a5);
}

static inline void frun_gray(uint16_t *d, int k, uint32_t c)
{
	uint32_t a5 = ((c >> 27) * D.am) >> 8;

	if (a5) {
		uint32_t g = ((c & FAST_MASK) * D.gm >> 5) & FAST_MASK;

		if (a5 >= 31)
			frun_fill(d, k, g);
		else
			frun_blend(d, k, g, a5);
	}
}

/* SKIP(texel): this texel changes no pixel in this mode (a run of it is passed over at once);
 * RUN(d, k, texel): k pixels of that texel */
#define SPAN_LOOPS_FAST(NAME, PX, SKIP, RUN)								\
static void NAME(uint16_t *d, int n, const struct tex *t, int32_t u, int32_t v, int32_t du, int32_t dv, int inside) \
{												\
	if (inside && dv == 0) {								\
		const uint32_t *row = t->fast + (size_t)(v >> 16) * t->w;			\
		if (du == 0x10000) {								\
			const uint32_t *s = row + (u >> 16);					\
			for (; n >= 4; n -= 4, d += 4, s += 4) {				\
				PX(d, s[0]); PX(d + 1, s[1]);					\
				PX(d + 2, s[2]); PX(d + 3, s[3]);				\
			}									\
			for (; n > 0; n--, d++, s++)						\
				PX(d, *s);							\
		} else if (du == 0) {								\
			/* one texel for the whole row (a gradient strip turned on its side) */	\
			uint32_t c = row[u >> 16];						\
												\
			if (!SKIP(c))								\
				for (; n > 0; n--, d++)						\
					PX(d, c);						\
		} else if (du > 0 && du <= 0x5555) {						\
			/* magnified three times or more (the fog of war: 12 pixels per texel): one	\
			 * texel fetch and one decision per run of pixels, not per pixel */		\
			/* pixels per texel: full or full + 1 (0x10000 = full * du + rem); only the	\
			 * first run, which starts inside a texel, needs a division of its own */	\
			uint32_t full = 0x10000u / (uint32_t)du, rem = 0x10000u - full * (uint32_t)du; \
			int run = (int)((0x10000u - ((uint32_t)u & 0xFFFFu) + (uint32_t)du - 1) / (uint32_t)du); \
												\
			while (n > 0) {								\
				uint32_t c = row[u >> 16];					\
												\
				run = run > n ? n : run;					\
				if (!SKIP(c))							\
					RUN(d, run, c);						\
				d += run;							\
				n -= run;							\
				u += run * du;							\
				run = (int)full + (rem > ((uint32_t)u & 0xFFFFu));		\
			}									\
		} else {									\
			for (; n > 0; n--, d++, u += du)					\
				PX(d, row[u >> 16]);						\
		}										\
	} else if (inside) {									\
		for (; n > 0; n--, d++, u += du, v += dv)					\
			PX(d, t->fast[(size_t)(v >> 16) * t->w + (u >> 16)]);			\
	} else if (dv == 0 && t->repeat_s && t->wmask) {					\
		/* a repeated power-of-two texture along its rows (the water under the level,	\
		 * a full screen every frame): the wrap is one AND */				\
		const uint32_t *row = t->fast + (size_t)wrapc(v >> 16, t->h, t->hmask, t->repeat_t) * t->w; \
		int mask = t->wmask;								\
												\
		for (; n > 0; n--, d++, u += du)						\
			PX(d, row[(u >> 16) & mask]);						\
	} else {										\
		for (; n > 0; n--, d++, u += du, v += dv) {					\
			int tx = wrapc(u >> 16, t->w, t->wmask, t->repeat_s);			\
			int ty = wrapc(v >> 16, t->h, t->hmask, t->repeat_t);			\
			PX(d, t->fast[(size_t)ty * t->w + tx]);					\
		}										\
	}											\
}
#define SKIP_PLAIN(c)	((c) < (1u << 27))
#define SKIP_FADED(c)	(!((((c) >> 27) * D.am) >> 8))
#define SKIP_NEVER(c)	0
SPAN_LOOPS_FAST(fspan_plain, fpx_plain, SKIP_PLAIN, frun_plain)
SPAN_LOOPS_FAST(fspan_alpha, fpx_alpha, SKIP_FADED, frun_alpha)
SPAN_LOOPS_FAST(fspan_gray, fpx_gray, SKIP_FADED, frun_gray)
SPAN_LOOPS_FAST(fspan_opaque, fpx_opaque, SKIP_NEVER, frun_fill)

typedef void (*span_fn)(uint16_t *, int, const struct tex *, int32_t, int32_t, int32_t, int32_t, int);
static const span_fn span_fns[MODE_N] = { span_plain, span_alpha, span_gray, span_color_t, span_light, span_opaque, span_opaque_color, NULL };
static const span_fn fspan_fns[MODE_N] = { fspan_plain, fspan_alpha, fspan_gray, span_color_t, span_light, fspan_opaque, span_opaque_color, NULL };

/* one row of a quad: pixels x0..x1-1 at row y, texel position at x0 (u, v) stepping (du, dv) */
static void span(int y, int x0, int x1, int32_t u, int32_t v, int32_t du, int32_t dv)
{
	const struct tex *t = D.t;
	int32_t ue = u + du * (x1 - x0 - 1), ve = v + dv * (x1 - x0 - 1);
	int inside;

	if (!t->px)
		return;
	/* the whole span inside the texture: no wrapping or clamping per pixel */
	inside = u >= 0 && ue >= 0 && (u >> 16) < t->w && (ue >> 16) < t->w &&
		 v >= 0 && ve >= 0 && (v >> 16) < t->h && (ve >> 16) < t->h;
	(t->fast ? fspan_fns : span_fns)[D.mode](ls_target + (size_t)y * ls_tw + x0, x1 - x0, t, u, v, du, dv, inside);
}

/* a solid-colour quad (no texture bound): ColorBlock etc. use a 1x1 texture, so this is rare */
static void span_solid(int y, int x0, int x1)
{
	uint16_t *d = ls_target + (size_t)y * ls_tw;
	uint32_t c = colorize(0xFFFFFFFFu);
	unsigned a = c >> 24;
	int x;

	for (x = x0; x < x1; x++) {
		if (D.mode == MODE_LIGHT)
			d[x] = add565(d[x], c, a);
		else if (a >= 252)
			d[x] = to565(c);
		else if (a > 3)
			d[x] = blend565(d[x], to565(c), a);
	}
}

static inline int32_t ceil_px(int32_t v) { return (v - 0x8000 + 0xFFFF) >> 16; }	/* first pixel whose centre is >= v */

static int64_t quads_drawn, quads_culled, px_mode[8], draws;
static int strip_replay;		/* drawing kept quads band by band (counted when kept) */
/* LUXSPD_GLSTATS: pixels per texture (which layers cost) */
static int64_t px_tex[4096];

/* q: 4 vertices in order around the quad (screen 16.16, texels 16.16); q[2].u and q[2].v are not
 * read (the strip bins keep their own data there) */
/* d/e in 16.16: a 64-bit division is a libgcc call (~100 cycles) and a quad needs four; most
 * quads are drawn 1:1, 2:1 or 1:2, or are not stretched at all along one axis */
static inline int32_t slope(int64_t d, int64_t e)
{
	if (d == 0)
		return 0;
	if (d == e)
		return 0x10000;
	if (d == -e)
		return -0x10000;
	if (d == e * 2)
		return 0x20000;
	if (d * 2 == e)
		return 0x8000;
	return (int32_t)((d << 16) / e);
}

/* The next row's pixels and texels while a row is drawn. The 74Kc waits ~200 ns for every line
 * from DRAM, one after the other, and a tile's row (16 pixels) takes less than that to draw: a
 * 16x16 tile touched 48 lines (16 of the target, 32 of its texels) and cost ~13 us on the device.
 * One row ahead: the tile layer 31% faster (renderer microbenchmark); two or more rows: slower. */
static inline void pref_row(const uint16_t *d, int n, const struct tex *t, int u_in, int32_t u0, int32_t vrow)
{
	LS_PREFETCH(d);
	LS_PREFETCH(d + n - 1);
	if (t->fast && u_in && vrow >= 0 && vrow < t->h) {
		const uint32_t *s = t->fast + (size_t)vrow * t->w + (u0 >> 16);

		LS_PREFETCH(s);
		if (n > 8)
			LS_PREFETCH(s + 8);
	}
}

static void raster_quad(const struct vtx *q)
{
	struct clip c = D.clip;
	int32_t minx = q[0].x, maxx = q[0].x, miny = q[0].y, maxy = q[0].y;
	int64_t e1x, e1y, e2x, e2y, det;
	int32_t dudx, dudy, dvdx, dvdy;
	int i, y, y0, y1;

	for (i = 1; i < 4; i++) {
		minx = q[i].x < minx ? q[i].x : minx;
		maxx = q[i].x > maxx ? q[i].x : maxx;
		miny = q[i].y < miny ? q[i].y : miny;
		maxy = q[i].y > maxy ? q[i].y : maxy;
	}
	y0 = ceil_px(miny);
	y1 = ceil_px(maxy);
	y0 = y0 < c.y0 ? c.y0 : y0;
	y1 = y1 > c.y1 ? c.y1 : y1;
	if (y0 >= y1 || ceil_px(minx) >= c.x1 || ceil_px(maxx) <= c.x0)
		return;
	quads_drawn += !strip_replay;

	/* screen -> texel: affine from the edges v0->v1 and v0->v3 */
	e1x = q[1].x - q[0].x; e1y = q[1].y - q[0].y;
	e2x = q[3].x - q[0].x; e2y = q[3].y - q[0].y;
	if (e1y == 0 && e2x == 0 && e1x && e2y) {		/* axis-aligned */
		dudx = slope((int64_t)q[1].u - q[0].u, e1x);
		dvdx = slope((int64_t)q[1].v - q[0].v, e1x);
		dudy = slope((int64_t)q[3].u - q[0].u, e2y);
		dvdy = slope((int64_t)q[3].v - q[0].v, e2y);
	} else if (e1x == 0 && e2y == 0 && e1y && e2x) {	/* axis-aligned, turned 90 degrees */
		dudy = (int32_t)(((int64_t)(q[1].u - q[0].u) << 16) / e1y);
		dvdy = (int32_t)(((int64_t)(q[1].v - q[0].v) << 16) / e1y);
		dudx = (int32_t)(((int64_t)(q[3].u - q[0].u) << 16) / e2x);
		dvdx = (int32_t)(((int64_t)(q[3].v - q[0].v) << 16) / e2x);
	} else {
		int64_t du1 = q[1].u - q[0].u, dv1 = q[1].v - q[0].v, du2 = q[3].u - q[0].u, dv2 = q[3].v - q[0].v;

		e1x >>= 8; e1y >>= 8; e2x >>= 8; e2y >>= 8;	/* 24.8: products stay in 64 bits */
		det = e1x * e2y - e1y * e2x;
		if (det == 0)
			return;
		dudx = (int32_t)(((du1 * e2y - du2 * e1y) << 8) / det);
		dudy = (int32_t)(((du2 * e1x - du1 * e2x) << 8) / det);
		dvdx = (int32_t)(((dv1 * e2y - dv2 * e1y) << 8) / det);
		dvdy = (int32_t)(((dv2 * e1x - dv1 * e2x) << 8) / det);
	}

	{
		/* texel position at the centre of pixel (0, y0); then stepped: +dudy per row, x*dudx */
		int64_t px = 0x8000 - (int64_t)q[0].x, py = ((int64_t)y0 << 16) + 0x8000 - q[0].y;
		int32_t ub = q[0].u + (int32_t)((px * dudx + py * dudy) >> 16);
		int32_t vb = q[0].v + (int32_t)((px * dvdx + py * dvdy) >> 16);
		int rect = (e1y == 0 && e2x == 0) || (e1x == 0 && e2y == 0);
		struct { int32_t ya, yb, xa, dx; } ed[4];
		int ne = 0;

		if (rect) {			/* the common case: the same columns on every row */
			int x0 = ceil_px(minx), x1 = ceil_px(maxx);

			x0 = x0 < c.x0 ? c.x0 : x0;
			x1 = x1 > c.x1 ? c.x1 : x1;
			if (x0 >= x1)
				return;
			px_mode[D.mode] += (int64_t)(x1 - x0) * (y1 - y0);
			if (D.t)
				px_tex[(D.t - texs) & 4095] += (int64_t)(x1 - x0) * (y1 - y0);
			/* 1x1 texture added (light blending: SPD's flash of the whole screen when the hero
			 * is hit, ~40 frames): the sum per channel from a table, add565() in advance */
			if (D.t && D.t->w == 1 && D.t->h == 1 && D.t->px && D.mode == MODE_LIGHT) {
				uint32_t tc = colorize(D.px0);
				unsigned a = tc >> 24, aa = a + (a >> 7);
				int ar = (int)((tc & 255) * aa >> 8), ag = (int)((tc >> 8 & 255) * aa >> 8), ab = (int)((tc >> 16 & 255) * aa >> 8);
				uint16_t lr[32], lg[64], lb[32];

				if (!a)
					return;
				for (i = 0; i < 32; i++) {
					int r = i * 8 + ar, b = i * 8 + ab;

					lr[i] = (uint16_t)(((r > 255 ? 255 : r) >> 3) << 11);
					lb[i] = (uint16_t)((b > 255 ? 255 : b) >> 3);
				}
				for (i = 0; i < 64; i++) {
					int g = i * 4 + ag;

					lg[i] = (uint16_t)(((g > 255 ? 255 : g) >> 2) << 5);
				}
				for (y = y0; y < y1; y++) {
					uint16_t *d = ls_target + (size_t)y * ls_tw + x0;
					int n = x1 - x0;

					if (y + 1 < y1) {
						LS_PREFETCH(d + ls_tw);
						LS_PREFETCH(d + ls_tw + n - 1);
					}
					for (; n > 0; n--, d++) {
						unsigned p = *d;

						*d = (uint16_t)(lr[p >> 11] | lg[(p >> 5) & 63] | lb[p & 31]);
					}
				}
				return;
			}
			/* 1x1 solid texture (ColorBlock, UI panels, shadows, fog): fill directly
			 * without per-pixel UV stepping or texture fetches. */
			if (D.t && D.t->w == 1 && D.t->h == 1 && D.t->px &&
			    (D.mode == MODE_PLAIN || D.mode == MODE_ALPHA || D.mode == MODE_GRAY ||
			     D.mode == MODE_COLOR || D.mode == MODE_OPAQUE || D.mode == MODE_OPAQUE_COLOR)) {
				uint32_t tc = (D.mode == MODE_COLOR || D.mode == MODE_OPAQUE_COLOR) ? colorize(D.px0) : D.px0;
				unsigned a = (D.mode == MODE_OPAQUE || D.mode == MODE_OPAQUE_COLOR) ? 255u :
					     (D.mode == MODE_ALPHA || D.mode == MODE_GRAY) ? (((tc >> 24) * D.am) >> 8) : (tc >> 24);
				uint16_t s565 = to565(tc);
				if (D.mode == MODE_GRAY) {
					uint32_t ss = ((s565 | (uint32_t)s565 << 16) & FAST_MASK) * D.gm >> 5 & FAST_MASK;
					s565 = (uint16_t)(ss | ss >> 16);
				}
				if (a <= 3)
					return;
				if (a >= 252) {
					uint32_t c32 = (uint32_t)s565 | ((uint32_t)s565 << 16);
					for (y = y0; y < y1; y++) {
						uint16_t *d = ls_target + (size_t)y * ls_tw;
						int x = x0;
						if ((x & 1) && x < x1) d[x++] = s565;
						uint32_t *d32 = (uint32_t *)(d + x);
						int n2 = (x1 - x) >> 1;
						for (; n2 > 0; n2--) *d32++ = c32;
						if ((x1 - x) & 1) d[x1 - 1] = s565;
					}
				} else {
					uint32_t ss = (s565 | (uint32_t)s565 << 16) & FAST_MASK;
					uint32_t a5 = (a + 4) >> 3;
					if (!a5) return;
					for (y = y0; y < y1; y++) {
						uint16_t *d = ls_target + (size_t)y * ls_tw + x0;
						int n = x1 - x0;
						for (; n > 0; n--, d++) {
							uint32_t dd = (*d | (uint32_t)*d << 16) & FAST_MASK;
							dd = (dd + (((ss - dd) * a5) >> 5)) & FAST_MASK;
							*d = (uint16_t)(dd | dd >> 16);
						}
					}
				}
				return;
			}
			if (D.mode != MODE_SOLID && dudy == 0 && dvdx == 0) {
				/* not turned: every row starts at the same u and stays in one texel row, so
				 * the span function and "inside the texture" are decided once per quad, not
				 * per row (a tile is a quad of its own: ~10 000 rows per frame) */
				const struct tex *t = D.t;
				span_fn fn;
				int32_t u0 = ub + x0 * dudx, ue = u0 + dudx * (x1 - x0 - 1);
				int u_in;
				uint16_t *d;

				if (!t->px)
					return;
				fn = (t->fast ? fspan_fns : span_fns)[D.mode];
				u_in = u0 >= 0 && ue >= 0 && (u0 >> 16) < t->w && (ue >> 16) < t->w;
				if (u_in && t->fast && t->blk && D.mode <= MODE_GRAY) {
					/* the texel rectangle of the quad, when it lies inside the texture: all
					 * its blocks empty -> nothing to draw; all opaque -> no alpha test */
					int32_t ve = vb + dvdy * (y1 - y0 - 1);

					if (vb >= 0 && ve >= 0 && (vb >> 16) < t->h && (ve >> 16) < t->h) {
						int bx0 = (u0 < ue ? u0 : ue) >> (16 + BLK_SHIFT), bx1 = (u0 < ue ? ue : u0) >> (16 + BLK_SHIFT);
						int by0 = (vb < ve ? vb : ve) >> (16 + BLK_SHIFT), by1 = (vb < ve ? ve : vb) >> (16 + BLK_SHIFT);
						int bx, by, all = BLK_EMPTY | BLK_OPAQUE;

						for (by = by0; by <= by1 && all; by++)
							for (bx = bx0; bx <= bx1; bx++)
								all &= t->blk[by * t->blk_w + bx];
						if (all & BLK_EMPTY)
							return;
						if ((all & BLK_OPAQUE) && D.mode == MODE_PLAIN)
							fn = fspan_opaque;
					}
				}
				d = ls_target + (size_t)y0 * ls_tw + x0;
				if (dudx == 0x10000 && u_in && (fn == fspan_plain || fn == fspan_opaque)) {
					/* texels 1:1 (the tiles of the level, most rows of a frame): the row
					 * loops of fspan_plain/fspan_opaque here, without a call per row */
					const int n = x1 - x0, opaque = fn == fspan_opaque;
					const uint32_t *col = t->fast + (u0 >> 16);

					for (y = y0; y < y1; y++, vb += dvdy, d += ls_tw) {
						const uint32_t *s = col + (size_t)(vb >> 16) * t->w;
						uint16_t *p = d;
						int k = n;

						if (y + 1 < y1)
							pref_row(d + ls_tw, n, t, u_in, u0, (vb + dvdy) >> 16);
						if (vb < 0 || (vb >> 16) >= t->h) {
							fn(d, n, t, u0, vb, dudx, 0, 0);
							continue;
						}
						if (opaque) {
							for (; k >= 4; k -= 4, p += 4, s += 4) {
								fpx_opaque(p, s[0]); fpx_opaque(p + 1, s[1]);
								fpx_opaque(p + 2, s[2]); fpx_opaque(p + 3, s[3]);
							}
							for (; k > 0; k--, p++, s++)
								fpx_opaque(p, *s);
						} else {
							for (; k >= 4; k -= 4, p += 4, s += 4) {
								fpx_plain(p, s[0]); fpx_plain(p + 1, s[1]);
								fpx_plain(p + 2, s[2]); fpx_plain(p + 3, s[3]);
							}
							for (; k > 0; k--, p++, s++)
								fpx_plain(p, *s);
						}
					}
					return;
				}
				for (y = y0; y < y1; y++, vb += dvdy, d += ls_tw) {
					if (y + 1 < y1)
						pref_row(d + ls_tw, x1 - x0, t, u_in, u0, (vb + dvdy) >> 16);
					fn(d, x1 - x0, t, u0, vb, dudx, 0, u_in && vb >= 0 && (vb >> 16) < t->h);
				}
				return;
			}
			for (y = y0; y < y1; y++, ub += dudy, vb += dvdy) {
				if (D.mode == MODE_SOLID)
					span_solid(y, x0, x1);
				else
					span(y, x0, x1, ub + x0 * dudx, vb + x0 * dvdx, dudx, dvdx);
			}
			return;
		}
		/* turned: the four edges' slopes once, the row's extent from them */
		for (i = 0; i < 4; i++) {
			const struct vtx *a = &q[i], *b = &q[(i + 1) & 3];

			if (a->y == b->y)
				continue;
			if (a->y < b->y) {
				ed[ne].ya = a->y; ed[ne].yb = b->y; ed[ne].xa = a->x;
				ed[ne].dx = (int32_t)(((int64_t)(b->x - a->x) << 16) / (b->y - a->y));
			} else {
				ed[ne].ya = b->y; ed[ne].yb = a->y; ed[ne].xa = b->x;
				ed[ne].dx = (int32_t)(((int64_t)(a->x - b->x) << 16) / (a->y - b->y));
			}
			ne++;
		}
		for (y = y0; y < y1; y++, ub += dudy, vb += dvdy) {
			int32_t cy = (y << 16) + 0x8000, xl = 0x7FFFFFFF, xr = (int32_t)0x80000000;
			int x0, x1;

			for (i = 0; i < ne; i++) {
				int32_t xi;

				if (cy < ed[i].ya || cy >= ed[i].yb)
					continue;
				xi = ed[i].xa + (int32_t)(((int64_t)(cy - ed[i].ya) * ed[i].dx) >> 16);
				xl = xi < xl ? xi : xl;
				xr = xi > xr ? xi : xr;
			}
			if (xl > xr)
				continue;
			x0 = ceil_px(xl);
			x1 = ceil_px(xr);
			x0 = x0 < c.x0 ? c.x0 : x0;
			x1 = x1 > c.x1 ? c.x1 : x1;
			if (x0 >= x1)
				continue;
			px_mode[D.mode] += x1 - x0;
			if (D.t)
				px_tex[(D.t - texs) & 4095] += x1 - x0;
			if (D.mode == MODE_SOLID)
				span_solid(y, x0, x1);
			else
				span(y, x0, x1, ub + x0 * dudx, vb + x0 * dvdx, dudx, dvdx);
		}
	}
}

/*########################################################################################################################*
*--------------------------------------------------------Drawing---------------------------------------------------------*
*#########################################################################################################################*/
/* a float that is +0 or -0 (integer test: a soft-float compare is a library call) */
static inline int fzero(float f) { return !(fbits(f) & 0x7FFFFFFFu); }

static int setup_draw(void)
{
	const float *cam = mat[U_CAMERA], *mod = mat[U_MODEL];
	/* what depends only on the viewport and the target, computed again only when they change
	 * (soft-float: ~230 instructions per multiplication or addition here) */
	static int k_vw = -1, k_vh, k_vx, k_vy, k_ts, k_th;
	static float hw, hh, vxs, vys, thf;
	float m0, m1, m4, m5, m12, m13;
	int i;

	if (vp_w != k_vw || vp_h != k_vh || vp_x != k_vx || vp_y != k_vy || ls_tscale != k_ts || ls_th != k_th) {
		float sc = 1.f / (float)ls_tscale;	/* the viewport is in game pixels, the target smaller */

		k_vw = vp_w; k_vh = vp_h; k_vx = vp_x; k_vy = vp_y; k_ts = ls_tscale; k_th = ls_th;
		hw = (float)vp_w * 0.5f * sc;
		hh = (float)vp_h * 0.5f * sc;
		vxs = (float)vp_x * sc;
		vys = (float)vp_y * sc;
		thf = (float)ls_th;
	}
	/* M = camera * model (column-major), only the 2D affine part; w is 1 (orthographic) */
	if (program == PROG_BATCH) {		/* SpriteBatch: projection only */
		m0 = cam[0]; m1 = cam[1]; m4 = cam[4]; m5 = cam[5]; m12 = cam[12]; m13 = cam[13];
	} else if (fzero(cam[1]) && fzero(cam[4]) && fzero(mod[1]) && fzero(mod[4])) {
		/* neither turned nor sheared (nearly every draw): the products that are zero are left
		 * out. x + 0 is x; where a sum is zero itself only its sign could differ, and such a
		 * value only reaches fx() (no sign) or an addition of 1 */
		D.ax = fx(hw * (cam[0] * mod[0]));
		D.cx = 0;
		D.tx = fx(hw * ((cam[0] * mod[12] + cam[12]) + 1.f) + vxs);
		D.ay = 0;
		D.cy = fx(-hh * (cam[5] * mod[5]));
		D.ty = fx(thf - (hh * ((cam[5] * mod[13] + cam[13]) + 1.f) + vys));
		D.axis_aligned = 1;
		goto mapped;
	} else {
		m0 = cam[0] * mod[0] + cam[4] * mod[1];
		m1 = cam[1] * mod[0] + cam[5] * mod[1];
		m4 = cam[0] * mod[4] + cam[4] * mod[5];
		m5 = cam[1] * mod[4] + cam[5] * mod[5];
		m12 = cam[0] * mod[12] + cam[4] * mod[13] + cam[12];
		m13 = cam[1] * mod[12] + cam[5] * mod[13] + cam[13];
	}
	/* clip -> target pixels (y down) */
	D.ax = fx(hw * m0);
	D.cx = fx(hw * m4);
	D.tx = fx(hw * (m12 + 1.f) + vxs);
	D.ay = fx(-hh * m1);
	D.cy = fx(-hh * m5);
	D.ty = fx(thf - (hh * (m13 + 1.f) + vys));
	D.axis_aligned = D.cx == 0 && D.ay == 0;
mapped:

	D.t = cur_tex && texs[cur_tex].px ? &texs[cur_tex] : NULL;
	if (D.t && (!D.t->fast || D.t->fast_stale))
		tex_fast(D.t);
	D.px0 = D.t && D.t->w == 1 && D.t->h == 1 ? D.t->px[0] : 0;
	D.clip = clip_rect();
	CL.ok = 0;
	if (D.clip.x0 >= D.clip.x1 || D.clip.y0 >= D.clip.y1)
		return 0;
	if (program == PROG_NOOSA) {
		for (i = 0; i < 4; i++) {
			D.cm[i] = fx(col_m[i]) >> 8;
			D.ca[i] = (fx(col_a[i]) * 255) >> 16;
		}
	} else {
		for (i = 0; i < 4; i++) {
			D.cm[i] = 256;
			D.ca[i] = 0;
		}
	}
	{
		int rgb_id = D.cm[0] == 256 && D.cm[1] == 256 && D.cm[2] == 256 && !D.ca[0] && !D.ca[1] && !D.ca[2];

		if (!blend_on)
			D.mode = rgb_id ? MODE_OPAQUE : MODE_OPAQUE_COLOR;
		else if (blend_light)
			D.mode = MODE_LIGHT;
		else if (rgb_id && !D.ca[3] && D.cm[3] >= 256)
			D.mode = MODE_PLAIN;
		else if (rgb_id && !D.ca[3])
			D.mode = MODE_ALPHA;
		else if (D.cm[0] == D.cm[1] && D.cm[1] == D.cm[2] && D.cm[0] >= 0 && D.cm[0] <= 256 &&
			 !D.ca[0] && !D.ca[1] && !D.ca[2] && !D.ca[3]) {
			D.mode = MODE_GRAY;
			D.gm = (unsigned)(D.cm[0] + 4) >> 3;
		} else
			D.mode = MODE_COLOR;
		D.am = D.cm[3] < 0 ? 0 : D.cm[3] > 256 ? 256 : (unsigned)D.cm[3];
	}
	if (!D.t) {
		if (D.mode == MODE_LIGHT)
			return 0;
		D.mode = MODE_SOLID;
	}
	/* fully transparent: nothing to draw */
	if (D.mode != MODE_OPAQUE && D.mode != MODE_OPAQUE_COLOR && D.cm[3] <= 0 && D.ca[3] <= 0)
		return 0;
	return 1;
}

/*########################################################################################################################*
*-------------------------------------------------The world target in strips--------------------------------------------*
*#########################################################################################################################*/
/* The world target (320x180 RGB565, 113 KiB) is 3.5 times the 32 KiB D-cache, and a dungeon frame
 * goes over it five times and more (clear, water, floor, walls, sprites, fog of war): each pass
 * fetched its lines from DRAM again and wrote them back (cache model, fight: ~6 000 demand misses
 * and ~15 000 prefetched lines per frame on it). So while the frame is on the world target, a
 * draw call's quads are only transformed and culled, and kept in one bin per band of strip_h rows
 * (a quad over two bands in both); clears too. At the move to the UI target (ls_target_hi), or
 * before anything that needs the pixels or changes what a kept draw reads (a texture), the bins
 * are drawn band by band, and each band is doubled into the UI target while it is still in the
 * cache. Every pixel goes through the same operations in the same order as before, so the
 * pictures are identical (raster_quad computes a row's texels from the quad's corners, not by
 * stepping from its first row; its empty/opaque block test only skips texels that draw nothing
 * or picks a loop with the same result).
 * Kept: draws with a fast texture copy or none. What they read is copied (state, corners, a 1x1
 * texel) or changes only through sgl_tex_*, which draw the bins first when a kept draw uses that
 * texture. Not covered: a pixmap's pixels rewritten in place by the game without a texture
 * upload; colour and light modes read those (RGBA) at the band, not at the draw call.
 * Cost (fight, QEMU): +2.4 % instructions for binning (~160 per quad) and the bands; demand misses
 * -19 %, prefetched lines -24 %, write-backs -27 %. LUXSPD_STRIP=rows (0: off; 16/32/48 measured:
 * 16 least traffic, 48 fewest demand misses). */
struct srec { struct dstate d; int tid; };	/* a kept draw call's state */
struct sbin { struct vtx *q; int n, cap; };	/* a band's entries, 4 vertices (64 bytes) each */
/* entry: a quad (q[2].u = its srec, q[2].v = 0) or a clear (q[2].v = 1: rows q[0].y..q[1].y-1,
 * columns q[0].x..q[1].x-1, colour q[0].u) */
static int strip_h = -1;			/* rows per band, 0: off */
static int sphase = -1;				/* band k: rows k * strip_h - sphase ..., -1: not chosen yet */
static uint8_t sband[1024];			/* row -> its band */
static struct sbin *sbins;
static int nsbins;
static struct srec *srecs;
static int nsrecs, capsrecs, cur_srec = -1;
static struct clip sclr[4];			/* clears before the first kept quad: each band starts with them */
static uint16_t sclr_c[4];
static int nsclr;
static uint32_t sbatch = 1;			/* struct tex .pend of the textures kept draws read */
static int skept;				/* entries in the bins and sclr */
static int squads;				/* quads kept (statistics) */
static int strip_draw;				/* the current draw call is kept */

static int strips(void)
{
	if (strip_h < 0) {
		const char *s = getenv("LUXSPD_STRIP");

		strip_h = s ? atoi(s) : STRIP_ROWS;
		strip_h = strip_h <= 0 ? 0 : strip_h < 8 ? 8 : strip_h;	/* (bands fit sband[]) */
	}
	return strip_h;
}

/* the bands' edges on the rows edge + k * strip_h: chosen at the first quad kept, from its top. The
 * level's tiles (four in five quads kept in a fight) are all 16 rows high on one grid, and so
 * with strip_h a multiple of 16 they do not straddle two bands (raster_quad's set-up twice) */
static void strip_phase(int edge)
{
	int y, n = ls_th < (int)sizeof(sband) ? ls_th : (int)sizeof(sband);

	sphase = ((-edge) % strip_h + strip_h) % strip_h;
	for (y = 0; y < n; y++)
		sband[y] = (uint8_t)((y + sphase) / strip_h);
}

/* room for one more entry in band s */
static int bin_grow(int s)
{
	struct sbin *b;

	if (s >= nsbins) {
		struct sbin *n = realloc(sbins, sizeof(*sbins) * (size_t)(s + 1));

		if (!n)
			return 0;
		memset(n + nsbins, 0, sizeof(*n) * (size_t)(s + 1 - nsbins));
		sbins = n;
		nsbins = s + 1;
	}
	b = &sbins[s];
	if (b->n == b->cap) {			/* 32-byte aligned: an entry is two whole lines */
		int cap = b->cap ? b->cap * 2 : 64;
		struct vtx *n;

		if (posix_memalign((void **)&n, 32, (size_t)cap * 4 * sizeof(*n)))
			return 0;
		if (b->n)
			memcpy(n, b->q, (size_t)b->n * 4 * sizeof(*n));
		free(b->q);
		b->q = n;
		b->cap = cap;
	}
	return 1;
}

static inline int bin_room(int s)
{
	return (s < nsbins && sbins[s].n < sbins[s].cap) || bin_grow(s);
}

/* the next entry of band s (bin_room first): its two lines claimed, not read */
static struct vtx *bin_next(int s)
{
	struct vtx *e = sbins[s].q + (size_t)sbins[s].n++ * 4;

	LS_PREPARE_FOR_STORE(e);
	LS_PREPARE_FOR_STORE(e + 2);
	skept++;
	return e;
}

/* keep quad q of the current draw call, its corners within minx..maxx, miny..maxy (raster_quad's
 * rejection); 0: no memory */
static int bin_quad(const struct vtx *q, int32_t minx, int32_t maxx, int32_t miny, int32_t maxy)
{
	const struct clip c = D.clip;
	int y0, y1, s, s0, s1;

	y0 = ceil_px(miny);
	y1 = ceil_px(maxy);
	if (sphase < 0)
		strip_phase(y0);
	y0 = y0 < c.y0 ? c.y0 : y0;
	y1 = y1 > c.y1 ? c.y1 : y1;
	if (y0 >= y1 || ceil_px(minx) >= c.x1 || ceil_px(maxx) <= c.x0)
		return 1;
	if (y1 > (int)sizeof(sband))
		return 0;
	s0 = sband[y0];
	s1 = sband[y1 - 1];
	for (s = s0; s <= s1; s++)
		if (!bin_room(s))
			return 0;
	if (cur_srec < 0) {
		if (nsrecs == capsrecs) {
			struct srec *n = realloc(srecs, sizeof(*srecs) * (size_t)(capsrecs ? capsrecs * 2 : 64));

			if (!n)
				return 0;
			srecs = n;
			capsrecs = capsrecs ? capsrecs * 2 : 64;
		}
		srecs[nsrecs].d = D;
		srecs[nsrecs].tid = D.t ? (int)(D.t - texs) : 0;
		if (D.t)
			D.t->pend = sbatch;
		cur_srec = nsrecs++;
	}
	squads++;
	for (s = s0; s <= s1; s++) {
		struct vtx *e = bin_next(s);

		e[0] = q[0];
		e[1] = q[1];
		e[2].x = q[2].x;
		e[2].y = q[2].y;
		e[2].u = cur_srec;
		e[2].v = 0;
		e[3] = q[3];
	}
	return 1;
}

/* a clear of the world target, kept: 1 */
static int strip_keep_clear(struct clip c, uint16_t color)
{
	int s;

	if (!ls_ui_pending || !strips() || c.y1 > (int)sizeof(sband))
		return 0;
	if (sphase < 0 && nsclr < 4) {		/* (the frame's clear: before any quad) */
		sclr[nsclr] = c;
		sclr_c[nsclr++] = color;
		skept++;
		return 1;
	}
	if (sphase < 0)
		strip_phase(0);
	for (s = sband[c.y0]; s <= sband[c.y1 - 1]; s++)
		if (!bin_room(s)) {
			ls_gl_flush(NULL);
			return 0;
		}
	for (s = sband[c.y0]; s <= sband[c.y1 - 1]; s++) {
		struct vtx *e = bin_next(s);

		e[0].x = c.x0; e[0].y = c.y0; e[0].u = color;
		e[1].x = c.x1; e[1].y = c.y1;
		e[2].u = -1;
		e[2].v = 1;
	}
	return 1;
}

static void clear_rows(int x0, int x1, int y0, int y1, uint16_t color)
{
	for (; y0 < y1; y0++)
		fill_span(ls_target + (size_t)y0 * ls_tw + x0, x1 - x0, color);
}

/* band s (rows y0..y1-1): the clears before the first quad, then its entries in order */
static void bin_draw(int s, int y0, int y1)
{
	const struct vtx *e, *end;
	int cur = -1, k;

	for (k = 0; k < nsclr; k++)
		clear_rows(sclr[k].x0, sclr[k].x1, sclr[k].y0 > y0 ? sclr[k].y0 : y0, sclr[k].y1 < y1 ? sclr[k].y1 : y1, sclr_c[k]);
	if (s >= nsbins)
		return;
	for (e = sbins[s].q, end = e + (size_t)sbins[s].n * 4; e < end; e += 4) {
		if (e + 8 < end) {			/* the entry after the next */
			LS_PREFETCH(e + 8);
			LS_PREFETCH(e + 10);
		}		if (e[2].v) {
			clear_rows(e[0].x, e[1].x, e[0].y > y0 ? e[0].y : y0, e[1].y < y1 ? e[1].y : y1, (uint16_t)e[0].u);
			continue;
		}
		if (e[2].u != cur) {
			const struct srec *r = &srecs[cur = e[2].u];

			D = r->d;
			D.t = r->tid ? &texs[r->tid] : NULL;
			D.clip.y0 = D.clip.y0 > y0 ? D.clip.y0 : y0;
			D.clip.y1 = D.clip.y1 < y1 ? D.clip.y1 : y1;
			CL.ok = 0;
		}
		raster_quad(e);
	}
}

void ls_gl_flush(void (*done)(int y0, int y1))
{
	struct dstate keep;
	int s, y0, y1;

	if (!skept) {
		if (done)
			done(0, ls_th);
		return;
	}
	if (sphase < 0)
		sphase = 0;
	keep = D;
	strip_replay = 1;
	for (s = 0, y0 = 0; y0 < ls_th; s++, y0 = y1) {
		y1 = (s + 1) * strip_h - sphase;
		y1 = y1 < ls_th ? y1 : ls_th;
		bin_draw(s, y0, y1);
		if (done)
			done(y0, y1);
	}
	strip_replay = 0;
	quads_drawn += squads;
	squads = 0;
	for (s = 0; s < nsbins; s++)
		sbins[s].n = 0;
	nsrecs = 0;
	nsclr = 0;
	sphase = -1;
	cur_srec = -1;
	skept = 0;
	sbatch++;
	D = keep;
	CL.ok = 0;
}

/* texture t is about to change: kept draws that read it are drawn first */
static void strip_touch(const struct tex *t)
{
	if (skept && t->pend == sbatch)
		ls_gl_flush(NULL);
}

/* quad q of the current draw call: kept or drawn. corners2: q[0] and q[2] are opposite corners of
 * a rectangle on the axes (the bounds from two) */
static inline void emit_quad(const struct vtx *q, int corners2)
{
	if (strip_draw) {
		int32_t minx = q[0].x, maxx = q[0].x, miny = q[0].y, maxy = q[0].y;
		int i;

		for (i = 2; i < 4; i += corners2 ? 2 : 1) {
			minx = q[i].x < minx ? q[i].x : minx;
			maxx = q[i].x > maxx ? q[i].x : maxx;
			miny = q[i].y < miny ? q[i].y : miny;
			maxy = q[i].y > maxy ? q[i].y : maxy;
		}
		if (!corners2) {
			minx = q[1].x < minx ? q[1].x : minx;
			maxx = q[1].x > maxx ? q[1].x : maxx;
			miny = q[1].y < miny ? q[1].y : miny;
			maxy = q[1].y > maxy ? q[1].y : maxy;
		}
		if (bin_quad(q, minx, maxx, miny, maxy))
			return;
		strip_draw = 0;			/* no memory: everything kept so far, then this */
		ls_gl_flush(NULL);
	}
	raster_quad(q);
}

/* where an attribute's values are, resolved once per draw call (the compiler would reload
 * attrs[], bufs[] and D for every vertex otherwise: -fno-strict-aliasing) */
struct vsrc { const uint8_t *p; int stride, is_float; };

static void vsrc_init(struct vsrc *s, const struct attr *a)
{
	s->stride = a->stride;
	s->is_float = a->ptr != NULL;
	s->p = a->ptr ? a->ptr : a->buffer ? bufs[a->buffer].data + a->offset : NULL;
}

/* vertex k's pair (16.16; texture coordinates still normalised) */
static inline void vsrc_get(const struct vsrc *s, int k, int32_t *x, int32_t *y)
{
	const uint8_t *b;

	if (!s->p) {
		*x = *y = 0;
		return;
	}
	b = s->p + (size_t)k * s->stride;
	if (s->is_float) {
		*x = f2x(((const uint32_t *)b)[0]);
		*y = f2x(((const uint32_t *)b)[1]);
	} else {
		*x = ((const int32_t *)b)[0];
		*y = ((const int32_t *)b)[1];
	}
}

/* the draw call's affine map (object 16.16 -> screen 16.16), in locals */
struct xf { int32_t ax, cx, tx, ay, cy, ty; };

static inline void xform(const struct xf *m, struct vtx *o, int32_t x, int32_t y)
{
	o->x = (int32_t)(((int64_t)m->ax * x + (int64_t)m->cx * y) >> 16) + m->tx;
	o->y = (int32_t)(((int64_t)m->ay * x + (int64_t)m->cy * y) >> 16) + m->ty;
}

static int max_vertex(void)
{
	int n = 1 << 30, i;

	for (i = 0; i < 2; i++) {
		const struct attr *a = &attrs[i];

		if (!a->ptr && a->buffer) {
			int m = (bufs[a->buffer].size - a->offset - 8) / a->stride + 1;

			n = m < n ? m : n;
		}
	}
	return n;
}

/* The culling summary of vertex buffer b for positions at byte offset off, stride bytes apart
 * (struct qblk): made when first needed, its blocks redone where the buffer was written since.
 * Only blocks whose 64 vertices are all in the buffer. NULL: none. */
static const struct qblk *qsum(struct buf *b, int off, int stride, int *n)
{
	int nverts = b->size - off - 8 < 0 ? 0 : (b->size - off - 8) / stride + 1;
	int nb = nverts >> (QB_SHIFT + 2), b0, b1, k;

	if (!b->qb || b->qb_off != off || b->qb_stride != stride || b->qb_n != nb) {
		free(b->qb);
		b->qb = nb ? malloc((size_t)nb * sizeof(*b->qb)) : NULL;
		b->qb_n = b->qb ? nb : 0;
		b->qb_off = off;
		b->qb_stride = stride;
		b0 = 0;
		b1 = b->qb_n;
	} else if (b->dirty_lo < b->dirty_hi) {
		int v0 = (b->dirty_lo - off) / stride - 1, v1 = (b->dirty_hi - off) / stride + 1;

		b0 = v0 < 0 ? 0 : v0 >> (QB_SHIFT + 2);
		b1 = v1 < 0 ? 0 : (v1 >> (QB_SHIFT + 2)) + 1;
		b1 = b1 > b->qb_n ? b->qb_n : b1;
	} else {
		*n = b->qb_n;
		return b->qb;
	}
	b->dirty_lo = b->dirty_hi = 0;
	for (k = b0; k < b1; k++) {
		struct qblk *s = &b->qb[k];
		const uint8_t *v = b->data + off + (size_t)(k << (QB_SHIFT + 2)) * stride;
		int j;

		s->x0 = s->y0 = 0x7FFFFFFF;
		s->x1 = s->y1 = (int32_t)0x80000000;
		s->live = 0;
		/* the corners the culling looks at: vertices 4q and 4q + 2 */
		for (j = 0; j < QB_QUADS; j++, v += 4 * (size_t)stride) {
			const int32_t *a = (const int32_t *)(const void *)v, *c = (const int32_t *)(const void *)(v + 2 * (size_t)stride);

			if (a[1] == c[1] || a[0] == c[0])
				continue;
			s->live |= 1u << j;
			s->x0 = a[0] < s->x0 ? a[0] : s->x0;
			s->x0 = c[0] < s->x0 ? c[0] : s->x0;
			s->x1 = a[0] > s->x1 ? a[0] : s->x1;
			s->x1 = c[0] > s->x1 ? c[0] : s->x1;
			s->y0 = a[1] < s->y0 ? a[1] : s->y0;
			s->y0 = c[1] < s->y0 ? c[1] : s->y0;
			s->y1 = a[1] > s->y1 ? a[1] : s->y1;
			s->y1 = c[1] > s->y1 ? c[1] : s->y1;
		}
	}
	*n = b->qb_n;
	return b->qb;
}

/* object-space coordinate (16.16) that the affine map a*o + t puts at screen s (16.16) */
static int32_t inv_map(int64_t s, int32_t a, int32_t t)
{
	int64_t o = ((s - t) << 16) / a;

	return o > 0x7FFFFFFF ? 0x7FFFFFFF : o < -0x7FFFFFFF ? -0x7FFFFFFF : (int32_t)o;
}

/* qbase >= 0: idx is the standard quad order starting at quad qbase (struct buf std_quads) */
static void draw_quads(int count, const uint16_t *idx, int qbase)
{
	int i, nv = max_vertex();
	int32_t tw = D.t ? D.t->w : 1, th = D.t ? D.t->h : 1;
	/* scaled and moved but not turned or mirrored (tilemaps, nearly everything): the visible
	 * rectangle in object space, so that quads outside it are skipped untransformed */
	int ocull = D.axis_aligned && D.ax > 0 && D.cy > 0, aligned = D.axis_aligned;
	int32_t ox0 = 0, ox1 = 0, oy0 = 0, oy1 = 0;
	const struct xf m = { D.ax, D.cx, D.tx, D.ay, D.cy, D.ty };
	const int cx0 = D.clip.x0, cx1 = D.clip.x1, cy0 = D.clip.y0, cy1 = D.clip.y1;
	struct vsrc ps, ts;
	long culled = 0;

	vsrc_init(&ps, &attrs[0]);
	vsrc_init(&ts, &attrs[1]);
	if (ocull) {
		ox0 = inv_map(((int64_t)cx0 - 1) << 16, m.ax, m.tx);
		ox1 = inv_map(((int64_t)cx1 + 1) << 16, m.ax, m.tx);
		oy0 = inv_map(((int64_t)cy0 - 1) << 16, m.cy, m.ty);
		oy1 = inv_map(((int64_t)cy1 + 1) << 16, m.cy, m.ty);
	}
	/* the whole level's tilemaps come through here every frame (7 500 quads, 400 on screen): for
	 * quads from a vertex buffer, look at two opposite corners before anything else */
	const int32_t *fixed = ocull && !ps.is_float && ps.p ? (const int32_t *)(const void *)ps.p : NULL;
	const size_t fstride = (size_t)ps.stride / sizeof(int32_t);
	const struct qblk *qb = NULL;
	int qb_n = 0, qn = qbase;
	uint32_t live = ~0u;		/* the current block's quads that may be drawn */

	if (fixed && qbase >= 0 && attrs[0].buffer && ps.stride >= 8 && !(ps.stride & 3))
		qb = qsum(&bufs[attrs[0].buffer], attrs[0].offset, ps.stride, &qb_n);
	for (i = 0; i + 6 <= count; i += 6, qn++) {
		int k[4];
		struct vtx q[4];
		int32_t x, y, u, v, j;

		if (qb) {
			if (!(qn & (QB_QUADS - 1)) || !i) {
				int bi = qn >> QB_SHIFT;

				live = ~0u;
				if (bi < qb_n && (bi + 1) << (QB_SHIFT + 2) <= nv) {
					const struct qblk *s = &qb[bi];

					live = s->live;
					if (live && (s->y1 < oy0 || s->y0 > oy1 || s->x1 < ox0 || s->x0 > ox1))
						live = 0;	/* every quad in it would be culled below */
					if (!live && !(qn & (QB_QUADS - 1)) && i + 6 * QB_QUADS <= count) {
						culled += QB_QUADS;
						i += 6 * (QB_QUADS - 1);
						qn += QB_QUADS - 1;
						continue;
					}
				}
			}
			if (!(live >> (qn & (QB_QUADS - 1)) & 1)) {
				culled++;
				continue;
			}
			/* the standard order: no index to read; the next quad that may be drawn is
			 * fetched while this one is (its two corners' lines) */
			k[0] = 4 * qn; k[1] = k[0] + 1; k[2] = k[0] + 2; k[3] = k[0] + 3;
			{
				uint32_t rest = live >> (qn & (QB_QUADS - 1)) >> 1;

				if (rest) {
					int nq = qn + 1 + __builtin_ctz(rest);

					if (4 * nq + 2 < nv) {
						LS_PREFETCH(fixed + (size_t)(4 * nq) * fstride);
						LS_PREFETCH(fixed + (size_t)(4 * nq + 2) * fstride);
					}
				}
			}
		} else {
			k[0] = idx[i]; k[1] = idx[i + 1]; k[2] = idx[i + 2];
			k[3] = idx[i + 3] == idx[i] ? idx[i + 5] : idx[i + 4];
		}
		if (fixed && k[0] < nv && k[2] < nv && !(ps.stride & 3)) {
			const int32_t *a = fixed + k[0] * fstride, *b = fixed + k[2] * fstride;
			int32_t ya = a[1], yb = b[1], xa, xb;

			/* rows above or below the screen (two thirds of a level), and the empty cells of
			 * the sparse layers: a tilemap keeps a quad of size zero for every cell without a
			 * tile (5 000 of them per frame went through the transform to draw nothing) */
			if (ya == yb || (ya < yb ? yb : ya) < oy0 || (ya < yb ? ya : yb) > oy1) {
				culled++;
				continue;
			}
			xa = a[0];
			xb = b[0];
			if (xa == xb || (xa < xb ? xb : xa) < ox0 || (xa < xb ? xa : xb) > ox1) {
				culled++;
				continue;
			}
		}
		if (k[0] >= nv || k[1] >= nv || k[2] >= nv || k[3] >= nv)
			continue;
		if (ocull) {
			int32_t xa, ya, xb, yb;

			vsrc_get(&ps, k[0], &xa, &ya);
			vsrc_get(&ps, k[2], &xb, &yb);
			if ((xa < xb ? xb : xa) < ox0 || (xa < xb ? xa : xb) > ox1 ||
			    (ya < yb ? yb : ya) < oy0 || (ya < yb ? ya : yb) > oy1) {
				culled++;
				continue;
			}
			/* Axis-aligned: transform 2 corners once instead of 4, preserving winding. */
			{
				int32_t x1, y1;

				vsrc_get(&ps, k[1], &x1, &y1);
				q[0].x = (int32_t)(((int64_t)m.ax * xa) >> 16) + m.tx;
				q[0].y = (int32_t)(((int64_t)m.cy * ya) >> 16) + m.ty;
				q[2].x = (int32_t)(((int64_t)m.ax * xb) >> 16) + m.tx;
				q[2].y = (int32_t)(((int64_t)m.cy * yb) >> 16) + m.ty;
				if (x1 == xb && y1 == ya) {
					q[1].x = q[2].x; q[1].y = q[0].y;
					q[3].x = q[0].x; q[3].y = q[2].y;
				} else {
					q[1].x = q[0].x; q[1].y = q[2].y;
					q[3].x = q[2].x; q[3].y = q[0].y;
				}
			}
			for (j = 0; j < 4; j++) {
				vsrc_get(&ts, k[j], &u, &v);
				q[j].u = (int32_t)((int64_t)u * tw);
				q[j].v = (int32_t)((int64_t)v * th);
			}
			emit_quad(q, 1);
			continue;
		}
		/* opposite corners first: off-screen quads (most of a tilemap) end here */
		else if (aligned) {
			int32_t xa, ya, xb, yb;

			vsrc_get(&ps, k[0], &x, &y);
			xform(&m, &q[0], x, y);
			vsrc_get(&ps, k[2], &x, &y);
			xform(&m, &q[2], x, y);
			xa = q[0].x < q[2].x ? q[0].x : q[2].x;
			xb = q[0].x < q[2].x ? q[2].x : q[0].x;
			ya = q[0].y < q[2].y ? q[0].y : q[2].y;
			yb = q[0].y < q[2].y ? q[2].y : q[0].y;
			if (ceil_px(xb) <= cx0 || ceil_px(xa) >= cx1 || ceil_px(yb) <= cy0 || ceil_px(ya) >= cy1) {
				culled++;
				continue;
			}
		}
		for (j = 0; j < 4; j++) {
			vsrc_get(&ps, k[j], &x, &y);
			xform(&m, &q[j], x, y);
			vsrc_get(&ts, k[j], &u, &v);
			q[j].u = (int32_t)((int64_t)u * tw);	/* normalised 16.16 -> texels 16.16 */
			q[j].v = (int32_t)((int64_t)v * th);
		}
		emit_quad(q, 0);
	}
	quads_culled += culled;
}

/* The picture in two resolutions (ls_display.c, LUXSPD_UI): the world is drawn into the small
 * target; the first draw through a camera other than the world's (SPD's HUD, log, windows) or of
 * a font page, whatever comes first, moves the frame to the UI target (the small picture doubled)
 * and everything after it is drawn there. Order is kept: nothing goes back to the small target.
 * Font pages alone are not enough: the HUD's numbers (20/20) are BitmapText from a bitmap font
 * texture and came out garbled at the small size; the camera catches them. */
static int cam_ui;

void sgl_camera_ui(int32_t ui) { cam_ui = ui != 0; }

void sgl_tex_ui(int32_t id)
{
	if (id > 0 && id < ntex && texs[id].used)
		texs[id].ui = 1;
}

static void draw(int count, const uint16_t *idx, int qbase)
{
	draws++;
	if (ls_ui_pending && (cam_ui || (cur_tex && texs[cur_tex].ui)))
		ls_target_hi();
	if (!setup_draw())
		return;
	/* kept for the bands (world target, a fast texture copy or none), else drawn now after
	 * what is kept */
	strip_draw = ls_ui_pending && strips() && (!D.t || D.t->fast);
	if (!strip_draw && skept)
		ls_gl_flush(NULL);
	cur_srec = -1;
	draw_quads(count, idx, qbase);
}

void sgl_draw_elements(int32_t mode, int32_t count, int32_t type, void *indices)
{
	if (mode != GL_TRIANGLES || type != GL_UNSIGNED_SHORT) {
		if (!warned_mode++)
			fprintf(stderr, LS_NAME ": glDrawElements mode 0x%x type 0x%x not supported\n", mode, type);
		return;
	}
	if (!indices) {
		sgl_draw_elements_offset(mode, count, type, 0);
		return;
	}
	draw(count, indices, -1);
}

void sgl_draw_elements_offset(int32_t mode, int32_t count, int32_t type, int32_t offset)
{
	struct buf *b = bound_element ? &bufs[bound_element] : NULL;

	if (mode != GL_TRIANGLES || type != GL_UNSIGNED_SHORT || !b || !b->data || offset < 0)
		return;
	if (offset + count * 2 > b->size)
		count = (b->size - offset) / 2;
	draw(count, (const uint16_t *)(b->data + offset),
	     !(offset % 12) && offset / 12 + count / 6 <= b->std_quads ? offset / 12 : -1);
}

void sgl_draw_arrays(int32_t mode, int32_t first, int32_t count)
{
	static uint16_t idx[6];

	/* only what a quad as 4 vertices in a strip/fan can be */
	if (count != 4 || (mode != GL_TRIANGLE_FAN && mode != GL_TRIANGLE_STRIP)) {
		if (!warned_mode++)
			fprintf(stderr, LS_NAME ": glDrawArrays mode 0x%x count %d not supported\n", mode, count);
		return;
	}
	if (mode == GL_TRIANGLE_FAN) {
		idx[0] = (uint16_t)first; idx[1] = (uint16_t)(first + 1); idx[2] = (uint16_t)(first + 2);
		idx[3] = (uint16_t)first; idx[4] = (uint16_t)(first + 2); idx[5] = (uint16_t)(first + 3);
	} else {			/* strip 0 1 2 3 = quad 0 1 3 2 */
		idx[0] = (uint16_t)first; idx[1] = (uint16_t)(first + 1); idx[2] = (uint16_t)(first + 3);
		idx[3] = (uint16_t)first; idx[4] = (uint16_t)(first + 3); idx[5] = (uint16_t)(first + 2);
	}
	draw(6, idx, -1);
}

/* LUXSPD_GLSTATS=1: pixels per mode etc. per frame, printed every second by the benchmark */
void ls_gl_report(int32_t frames)
{
	static const char *const names[] = { "plain", "alpha", "gray", "color", "light", "opaque", "opaque-color", "solid" };
	int i;

	if (frames <= 0)
		return;
	fprintf(stderr, LS_NAME ": GL per frame: %ld draws, %ld quads drawn, %ld culled; pixels:",
		(long)(draws / frames), (long)(quads_drawn / frames), (long)(quads_culled / frames));
	for (i = 0; i < MODE_N; i++)
		fprintf(stderr, " %s %ld", names[i], (long)(px_mode[i] / frames));
	fprintf(stderr, "; textures %ld KiB + fast copies %ld KiB (pixel blocks %ld KiB)\n", tex_bytes / 1024,
		fast_bytes / 1024, pix_bytes / 1024);
	{	/* the five textures that cost most pixels */
		int k, best[5] = { 0 };

		for (k = 0; k < 5; k++) {
			int t, b = 0;

			for (t = 1; t < 4096 && t < ntex; t++) {
				int used = 0, j;

				for (j = 0; j < k; j++)
					used |= best[j] == t;
				if (!used && px_tex[t] > px_tex[b])
					b = t;
			}
			best[k] = b;
			if (b && px_tex[b])
				fprintf(stderr, LS_NAME ":   texture %d (%dx%d%s): %ld pixels\n", b, texs[b].w, texs[b].h,
					texs[b].linear ? ", linear" : "", (long)(px_tex[b] / frames));
		}
		memset(px_tex, 0, sizeof(px_tex));
	}
	draws = quads_drawn = quads_culled = 0;
	memset(px_mode, 0, sizeof(px_mode));
}
