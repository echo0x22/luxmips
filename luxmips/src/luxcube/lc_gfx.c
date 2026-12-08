/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcube renderer: a fixed-point software rasterizer as ClassiCube's graphics backend.
 *
 * The VF320's MIPS 74Kc has no FPU and the binary is soft-float, so every float operation is a
 * library call. ClassiCube's own software renderers interpolate in float per pixel (SoftGPU) or
 * do a 64-bit division per pixel (SoftFP). This one keeps the per-frame work integer-only:
 *
 *  - vertex buffers are converted from float to 16.16 fixed point once, when the game unlocks
 *    them (IEEE bits -> fixed by shifting; no float arithmetic at all), in place: the fixed
 *    layout has the same size as ClassiCube's vertex structs;
 *  - matrices are converted the same way; transform = 32x32->64 bit multiply-accumulate;
 *  - quads are clipped in homogeneous space only when needed: against the near plane and a
 *    guard band (6x the screen) that keeps all screen coordinates small enough for 32-bit
 *    edge arithmetic; anything entirely outside one frustum plane is dropped;
 *  - one reciprocal per vertex (32-bit hardware divide, normalised to 17 bits); screen
 *    positions in 28.4 sub-pixels;
 *  - each quad (or clipped polygon) is scan-converted as one convex polygon (top-left fill
 *    rule, pixel centres); 1/w, u/w, v/w are linear in screen space, with gradients from one
 *    reciprocal of the area per polygon;
 *  - depth buffer = interpolated 1/w (larger = nearer, test >=, i.e. LEQUAL);
 *  - perspective-correct texturing: exact u,v every 8 pixels, linear in between;
 *  - occlusion culling against a summary of the depth buffer (8x8 pixel tiles) skips groups of
 *    quads and polygons that would fail the depth test at every pixel (section "Occlusion
 *    culling").
 *
 * Semantics follow ClassiCube's SoftGPU backend (flat vertex colour per quad, colour = texel x
 * vertex colour, alpha test at 0x80, blend with source alpha, no fog, 2D drawn in pixel
 * coordinates without the matrices), plus vertical gradients for 2D rectangles. */
#define CC_DYNAMIC_VBS_ARE_STATIC
#define CC_SCRATCH_VBS_ARE_SHARED_DYNAMIC
#include "Core.h"
#if CC_GFX_BACKEND == LC_BACKEND
#define OVERRIDE_BEGEND2D_FUNCTIONS
#pragma GCC diagnostic ignored "-Wunused-function"	/* _GraphicsBase.h: mipmap helpers */
#include "_GraphicsBase.h"
#include "Errors.h"
#include "Window.h"
#include "luxcube.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* in-place fixed point layout of ClassiCube's vertex structs */
typedef struct { int32_t x, y, z; PackedCol c; } FxColoured;
typedef struct { int32_t x, y, z; PackedCol c; int32_t u, v; } FxTextured;
typedef char fx_coloured_size[sizeof(FxColoured) == SIZEOF_VERTEX_COLOURED ? 1 : -1];
typedef char fx_textured_size[sizeof(FxTextured) == SIZEOF_VERTEX_TEXTURED ? 1 : -1];

static cc_bool face_culling, col_write = true;
static struct Bitmap fb_bmp;
static BitmapCol *cbuf;
static int32_t *dbuf;
static int fb_w, fb_h;
static int sc_x0, sc_y0, sc_x1, sc_y1;		/* scissor, max exclusive */
static int32_t cx16, cy16, hw16, hh16;		/* viewport centre and half size, 28.4 */
static BitmapCol clear_col;
static void *gfx_vertices;
static GfxResourceID white_square;
static void zt_free(void);
static void zt_alloc(void);
static void zt_clear(int split);

static void Gfx_RestoreState(void)
{
	struct Bitmap bmp;
	BitmapCol pixels[1] = { BITMAPCOLOR_WHITE };

	InitDefaultResources();
	Bitmap_Init(bmp, 1, 1, pixels);
	white_square = Gfx_CreateTexture(&bmp, 0, false);
	Gfx_BindTexture(NULL);
}

static void Gfx_FreeState(void)
{
	FreeDefaultResources();
	Gfx_DeleteTexture(&white_square);
}

void Gfx_Create(void)
{
	Gfx.MaxTexWidth  = 4096;
	Gfx.MaxTexHeight = 4096;
	Gfx.Created      = true;
	Gfx.BackendType  = CC_GFX_BACKEND_SOFTGPU;
	/* minimal: no sky/clouds (the clear colour is the sky); max vertex size: the horizon and
	 * map sides come in 8-block quads instead of 2048-block ones, whose repeating texture
	 * coordinates would not fit 16.16 texels */
	Gfx.Limitations  = GFX_LIMIT_MINIMAL | GFX_LIMIT_MAX_VERTEX_SIZE;
}

static void DestroyBuffers(void)
{
	Window_FreeFramebuffer(&fb_bmp);
	Mem_Free(dbuf);
	dbuf = NULL;
	zt_free();
}

void Gfx_Free(void)
{
	lc_gfx_scpu_stop();
	Gfx_FreeState();
	DestroyBuffers();
}

/*########################################################################################################################*
*---------------------------------------------------------Fixed point-----------------------------------------------------*
*#########################################################################################################################*/
/* IEEE single -> fixed point with 'frac' fraction bits, truncating towards zero like a cast,
 * saturating; integer operations only. */
static CC_INLINE int32_t f2fx(const void *fp, int frac)
{
	uint32_t b, m;
	int e, sh;
	int32_t r;

	memcpy(&b, fp, 4);
	e = (int)((b >> 23) & 0xFF);
	if (!e)
		return 0;			/* zero, denormals */
	m = (b & 0x7FFFFF) | 0x800000;		/* value = m * 2^(e - 150) */
	sh = e - 150 + frac;
	if (sh >= 8)
		r = INT32_MAX;
	else if (sh >= 0)
		r = (int32_t)(m << sh);
	else if (sh > -25)
		r = (int32_t)(m >> -sh);
	else
		r = 0;
	return (b >> 31) ? -r : r;
}

static CC_INLINE int clz32(uint32_t x)
{
	return x ? __builtin_clz(x) : 32;
}

/* 2^40 / w for w > 0 (w in 16.16 -> 1/w in .24), ~17 significant bits, one 32-bit divide */
static CC_INLINE int32_t recip40(int32_t w)
{
	uint32_t uw = (uint32_t)w, q;
	int s = 16 - clz32(uw);			/* uw >> s lands in [2^15, 2^16) */

	if (s >= 0)
		q = 0xFFFFFFFFu / (uw >> s);	/* ~2^32 / (w / 2^s) */
	else
		q = 0xFFFFFFFFu / (uw << -s);
	s = 8 - s;				/* 2^40 / w = q * 2^(8 - s) */
	if (s >= 0)
		return s >= 15 ? INT32_MAX : (int32_t)(q << s) < 0 ? INT32_MAX : (int32_t)(q << s);
	return (int32_t)(q >> -s);
}

/* num * 16 / den for den > 0: one 17-bit reciprocal per polygon, a multiply per gradient */
typedef struct { uint32_t r; int sh; } Recip;

static CC_INLINE Recip recip_make(uint32_t den)
{
	Recip q;
	int s = clz32(den);			/* den << s has its top bit at 31 */

	q.r = 0xFFFFFFFFu / ((den << s) >> 16);	/* ~2^48 / (den * 2^s) */
	q.sh = 44 - s;				/* num * 16 / den = num * r >> (44 - s) */
	return q;
}

static CC_INLINE int32_t recip_apply(int64_t num, Recip q)
{
	int sh = q.sh;

	while (num >= ((int64_t)1 << 45) || num <= -((int64_t)1 << 45)) {	/* keep num * r below 2^63 */
		num >>= 2;
		sh -= 2;
	}
	if (sh < 0)
		return (int32_t)((num * (int64_t)q.r) << -sh);
	return (int32_t)((num * (int64_t)q.r) >> sh);
}

/*########################################################################################################################*
*-----------------------------------------------------------Textures------------------------------------------------------*
*#########################################################################################################################*/
typedef struct CCTexture {
	unsigned short width, height;
	BitmapCol pixels[];
} CCTexture;

static const BitmapCol *tex_px;
static int tex_w, tex_h, tex_wmask, tex_hmask;
/* (tex_cur: bound texture) */
static const CCTexture *tex_cur;

/* split rendering (section "Second CPU") */
static cc_bool scpu_on;
static int scpu_split;
static void scpu_end(void);
static void scpu_clear(GfxBuffers buffers);
static void scpu_forget(const CCTexture *tex, cc_bool deleted);
static void scpu_updated(const CCTexture *tex, int y, int h);
static void scpu_start(void);
static void scpu_layout(void);

void Gfx_BindTexture(GfxResourceID texId)
{
	CCTexture *tex = (CCTexture *)(texId ? texId : white_square);

	tex_cur = tex;
	tex_px = tex->pixels;
	tex_w = tex->width;
	tex_h = tex->height;
	tex_wmask = (1 << Math_ilog2(tex->width)) - 1;
	tex_hmask = (1 << Math_ilog2(tex->height)) - 1;
}

void Gfx_DeleteTexture(GfxResourceID *texId)
{
	if (*texId) {
		scpu_forget((const CCTexture *)*texId, true);
		Mem_Free(*texId);
	}
	*texId = NULL;
}

GfxResourceID Gfx_AllocTexture(struct Bitmap *bmp, int rowWidth, cc_uint8 flags, cc_bool mipmaps)
{
	CCTexture *tex = (CCTexture *)Mem_TryAlloc(2 + bmp->width * bmp->height, BITMAPCOLOR_SIZE);

	if (!tex)
		return NULL;
	tex->width = (unsigned short)bmp->width;
	tex->height = (unsigned short)bmp->height;
	CopyPixels(tex->pixels, bmp->width * BITMAPCOLOR_SIZE, bmp->scan0, rowWidth * BITMAPCOLOR_SIZE,
		   bmp->width, bmp->height);
	return tex;
}

void Gfx_UpdateTexture(GfxResourceID texId, int x, int y, struct Bitmap *part, int rowWidth, cc_bool mipmaps)
{
	CCTexture *tex = (CCTexture *)texId;

	CopyPixels(tex->pixels + x + y * tex->width, tex->width * BITMAPCOLOR_SIZE,
		   part->scan0, rowWidth * BITMAPCOLOR_SIZE, part->width, part->height);
	scpu_updated(tex, y, part->height);	/* the SCPU's copy follows */
}

void Gfx_EnableMipmaps(void)  { }
void Gfx_DisableMipmaps(void) { }

/*########################################################################################################################*
*------------------------------------------------------State management---------------------------------------------------*
*#########################################################################################################################*/
void Gfx_SetFog(cc_bool enabled)         { gfx_fogEnabled = enabled; }
static void SetFogColor(PackedCol color) { }
static void SetFogDensity(float value)   { }
static void SetFogEnd(float value)       { }
static void SetFogMode(FogFunc func)     { }

void Gfx_SetFaceCulling(cc_bool enabled) { face_culling = enabled; }
static void SetAlphaTest(cc_bool enabled)  { }
static void SetAlphaBlend(cc_bool enabled) { }
void Gfx_SetAlphaArgBlend(cc_bool enabled) { }
static void SetDepthTest(cc_bool enabled)  { }
static void SetDepthWrite(cc_bool enabled) { }

static void SetColorWrite(cc_bool r, cc_bool g, cc_bool b, cc_bool a)
{
	col_write = r || g || b || a;
}

void Gfx_DepthOnlyRendering(cc_bool depthOnly)
{
	DefaultDepthOnlyRendering(depthOnly);
}

/* Fill n words. On the 74Kc each whole 32-byte cache line is claimed with "pref 30"
 * (PrepareForStore) first, so the write-allocate does not read the old contents from DRAM
 * (what made luxcast's tile writer fast). Both buffers are 250 KB, cleared every frame. */
static void fill32(uint32_t *p, uint32_t v, int n)
{
	uint32_t *end = p + n;

#if defined __mips__ && __mips_isa_rev >= 1
	while (p < end && ((uintptr_t)p & 31))
		*p++ = v;
	for (; p + 8 <= end; p += 8) {
		LC_PREPARE_FOR_STORE(p);
		p[0] = v; p[1] = v; p[2] = v; p[3] = v;
		p[4] = v; p[5] = v; p[6] = v; p[7] = v;
	}
#endif
	while (p < end)
		*p++ = v;
}

/* n words; the source read ahead, destination lines claimed without being read */
static void copy_words(uint32_t *dst, const uint32_t *src, int n)
{
	uint32_t *end = dst + n;

#if defined __mips__ && __mips_isa_rev >= 1
	while (dst < end && ((uintptr_t)dst & 31))
		*dst++ = *src++;
	for (; dst + 8 <= end; dst += 8, src += 8) {
		LC_PREFETCH(src + 64);
		LC_PREPARE_FOR_STORE(dst);
		dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2]; dst[3] = src[3];
		dst[4] = src[4]; dst[5] = src[5]; dst[6] = src[6]; dst[7] = src[7];
	}
#endif
	while (dst < end)
		*dst++ = *src++;
}

void Gfx_ClearBuffers(GfxBuffers buffers)
{
	int n = fb_w * fb_h;

	PROF_T(t0);

	if (buffers == (GFX_BUFFER_COLOR | GFX_BUFFER_DEPTH))
		lc_mark(LC_MARK_RENDER);	/* the frame's drawing starts: update is done */
	if (scpu_on) {
		scpu_clear(buffers);		/* the SCPU's rows, in order with its polygons */
		if (scpu_on) n = fb_w * scpu_split;
	}
	if (buffers & GFX_BUFFER_COLOR)
		fill32(cbuf, clear_col, n);
	if (buffers & GFX_BUFFER_DEPTH) {
		fill32((uint32_t *)dbuf, 0, n);	/* 1/w = 0: infinitely far */
		zt_clear(n / fb_w);
	}
	PROF_ADD(LC_P_CLEAR, t0);
}

void Gfx_ClearColor(PackedCol color)
{
	clear_col = BitmapCol_Make(PackedCol_R(color), PackedCol_G(color), PackedCol_B(color), 255);
}

/*########################################################################################################################*
*-------------------------------------------------------Index buffers-----------------------------------------------------*
*#########################################################################################################################*/
GfxResourceID Gfx_CreateIb2(int count, Gfx_FillIBFunc fillFunc, void *obj) { return (void *)1; }
void Gfx_BindIb(GfxResourceID ib) { }
void Gfx_DeleteIb(GfxResourceID *ib) { }

/*########################################################################################################################*
*-------------------------------------------------------Vertex buffers----------------------------------------------------*
*#########################################################################################################################*/
static VertexFormat lock_fmt;
static int lock_count;

/* Every vertex buffer we allocate carries a header and, after the vertices, a bounding box for
 * each group of CLQ quads (chunk meshes are built in spatial order, so a group is compact).
 * Drawing tests a group's box against the frustum first and skips the whole group when it is
 * clearly outside one plane - most of the quads of a partly visible chunk are. The scratch VB
 * of _GraphicsBase.h is a plain allocation: no header, no boxes. */
#ifndef CLQ
#define CLQ		16
#endif
#define VB_MAGIC	0x4C434256u	/* "LCBV" */
struct vb_box { int32_t mn[3], mx[3]; };
struct vb_head {
	void *self;		/* the vertex data: tells a header from random bytes */
	uint32_t magic, cap;	/* vertices allocated */
	uint32_t valid;		/* vertices covered by up-to-date boxes */
	struct vb_box *box;
	uint32_t pad[2];
};
#define VB_HEAD_SIZE	((sizeof(struct vb_head) + 15) & ~(size_t)15)	/* keeps the data 16-aligned */

static CC_INLINE struct vb_head *vb_head_of(void *vb)
{
	struct vb_head *h;

	/* every vertex buffer is ours, with a header, except the shared scratch buffer
	 * (_GraphicsBase.h, CC_SCRATCH_VBS_ARE_SHARED_DYNAMIC): never look in front of that one */
	if (!vb || vb == gfx_scratchVb)
		return NULL;
	h = (struct vb_head *)((char *)vb - VB_HEAD_SIZE);
	return h->self == vb && h->magic == VB_MAGIC ? h : NULL;
}

static GfxResourceID Gfx_AllocStaticVb(VertexFormat fmt, int count)
{
	size_t data = (size_t)count * strideSizes[fmt], boxes = (size_t)(count / 4 + CLQ - 1) / CLQ * sizeof(struct vb_box);
	char *block = (char *)Mem_TryAlloc(1, VB_HEAD_SIZE + data + boxes);
	struct vb_head *h = (struct vb_head *)block;

	if (!block)
		return NULL;
	h->self = block + VB_HEAD_SIZE;
	h->magic = VB_MAGIC;
	h->cap = (uint32_t)count;
	h->valid = 0;
	h->box = (struct vb_box *)(block + VB_HEAD_SIZE + data);
	return h->self;
}

void Gfx_BindVb(GfxResourceID vb) { gfx_vertices = vb; }

void Gfx_DeleteVb(GfxResourceID *vb)
{
	struct vb_head *h = vb_head_of(*vb);

	if (h) {
		h->magic = 0;
		Mem_Free(h);
	} else if (*vb) {
		Mem_Free(*vb);
	}
	*vb = NULL;
}

/* group boxes for the first `count` vertices (16.16 positions at offset 0 of each vertex) */
static void vb_make_boxes(struct vb_head *h, int count, int stride)
{
	const char *p = (const char *)h->self;
	int q, nq = count / 4, k;

	for (q = 0; q < nq; q += CLQ) {
		struct vb_box *b = &h->box[q / CLQ];
		int e = (q + CLQ < nq ? q + CLQ : nq) * 4, v;

		for (k = 0; k < 3; k++)
			b->mn[k] = INT32_MAX, b->mx[k] = INT32_MIN;
		for (v = q * 4; v < e; v++) {
			const int32_t *pos = (const int32_t *)(p + v * stride);

			for (k = 0; k < 3; k++) {
				if (pos[k] < b->mn[k]) b->mn[k] = pos[k];
				if (pos[k] > b->mx[k]) b->mx[k] = pos[k];
			}
		}
	}
	h->valid = (uint32_t)count;
}

void *Gfx_LockVb(GfxResourceID vb, VertexFormat fmt, int count)
{
	lock_fmt = fmt;
	lock_count = count;
	return vb;
}

/* The game has written float vertices: convert them to 16.16 in place, once. */
void Gfx_UnlockVb(GfxResourceID vb)
{
	int i;
	PROF_T(t0);

	if (lock_fmt == VERTEX_FORMAT_TEXTURED) {
		FxTextured *v = (FxTextured *)vb;

		for (i = 0; i < lock_count; i++, v++) {
			LC_PREFETCH((const char *)v + 256);
			v->x = f2fx(&v->x, 16);
			v->y = f2fx(&v->y, 16);
			v->z = f2fx(&v->z, 16);
			v->u = f2fx(&v->u, 16);
			v->v = f2fx(&v->v, 16);
		}
	} else {
		FxColoured *v = (FxColoured *)vb;

		for (i = 0; i < lock_count; i++, v++) {
			v->x = f2fx(&v->x, 16);
			v->y = f2fx(&v->y, 16);
			v->z = f2fx(&v->z, 16);
		}
	}
	{
		struct vb_head *h = vb_head_of(vb);

		if (h && (uint32_t)lock_count <= h->cap)
			vb_make_boxes(h, lock_count, strideSizes[lock_fmt]);
	}
	PROF_ADD(LC_P_UNLOCK, t0);
}

/*########################################################################################################################*
*---------------------------------------------------------Matrices--------------------------------------------------------*
*#########################################################################################################################*/
static int32_t m_view[4][4], m_proj[4][4], mvp[4][4];	/* 16.16, row-vector convention */
static int32_t tex_off_u, tex_off_v;

static void mat_to_fx(int32_t d[4][4], const struct Matrix *m)
{
	const float *f = (const float *)m;
	int i;

	for (i = 0; i < 16; i++)
		d[i >> 2][i & 3] = f2fx(&f[i], 16);
}

/* Frustum planes in world space (16.16), from the MVP columns: left x+w, right w-x, bottom y+w,
 * top w-y, near z (keep >= 0). Used to skip whole groups of quads (vb_box). */
static int32_t planes[5][4];

static void make_planes(void)
{
	int i;

	for (i = 0; i < 4; i++) {
		planes[0][i] = mvp[i][3] + mvp[i][0];
		planes[1][i] = mvp[i][3] - mvp[i][0];
		planes[2][i] = mvp[i][3] + mvp[i][1];
		planes[3][i] = mvp[i][3] - mvp[i][1];
		planes[4][i] = mvp[i][2];
	}
}

static void mat_mul(int32_t d[4][4], int32_t a[4][4], int32_t b[4][4])
{
	int r, c;

	for (r = 0; r < 4; r++)
		for (c = 0; c < 4; c++)
			d[r][c] = (int32_t)(((int64_t)a[r][0] * b[0][c] + (int64_t)a[r][1] * b[1][c] +
					     (int64_t)a[r][2] * b[2][c] + (int64_t)a[r][3] * b[3][c]) >> 16);
}

void Gfx_LoadMatrix(MatrixType type, const struct Matrix *matrix)
{
	if (type == MATRIX_VIEW)
		mat_to_fx(m_view, matrix);
	if (type == MATRIX_PROJ)
		mat_to_fx(m_proj, matrix);
	mat_mul(mvp, m_view, m_proj);
	make_planes();
}

void Gfx_LoadMVP(const struct Matrix *view, const struct Matrix *proj, struct Matrix *result)
{
	mat_to_fx(m_view, view);
	mat_to_fx(m_proj, proj);
	mat_mul(mvp, m_view, m_proj);
	make_planes();
	Matrix_Mul(result, view, proj);		/* the game culls chunks with the float one */
}

/*########################################################################################################################*
*-----------------------------------------------------Chunk/entity culling------------------------------------------------*
*#########################################################################################################################*/
/* ClassiCube tests every chunk (and entity) against its float frustum each frame: five planes,
 * each three soft-float multiplies and three adds (~2400 instructions per call, ~0.8 % of a
 * frame). Both functions are wrapped (-Wl,--wrap): the planes are made by the same float code
 * as Vectors.c, so they have the same bits, and also kept in fixed point (a, b, c in .29, d in
 * .12). The test runs in 64-bit integers with an error bound that covers the float rounding of
 * the original expression and the fixed point truncation: only when the sphere is within that
 * bound of a plane (a few thousandths of a block) is the float expression evaluated, so every
 * result is the one Frustum_TestSphere would give. */
#ifdef LC_FRUSTUM_CHECK	/* test build: compare every result with Vectors.c's */
#include <stdio.h>
static unsigned fr_slow;
#define FR_SLOW() fr_slow++
#else
#define FR_SLOW()
#endif
struct fr_plane { float a, b, c, d; };
static struct fr_plane fr_f[5];			/* L, R, B, T, F as in Vectors.c */
static int32_t fr_x[5][4];			/* a, b, c (.29), d (.12) */
static uint32_t fr_ok;				/* bit i: fr_x[i] is usable */

void __real_Frustum_CalcPlanes(struct Matrix *clip);
int __real_Frustum_TestSphere(float x, float y, float z, float radius);
void __wrap_Frustum_CalcPlanes(struct Matrix *clip);
int __wrap_Frustum_TestSphere(float x, float y, float z, float radius);

/* IEEE single -> fixed point with 'frac' fraction bits, truncated; 0 when the value is not
 * finite or |value| >= 2^(30 - frac) */
static int f2fx_ok(const float *fp, int frac, int32_t *out)
{
	uint32_t b;
	int e;

	memcpy(&b, fp, 4);
	e = (int)((b >> 23) & 0xFF);
	if (e == 0xFF || e - 127 + frac >= 30)
		return 0;
	*out = f2fx(fp, frac);
	return 1;
}

static void fr_normalise(struct fr_plane *p)
{
	float val1 = p->a, val2 = p->b, val3 = p->c;
	float t = Math_SqrtF(val1 * val1 + val2 * val2 + val3 * val3);
	p->a /= t; p->b /= t; p->c /= t; p->d /= t;
}

void __wrap_Frustum_CalcPlanes(struct Matrix *clip)
{
	struct fr_plane *f = fr_f;
	int i;

#ifdef LC_FRUSTUM_CHECK
	__real_Frustum_CalcPlanes(clip);
#endif
	/* Vectors.c's Frustum_CalcPlanes, statement for statement */
	f[0].a = clip->row1.w + clip->row1.x; f[0].b = clip->row2.w + clip->row2.x;
	f[0].c = clip->row3.w + clip->row3.x; f[0].d = clip->row4.w + clip->row4.x;
	f[1].a = clip->row1.w - clip->row1.x; f[1].b = clip->row2.w - clip->row2.x;
	f[1].c = clip->row3.w - clip->row3.x; f[1].d = clip->row4.w - clip->row4.x;
	f[2].a = clip->row1.w + clip->row1.y; f[2].b = clip->row2.w + clip->row2.y;
	f[2].c = clip->row3.w + clip->row3.y; f[2].d = clip->row4.w + clip->row4.y;
	f[3].a = clip->row1.w - clip->row1.y; f[3].b = clip->row2.w - clip->row2.y;
	f[3].c = clip->row3.w - clip->row3.y; f[3].d = clip->row4.w - clip->row4.y;
#ifdef GFX_CLIPSPACE_ONE_TO_ZERO
	f[4].a = clip->row1.z; f[4].b = clip->row2.z; f[4].c = clip->row3.z; f[4].d = clip->row4.z;
#else
	f[4].a = clip->row1.w - clip->row1.z; f[4].b = clip->row2.w - clip->row2.z;
	f[4].c = clip->row3.w - clip->row3.z; f[4].d = clip->row4.w - clip->row4.z;
#endif
	fr_ok = 0;
	for (i = 0; i < 5; i++) {
		fr_normalise(&f[i]);
		if (f2fx_ok(&f[i].a, 29, &fr_x[i][0]) && f2fx_ok(&f[i].b, 29, &fr_x[i][1]) &&
		    f2fx_ok(&f[i].c, 29, &fr_x[i][2]) && f2fx_ok(&f[i].d, 12, &fr_x[i][3]))
			fr_ok |= 1u << i;
	}
}

/* Vectors.c's Frustum_TestSphere on the same planes */
static int fr_test_float(float x, float y, float z, float radius)
{
	int i;

	for (i = 0; i < 5; i++) {
		float d = fr_f[i].a * x + fr_f[i].b * y + fr_f[i].c * z + fr_f[i].d;

		if (d <= -radius)
			return FRUSTUM_OUTSIDE;
	}
	return FRUSTUM_ON_OR_IN;
}

static int fr_test(float x, float y, float z, float radius)
{
	int32_t ix, iy, iz, ir;
	int64_t err0;
	int i;

	if (fr_ok != 0x1F || !f2fx_ok(&x, 12, &ix) || !f2fx_ok(&y, 12, &iy) || !f2fx_ok(&z, 12, &iz) ||
	    !f2fx_ok(&radius, 12, &ir)) {
		FR_SLOW();
		return fr_test_float(x, y, z, radius);
	}
	/* |a|, |b|, |c| <= 1, so S = |ax| + |by| + |cz| + |d| <= |x| + |y| + |z| + |d|. The float
	 * expression (three products, three sums) is within 4 ulp of S, < S / 2^21, of the exact
	 * value: allowed S / 2^20. Fixed point: a, b, c truncated by 2^-29 times |coordinate| < 2^18,
	 * coordinates, d and the radius by 2^-12: together < 2^-8 = 2^33 in .41. Every term is
	 * < 2^60, so the sum fits. */
	err0 = ((int64_t)((uint32_t)abs(ix) + (uint32_t)abs(iy) + (uint32_t)abs(iz)) << 9) + ((int64_t)1 << 33);
	for (i = 0; i < 5; i++) {
		const int32_t *p = fr_x[i];
		int64_t v = (int64_t)p[0] * ix + (int64_t)p[1] * iy + (int64_t)p[2] * iz +
			    ((int64_t)p[3] << 29) + ((int64_t)ir << 29);	/* d + radius, .41 */
		int64_t err = err0 + ((int64_t)(uint32_t)abs(p[3]) << 9);

		if (v > err)
			continue;		/* d > -radius */
		if (v < -err)
			return FRUSTUM_OUTSIDE;	/* d < -radius */
		FR_SLOW();
		return fr_test_float(x, y, z, radius);	/* too close to call */
	}
	return FRUSTUM_ON_OR_IN;
}

#ifdef LC_FRUSTUM_CHECK
static unsigned fr_calls, fr_bad;
int __wrap_Frustum_TestSphere(float x, float y, float z, float radius)
{
	int r = fr_test(x, y, z, radius), ref = __real_Frustum_TestSphere(x, y, z, radius);

	fr_calls++;
	if (r != ref || fr_test_float(x, y, z, radius) != ref)
		fprintf(stderr, LC_NAME ": FRUSTUM mismatch %u of %u: %.9g %.9g %.9g %.9g -> %d, float %d\n", ++fr_bad, fr_calls,
			(double)x, (double)y, (double)z, (double)radius, r, ref);
	if (!(fr_calls & 0x3FFF))
		fprintf(stderr, LC_NAME ": FRUSTUM %u calls, %u mismatches, %u in float\n", fr_calls, fr_bad, fr_slow);
	return ref;
}
#else
int __wrap_Frustum_TestSphere(float x, float y, float z, float radius)
{
	return fr_test(x, y, z, radius);
}
#endif

void Gfx_EnableTextureOffset(float x, float y)
{
	tex_off_u = f2fx(&x, 16);
	tex_off_v = f2fx(&y, 16);
}

void Gfx_DisableTextureOffset(void)
{
	tex_off_u = tex_off_v = 0;
}

void Gfx_CalcOrthoMatrix(struct Matrix *matrix, float width, float height, float zNear, float zFar)
{
	*matrix = Matrix_Identity;
	matrix->row1.x =  2.0f / width;
	matrix->row2.y = -2.0f / height;
	matrix->row3.z =  1.0f / (zNear - zFar);
	matrix->row4.x = -1.0f;
	matrix->row4.y =  1.0f;
	matrix->row4.z = zNear / (zNear - zFar);
}

static float Cotangent(float x) { return Math_CosF(x) / Math_SinF(x); }
void Gfx_CalcPerspectiveMatrix(struct Matrix *matrix, float fov, float aspect, float zFar)
{
	float zNear = 0.1f, c = Cotangent(0.5f * fov);

	*matrix = Matrix_Identity;
	matrix->row1.x =  c / aspect;
	matrix->row2.y =  c;
	matrix->row3.z = zFar / (zNear - zFar);
	matrix->row3.w = -1.0f;
	matrix->row4.z = (zNear * zFar) / (zNear - zFar);
	matrix->row4.w =  0.0f;
}

/*########################################################################################################################*
*--------------------------------------------------------Rasterizer-------------------------------------------------------*
*#########################################################################################################################*/
/* clip-space vertex: x, y, z, w in 16.16; u, v in texels, 16.16 */
typedef struct { int32_t x, y, z, w, u, v; } CV;
/* screen vertex: x, y in 28.4 sub-pixels; iw = 1/w in .24; U, V = u * iw (16.16 scale) */
typedef struct { int32_t x, y, iw, U, V; } SV;

#define MAX_POLY 12
/* the second CPU's kernels see colours through lc_spans_types.h: same layouts */
_Static_assert(BITMAPCOLOR_R_SHIFT == 16 && BITMAPCOLOR_G_SHIFT == 8 && BITMAPCOLOR_B_SHIFT == 0 &&
	       BITMAPCOLOR_A_SHIFT == 24 && PACKEDCOL_R_SHIFT == 0 && PACKEDCOL_G_SHIFT == 8 &&
	       PACKEDCOL_B_SHIFT == 16 && PACKEDCOL_A_SHIFT == 24, "lc_spans_types.h colour layout");
static PackedCol poly_col;
static cc_bool poly_tex;

/* per-span state shared by the span functions */
static int32_t g_diw, g_dU, g_dV;		/* gradients per pixel in x */

#ifdef LC_PROF
/* 3D only (2D is timed as a whole): spans by kind; SETUP = polygon time minus its spans */
static int prof_span_cat = LC_P_SPAN_GENERIC;
#define PROF_SPAN(cat)	(prof_span_cat = (cat))
#define PROF_SPAN_DONE(ts, px) do { if (!gfx_rendering2D) { uint32_t d_ = lc_cc() - (ts);		\
		lc_prof[prof_span_cat] += d_; lc_prof[LC_P_SETUP] -= d_; lc_prof[LC_C_SPANS]++;	\
		lc_prof[LC_C_PIXELS] += (uint32_t)(px); } } while (0)
#else
#define PROF_SPAN(cat)	((void)0)
#define PROF_SPAN_DONE(ts, px) ((void)0)
#endif
/* LC_FUSED_ROWS (default 1): the 3D spans of the world (textured, water, depth-only) are drawn
 * by row walkers with the span in place (lc_spans.h ROWS_WALK); 0: one call of the span
 * function per row (as on the SCPU) */
#ifndef LC_FUSED_ROWS
#define LC_FUSED_ROWS 1
#endif
#if LC_FUSED_ROWS
#define LC_SPANS_ROWS
#endif
#include "lc_spans.h"

/* a * b - c * d (64 bits) and (a * b + c * d) >> sh (low 32 bits) of 32-bit values: on a DSP
 * accumulator mult + msub / madd (+ extr.w), the same integers as the 64-bit C expressions */
#if defined __mips_dspr2
#define MUL2_SUB(a, b, c, d)	((int64_t)__builtin_mips_msub(__builtin_mips_mult((int32_t)(a), (int32_t)(b)), (int32_t)(c), (int32_t)(d)))
#define MUL2_ADD_SHR(a, b, c, d, sh) \
	((int32_t)__builtin_mips_extr_w(__builtin_mips_madd(__builtin_mips_mult((int32_t)(a), (int32_t)(b)), (int32_t)(c), (int32_t)(d)), (sh)))
#else
#define MUL2_SUB(a, b, c, d)	((int64_t)(int32_t)(a) * (int32_t)(b) - (int64_t)(int32_t)(c) * (int32_t)(d))
#define MUL2_ADD_SHR(a, b, c, d, sh) ((int32_t)(((int64_t)(int32_t)(a) * (int32_t)(b) + (int64_t)(int32_t)(c) * (int32_t)(d)) >> (sh)))
#endif

/* Textured, depth test and write, alpha blending without alpha test: span_generic's pixels for
 * that state (the water around the map is drawn so), specialised like the spans of lc_spans.h:
 * a < 255 is blended (a = 0: nothing), else written. The SCPU draws it as span_generic. */
#if defined __mips_dspr2
#define BLENDW_TEXEL(t)	{ uint32_t s_ = SHADE_ARGB(t);					\
			  int a = (int)(s_ >> 24);						\
											\
			  if (a < 255) {							\
				if (a)								\
					cb[x0] = blend_dsp(cb[x0], s_, a);			\
			  } else {								\
				cb[x0] = s_ | 0xFF000000u;					\
			  } }
#else
#define BLENDW_TEXEL(t)	{ int a = (BitmapCol_A(t) * ca) >> 8, r = (BitmapCol_R(t) * cr) >> 8;	\
			  int g = (BitmapCol_G(t) * cg) >> 8, b = (BitmapCol_B(t) * cbl) >> 8;	\
											\
			  if (a < 255) {							\
				if (a)								\
					cb[x0] = blend(cb[x0], r, g, b, a);			\
			  } else {								\
				cb[x0] = BitmapCol_Make(r, g, b, 255);				\
			  } }
#endif
#define SPAN_BLENDW_LOOP								\
	{										\
	uint32_t rec = persp_rec(iw);							\
	int32_t u = persp(U, rec), v = persp(V, rec);					\
											\
	while (x0 < x1) {								\
		int n = x1 - x0 > 8 ? 8 : x1 - x0, i;					\
		int32_t iw_e = iw + diw * n, U_e = U + dU * n, V_e = V + dV * n;	\
		int32_t u_e, v_e, du, dv;						\
											\
		rec = persp_rec(iw_e);							\
		u_e = persp(U_e, rec);							\
		v_e = persp(V_e, rec);							\
		du = MUL_SHR(u_e - u, inv_n[n], 16);					\
		dv = MUL_SHR(v_e - v, inv_n[n], 16);					\
		for (i = 0; i < n; i++, x0++, iw += diw, u += du, v += dv) {		\
			BitmapCol t;							\
											\
			if (iw < db[x0])						\
				continue;						\
			t = tp[((v >> 16) & hm) * tw + ((u >> 16) & wm)];		\
			db[x0] = iw;							\
			BLENDW_TEXEL(t)							\
		}									\
		iw = iw_e; U = U_e; V = V_e; u = u_e; v = v_e;				\
	}										\
	}

static void span_blendw(int y, int x0, int x1, int32_t iw, int32_t U, int32_t V)
{
	BitmapCol *cb = cbuf + y * fb_w;
	int32_t *db = dbuf + y * fb_w;
	SPAN_BLEND_CONSTS(g_diw, g_dU, g_dV)
	SPAN_BLENDW_LOOP
}
#if LC_FUSED_ROWS
ROWS_WALK(rows_blendw, SPAN_BLEND_CONSTS, SPAN_BLENDW_LOOP)
#endif

/* 2D: no depth, no perspective (iw is unused), U, V are texel coordinates */
static void span_2d(int y, int x0, int x1, int32_t iw, int32_t u, int32_t v)
{
	BitmapCol *cb = cbuf + y * fb_w;
	const PackedCol col = poly_col;
	const int ca = PackedCol_A(col), cr = PackedCol_R(col), cg = PackedCol_G(col), cbl = PackedCol_B(col);

	for (; x0 < x1; x0++, u += g_dU, v += g_dV) {
		int r = cr, g = cg, b = cbl, a = ca;

		if (poly_tex) {
			BitmapCol t = tex_px[((v >> 16) & tex_hmask) * tex_w + ((u >> 16) & tex_wmask)];

			a = (BitmapCol_A(t) * ca) >> 8;
			r = (BitmapCol_R(t) * cr) >> 8;
			g = (BitmapCol_G(t) * cg) >> 8;
			b = (BitmapCol_B(t) * cbl) >> 8;
		}
		if (gfx_alphaTest && a < 0x80)
			continue;
		if (gfx_alphaBlend && a < 255) {
			if (a)
				cb[x0] = blend(cb[x0], r, g, b, a);
		} else {
			cb[x0] = BitmapCol_Make(r, g, b, 255);
		}
	}
}


/*########################################################################################################################*
*-------------------------------------------------------Second CPU--------------------------------------------------------*
*#########################################################################################################################*/
/* Split rendering. Rows from scpu_split down are drawn by the D3100's second CPU (24KE, 594 MHz,
 * vfrt firmware with our kernels from lc_scpu_kern.c). This CPU transforms and sets up every
 * polygon, draws its rows and hands the rest over as a record: the row walker's state at the
 * first SCPU row plus the render state (struct lc_rec, lc_spans.h). The SCPU draws into its own
 * colour and depth rows, which come back into cbuf when the 3D pass ends (2D, present,
 * screenshot). The two CPUs run the same span code, so the picture is the same as with one.
 * Shared memory is the framebuffer's unused tail, mapped cached on both sides; the caches are
 * not coherent, so whatever one side wrote is written back before the other reads it (here:
 * cacheflush; there: cache ops in lc_scpu_kern.c). Textures are copied there when first used.
 * The split row follows the load: down when this CPU waited for the SCPU, up when it did not.
 * Automatic at the benchmarked 384x216 size, opt-in elsewhere; without a ready SCPU everything
 * stays on this CPU; LUXCUBE_SCPU=emu runs the same jobs on this CPU (laptop tests). */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "libvfrt.h"
#pragma GCC diagnostic pop
#ifdef __mips__
#include <sys/cachectl.h>
#else
#define DCACHE 0
static int cacheflush(void *addr, int len, int cache) { (void)addr; (void)len; (void)cache; return 0; }
#endif

uint32_t lc_scpu_emu(uint32_t fn, const uint32_t *a, uint8_t *base, uint32_t phys);	/* lc_scpu_kern.c */

#define SCPU_RECS	4096		/* record ring */
#define SCPU_CHUNK	128		/* records per job */
#define SCPU_MIRRORS	128		/* texture copies */
static int scpu_mode;			/* 0 off, 1 vfrt, 2 emulated */
static int scpu_min;			/* lowest split row (the SCPU's buffers start there) */
static struct vfrt scpu_v;
static uint8_t *scpu_mem;		/* the shared memory, our (cached) view */
static uint32_t scpu_phys, scpu_len;
static uint32_t scpu_cphys, scpu_dphys;	/* SCPU colour / depth rows, row scpu_min first */
static BitmapCol *scpu_col;
static struct lc_rec *scpu_recs;
static uint32_t scpu_rphys;
static uint32_t scpu_nrec, scpu_sent;	/* records written / handed over (ring counters) */
static uint32_t scpu_ticket[SCPU_RECS / SCPU_CHUNK];
static cc_bool scpu_tvalid[SCPU_RECS / SCPU_CHUNK];
static cc_bool scpu_active;		/* BEGIN sent, END not yet */
static cc_bool scpu_stale;		/* we drew into its rows (2D) since they came back */
static uint32_t scpu_mir0, scpu_mir, scpu_mir_end;	/* texture copies: bump allocator (offsets) */
static struct { const CCTexture *tex; uint32_t phys; cc_bool dirty; } scpu_mirs[SCPU_MIRRORS];
static int scpu_nmirs, scpu_lastmir;
static cc_bool scpu_fixed;		/* LUXCUBE_SCPU_SPLIT=row: no balancing (tests) */
/* totals for the benchmark: frames, rows given to the SCPU, us waited for it, texture bytes
 * copied, records, us spent copying textures / rows */
static uint64_t st_frames, st_rows, st_wait, st_mir, st_recs, st_copy_us;

static CC_INLINE uint32_t scpu_off(const void *p) { return scpu_phys + (uint32_t)((const uint8_t *)p - scpu_mem); }

static uint32_t scpu_emu_ret;		/* emulation: the last job's result */

static uint32_t scpu_job(uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4)
{
	uint32_t a[6] = { a0, a1, a2, a3, a4, 0 };

	if (scpu_mode == 2) {
		scpu_emu_ret = lc_scpu_emu(fn, a, scpu_mem, scpu_phys);
		return 0;
	}
	return vfrt_submit(&scpu_v, VFRT_CUBE_BASE + fn, a);
}

static uint32_t scpu_wait(uint32_t t)
{
	return scpu_mode == 1 ? vfrt_wait(&scpu_v, t) : scpu_emu_ret;
}

/* shared memory: SCPU colour + depth rows (scpu_min .. fb_h), the record ring, texture copies */
static void scpu_layout(void)
{
	uint32_t rows = (uint32_t)(fb_h - fb_h / 4), buf = (rows * (uint32_t)fb_w * 4 + 63) & ~63u;
	uint32_t recs = (uint32_t)(SCPU_RECS * sizeof(struct lc_rec) + 63) & ~63u;

	scpu_on = false;
	if (!scpu_mode || 2 * buf + recs + 512 * 1024 > scpu_len)
		return;				/* this resolution does not fit: one CPU */
	scpu_min = fb_h / 4;
	scpu_split = fb_h / 2;
	if (getenv("LUXCUBE_SCPU_SPLIT")) {
		scpu_split = atoi(getenv("LUXCUBE_SCPU_SPLIT"));
		scpu_split = scpu_split < scpu_min ? scpu_min : scpu_split > fb_h ? fb_h : scpu_split;
		scpu_fixed = true;
	}
	scpu_col = (BitmapCol *)scpu_mem;
	scpu_cphys = scpu_phys;
	scpu_dphys = scpu_phys + buf;
	scpu_recs = (struct lc_rec *)(scpu_mem + 2 * buf);
	scpu_rphys = scpu_off(scpu_recs);
	scpu_mir0 = scpu_mir = 2 * buf + recs;
	scpu_mir_end = scpu_len;
	scpu_nmirs = 0;
	scpu_nrec = scpu_sent = 0;
	scpu_stale = true;
	memset(scpu_tvalid, 0, sizeof(scpu_tvalid));
	scpu_on = true;
}

static void scpu_begin(void)
{
	uint32_t row0 = (uint32_t)scpu_min * (uint32_t)fb_w * 4;	/* the SCPU addresses rows from 0 */
	int rows = fb_h - scpu_split;

	if (scpu_mode == 1 && vfrt_flock(scpu_v.ringfd, LOCK_EX) < 0) {
		scpu_on = false;
		return;
	}
	if (scpu_stale) {
		/* 3D after 2D in one frame: the SCPU goes on from the picture as it is now */
		BitmapCol *dst = scpu_col + (scpu_split - scpu_min) * fb_w;

		copy_words(dst, cbuf + scpu_split * fb_w, rows * fb_w);
		cacheflush(dst, rows * fb_w * 4, DCACHE);
		scpu_stale = false;
	}
	scpu_job(LC_JOB_BEGIN, scpu_cphys - row0, scpu_dphys - row0, (uint32_t)fb_w | (uint32_t)fb_h << 16,
		 (uint32_t)scpu_split, (uint32_t)scpu_min);
	scpu_active = true;
}

/* hand the written records over (one job) and start the next ones on a chunk boundary */
static void scpu_send(void)
{
	uint32_t first = scpu_sent % SCPU_RECS, n = scpu_nrec - scpu_sent;

	if (!n)
		return;
	cacheflush(&scpu_recs[first], (int)(n * sizeof(struct lc_rec)), DCACHE);
	scpu_ticket[first / SCPU_CHUNK] = scpu_job(LC_JOB_DRAW, scpu_rphys + first * sizeof(struct lc_rec), n, 0, 0, 0);
	scpu_tvalid[first / SCPU_CHUNK] = true;
	scpu_nrec = scpu_sent = (scpu_nrec + SCPU_CHUNK - 1) / SCPU_CHUNK * SCPU_CHUNK;
}

static struct lc_rec *scpu_slot(void)
{
	uint32_t i = scpu_nrec % SCPU_RECS;

	if (!scpu_active) {
		scpu_begin();
		if (!scpu_active) return NULL;
	}
	if (!(i % SCPU_CHUNK) && scpu_tvalid[i / SCPU_CHUNK]) {
		scpu_wait(scpu_ticket[i / SCPU_CHUNK]);	/* the SCPU is done with these slots */
		scpu_tvalid[i / SCPU_CHUNK] = false;
	}
	return &scpu_recs[i];
}

static void scpu_added(void)
{
	st_recs++;
	if (++scpu_nrec - scpu_sent == SCPU_CHUNK)
		scpu_send();
}

/* end of the 3D pass (or before shared memory is reused): the SCPU's rows into cbuf */
static void scpu_end_(cc_bool frame)
{
	uint32_t refused;
	uint64_t t0;
	int split = scpu_split, rows = fb_h - split;
	uint32_t t;

	if (!scpu_active)
		return;
	scpu_send();
	t = scpu_job(LC_JOB_END, 0, 0, 0, 0, 0);
	t0 = Stopwatch_Measure();
	refused = scpu_wait(t);
	if (scpu_mode == 1)
		vfrt_flock(scpu_v.ringfd, LOCK_UN);
	t0 = Stopwatch_ElapsedMicroseconds(t0, Stopwatch_Measure());
	scpu_active = false;
	st_wait += t0;
	scpu_stale = true;
	if (refused) {
		/* the SCPU refused its write window (fixed limits in lc_scpu_kern.c): its rows are
		 * missing in this frame; one CPU from now on */
		int n = (int)refused;

		Platform_Log1("luxcube: second CPU refused %i records outside its memory: turned off", &n);
		scpu_on = false;
		return;
	}
	/* drop stale lines of the SCPU's rows from our cache, then copy them */
	cacheflush(scpu_col + (split - scpu_min) * fb_w, rows * fb_w * 4, DCACHE);
	copy_words(cbuf + split * fb_w, scpu_col + (split - scpu_min) * fb_w, rows * fb_w);
	/* balance (between frames only): more rows for the SCPU while we never wait for it */
	if (!frame)
		return;
	st_frames++;
	st_rows += (uint64_t)rows;
	if (scpu_fixed)
		return;
	if (t0 > 300)
		scpu_split = split + 2 < fb_h - 8 ? split + 2 : fb_h - 8;
	else
		scpu_split = split - 1 > scpu_min ? split - 1 : scpu_min;
}

static void scpu_end(void) { scpu_end_(true); }

/* a texture the SCPU can read: a copy in shared memory (made at first use, again after changes) */
static uint32_t scpu_texture(void)
{
	uint32_t size;
	int i = scpu_lastmir;

	if (i >= scpu_nmirs || scpu_mirs[i].tex != tex_cur) {
		for (i = 0; i < scpu_nmirs && scpu_mirs[i].tex != tex_cur; i++)
			;
	}
	if (i < scpu_nmirs && !scpu_mirs[i].dirty)
		return scpu_lastmir = i, scpu_mirs[i].phys;
	size = (uint32_t)tex_cur->width * tex_cur->height * 4;
	if (scpu_mir + size > scpu_mir_end || (i == scpu_nmirs && scpu_nmirs == SCPU_MIRRORS)) {
		scpu_end_(false);		/* full: start over (the SCPU is idle now) */
		scpu_mir = scpu_mir0;
		scpu_nmirs = 0;
		i = 0;
		if (scpu_mir + size > scpu_mir_end)
			return 0;
	}
	if (i == scpu_nmirs)
		scpu_nmirs++;
	{
		uint64_t c0 = Stopwatch_Measure();

		memcpy(scpu_mem + scpu_mir, tex_cur->pixels, size);
		cacheflush(scpu_mem + scpu_mir, (int)size, DCACHE);
		st_mir += size;
		st_copy_us += Stopwatch_ElapsedMicroseconds(c0, Stopwatch_Measure());
	}
	scpu_mirs[i].tex = tex_cur;
	scpu_mirs[i].phys = scpu_phys + scpu_mir;
	scpu_mirs[i].dirty = false;
	scpu_mir = (scpu_mir + size + 63) & ~63u;
	scpu_lastmir = i;
	return scpu_mirs[i].phys;
}

static void scpu_forget(const CCTexture *tex, cc_bool deleted)
{
	int i;

	for (i = 0; i < scpu_nmirs; i++)
		if (scpu_mirs[i].tex == tex) {
			scpu_mirs[i].dirty = true;
			if (deleted)
				scpu_mirs[i].tex = NULL;
		}
}

/* Rows y .. y + h - 1 of a texture changed (animations, every tick). While the SCPU is idle its
 * copy is updated in place (only those rows); while it draws, the copy is replaced at next use. */
static void scpu_updated(const CCTexture *tex, int y, int h)
{
	int i;

	for (i = 0; i < scpu_nmirs; i++) {
		if (scpu_mirs[i].tex != tex || scpu_mirs[i].dirty)
			continue;
		if (scpu_active) {
			scpu_mirs[i].dirty = true;
		} else {
			uint8_t *dst = scpu_mem + (scpu_mirs[i].phys - scpu_phys) + (size_t)y * tex->width * 4;
			int n = h * tex->width * 4;

			memcpy(dst, tex->pixels + y * tex->width, n);
			cacheflush(dst, n, DCACHE);
			st_mir += (uint64_t)n;
		}
	}
}

/* the rest of a polygon (from row scpu_split on) for the SCPU */
static void scpu_push(struct prec *o, SpanFunc span)
{
	struct lc_rec *r;
	uint32_t tex = poly_tex ? scpu_texture() : 0;
	int s;

	if (span == span_blendw)
		span = span_generic;		/* the same pixels; the SCPU's table has no span_blendw */
	for (s = 0; s < LC_NSPANS && lc_span_table[s] != span; s++)
		;
	if (o->row >= o->row_end)
		return;
	if (s == LC_NSPANS || (poly_tex && !tex)) {	/* cannot happen; stay correct anyway */
		scpu_end();
		scpu_on = false;
		poly_rows(o, 0x7FFF, span);
		return;
	}
	r = scpu_slot();
	if (!r) {
		poly_rows(o, 0x7fff, span);
		return;
	}
	r->p = *o;
	r->tex = tex;
	r->col = poly_col;
	r->grey = poly_grey;
	r->tex_w = (int16_t)tex_w;
	r->tex_wmask = (int16_t)tex_wmask;
	r->tex_hmask = (int16_t)tex_hmask;
	r->athr = (int16_t)poly_athr;
	r->sc_x0 = (int16_t)sc_x0;
	r->sc_x1 = (int16_t)sc_x1;
	r->span = (uint8_t)s;
	r->flags = (gfx_depthTest ? LC_RF_DTEST : 0) | (gfx_depthWrite ? LC_RF_DWRITE : 0) |
		   (gfx_alphaTest ? LC_RF_ATEST : 0) | (gfx_alphaBlend ? LC_RF_ABLEND : 0) |
		   (col_write ? LC_RF_CWRITE : 0) | (poly_tex ? LC_RF_TEX : 0);
	scpu_added();
}

/* a clear of the SCPU's rows, in order with the polygons */
static void scpu_clear(GfxBuffers buffers)
{
	struct lc_rec *r;

	if (!scpu_active && (buffers & GFX_BUFFER_COLOR))
		scpu_stale = false;		/* cleared anyway: nothing to upload */
	r = scpu_slot();
	if (!r) return;

	r->p.n = 0;
	r->col = clear_col;
	r->flags = (buffers & GFX_BUFFER_COLOR ? LC_RF_CLEAR_COL : 0) | (buffers & GFX_BUFFER_DEPTH ? LC_RF_CLEAR_DEP : 0);
	scpu_added();
}

static void scpu_start(void)
{
	const char *e = getenv("LUXCUBE_SCPU");
	if (e && !strcmp(e, "emu")) {
		scpu_len = 4 * 1024 * 1024;
		scpu_mem = (uint8_t *)Mem_Alloc(scpu_len, 1, "SCPU emulation");
		scpu_phys = getenv("LUXCUBE_SCPU_EMUPHYS") ? (uint32_t)strtoul(getenv("LUXCUBE_SCPU_EMUPHYS"), NULL, 16)
						      : 0x05300000u;	/* tests of the kernel's write limits */
		scpu_mode = 2;
		Platform_LogConst("luxcube: second CPU emulated (LUXCUBE_SCPU=emu)");
		return;
	}
	if (lc_standin) return;
	if (vfrt_open(&scpu_v) || !vfrt_ready(&scpu_v) ||
	    scpu_v.ring->nkernels <= VFRT_CUBE_HELLO || vfrt_claim(&scpu_v) ||
	    vfrt_flock(scpu_v.ringfd, LOCK_EX) < 0) {
		Platform_LogConst("luxcube: one CPU (resident renderer unavailable or in use)");
		vfrt_close(&scpu_v);
		return;
	}
	uint32_t ticket = vfrt_submit(&scpu_v, VFRT_CUBE_HELLO, NULL);
	for (int i = 0; i < 50 && !vfrt_done(&scpu_v, ticket); i++) vfrt_msleep(1);
	if (!vfrt_done(&scpu_v, ticket) || vfrt_wait(&scpu_v, ticket) != VFRT_CUBE_ABI) {
		Platform_LogConst("luxcube: one CPU (resident renderer version not available)");
		vfrt_close(&scpu_v);
		return;
	}
	vfrt_flock(scpu_v.ringfd, LOCK_UN);
	scpu_mem = (uint8_t *)lc_fb_tail(&scpu_phys, &scpu_len);
	if (!scpu_mem) {
		Platform_LogConst("luxcube: one CPU (no framebuffer memory to share)");
		vfrt_close(&scpu_v);
		return;
	}
	scpu_mode = 1;
	{
		int kib = (int)(scpu_len / 1024);

		Platform_Log1("luxcube: the second CPU draws the lower rows (%i KiB shared)", &kib);
	}
}

/* Finish pending draws before releasing the shared service and framebuffer. */
void lc_gfx_scpu_stop(void)
{
	if (!scpu_mode)
		return;
	if (scpu_on)
		scpu_end();
	scpu_on = false;
	if (st_frames && getenv("LUXCUBE_BENCH")) {
		float f = (float)st_frames;
		int rows = (int)(st_rows / st_frames), recs = (int)(st_recs / st_frames);
		float wait = st_wait / f / 1000.0f, mir = st_mir / f / 1024.0f, cp = st_copy_us / f / 1000.0f;

		Platform_Log4("luxcube: SCPU per frame: %i rows of %i, %i records, waited %f2 ms", &rows, &fb_h, &recs, &wait);
		Platform_Log2("luxcube: SCPU per frame: textures copied %f1 KiB in %f2 ms", &mir, &cp);
	}
	scpu_nmirs = 0;
	if (scpu_mode == 1) {
		lc_fb_tail_release();  /* finish writing the shared tail before another game claims it */
		vfrt_close(&scpu_v);
	} else {
		Mem_Free(scpu_mem);
	}
	scpu_mem = NULL;
	scpu_mode = 0;
}

/*########################################################################################################################*
*-----------------------------------------------------Occlusion culling---------------------------------------------------*
*#########################################################################################################################*/
/* ClassiCube draws the chunks near to far but culls nothing that is hidden behind nearer terrain,
 * and most of what passes the frustum tests is (65-97 % of the quads, docs/perf/2026-11-23): each
 * hidden quad still costs its transform, setup, rows and a depth read per pixel. The depth buffer
 * is summarised in 8x8 pixel tiles, the smallest 1/w in each (its farthest depth). Depth only
 * grows during the 3D pass (depth-tested writes keep the larger 1/w), so a tile's minimum taken
 * earlier is still a lower bound: tiles drawn into since are only marked, and their minimum is
 * taken again when a test needs it. A group of 16 quads (its box, as for the frustum test) or a
 * polygon whose largest possible 1/w is below the minimum of every tile it can touch fails the
 * depth test at every pixel and is skipped, so the picture is the same. The bound has a margin
 * for the rasterizer's rounding (17-bit reciprocals and gradients): 1/64 of 1/w plus 1024
 * (LC_OCC_CHECK draws everything it skips and reports any pixel that changes).
 * LUXCUBE_OCCLUSION: bit 0 groups, bit 1 polygons (default 3; 0 = off). */
#ifndef ZT_SH
#define ZT_SH	3			/* 8x8 pixel tiles */
#endif
#ifndef ZT_MARGIN
#define ZT_MARGIN 6			/* 1/w bound + 1/64 of it */
#endif
static int occ_mode = 3;
static int32_t *zt_min;			/* per tile: smallest 1/w (a lower bound while dirty) */
static uint8_t *zt_dirty;		/* drawn into since its minimum was taken */
static int zt_w, zt_h, zt_split;	/* tiles per row and column; rows cleared by this CPU */
static cc_bool zt_valid;		/* the depth buffer was cleared since the last resize */
#if defined LC_OCC_STATS || defined LC_OCC_CHECK
#include <stdio.h>
static uint64_t occ_st[8];		/* groups tested/skipped, polygons tested/skipped, tiles taken again, frames, check: skips that changed pixels, pixels */
#define OCC_STAT(i, n) (occ_st[i] += (uint64_t)(n))
static void occ_report(void)
{
	uint64_t f = occ_st[5] ? occ_st[5] : 1;

	fprintf(stderr, LC_NAME ": OCC per frame: groups %llu tested %llu skipped, polygons %llu tested %llu skipped, %llu tiles taken again"
		" (%llu frames); check: %llu skips changed %llu pixels\n",
		(unsigned long long)(occ_st[0] / f), (unsigned long long)(occ_st[1] / f), (unsigned long long)(occ_st[2] / f),
		(unsigned long long)(occ_st[3] / f), (unsigned long long)(occ_st[4] / f), (unsigned long long)occ_st[5],
		(unsigned long long)occ_st[6], (unsigned long long)occ_st[7]);
}
#else
#define OCC_STAT(i, n) ((void)0)
#endif

static void zt_free(void)
{
	Mem_Free(zt_min);
	Mem_Free(zt_dirty);
	zt_min = NULL;
	zt_dirty = NULL;
	zt_valid = false;
}

static void zt_alloc(void)
{
	const char *e = getenv("LUXCUBE_OCCLUSION");

	occ_mode = e ? atoi(e) : 3;
	zt_w = (fb_w + (1 << ZT_SH) - 1) >> ZT_SH;
	zt_h = (fb_h + (1 << ZT_SH) - 1) >> ZT_SH;
	zt_min = (int32_t *)Mem_Alloc(zt_w * zt_h, 4, "depth tiles");
	zt_dirty = (uint8_t *)Mem_Alloc(zt_w * zt_h, 1, "depth tiles");
	zt_valid = false;
#if defined LC_OCC_STATS || defined LC_OCC_CHECK
	{
		static cc_bool once;

		if (!once)
			atexit(occ_report);
		once = true;
	}
#endif
}

/* the depth buffer (rows 0 .. split - 1, this CPU's) was cleared to 0 */
static void zt_clear(int split)
{
	if (!zt_min)
		return;
	memset(zt_min, 0, (size_t)zt_w * zt_h * 4);
	memset(zt_dirty, 0, (size_t)zt_w * zt_h);
	zt_split = split;
	zt_valid = true;
	OCC_STAT(5, 1);
}

/* the smallest 1/w in a tile now (rows this CPU cleared: others hold old values) */
static int32_t zt_take(int tx, int ty)
{
	int x0 = tx << ZT_SH, y0 = ty << ZT_SH, x1 = x0 + (1 << ZT_SH), y1 = y0 + (1 << ZT_SH), y;
	int32_t m = INT32_MAX;

	if (x1 > fb_w) x1 = fb_w;
	if (y1 > zt_split) y1 = zt_split;
	OCC_STAT(4, 1);
	for (y = y0; y < y1; y++)		/* the lines arrive together, not one after another */
		LC_PREFETCH(dbuf + y * fb_w + x0);
	for (y = y0; y < y1; y++) {
		const int32_t *d = dbuf + y * fb_w + x0;
		int k = x1 - x0;

#if ZT_SH == 3
		if (k == 8) {			/* whole tile row: branch-free (slt + movn) */
			int32_t a = d[0] < d[1] ? d[0] : d[1], b = d[2] < d[3] ? d[2] : d[3];
			int32_t c = d[4] < d[5] ? d[4] : d[5], e = d[6] < d[7] ? d[6] : d[7];

			a = a < b ? a : b;
			c = c < e ? c : e;
			a = a < c ? a : c;
			m = a < m ? a : m;
			continue;
		}
#elif ZT_SH == 2
		if (k == 4) {
			int32_t a = d[0] < d[1] ? d[0] : d[1], b = d[2] < d[3] ? d[2] : d[3];

			a = a < b ? a : b;
			m = a < m ? a : m;
			continue;
		}
#endif
		while (k--)
			m = d[k] < m ? d[k] : m;
	}
	return m;
}

/* pixels x0..x1, y0..y1 (inclusive) may get new depth values */
static void zt_touch(int x0, int y0, int x1, int y1)
{
	int ty;

	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 >= fb_w) x1 = fb_w - 1;
	if (y1 >= fb_h) y1 = fb_h - 1;
	if (x0 > x1 || y0 > y1)
		return;
	x0 >>= ZT_SH;
	x1 >>= ZT_SH;
	for (ty = y0 >> ZT_SH; ty <= y1 >> ZT_SH; ty++)
		memset(zt_dirty + ty * zt_w + x0, 1, (size_t)(x1 - x0 + 1));
}

/* Would every pixel x0..x1, y0..y1 (inclusive) fail a depth test with 1/w at most iwmax? */
static cc_bool zt_hidden(int x0, int y0, int x1, int y1, int32_t iwmax)
{
	int lim = scpu_on && scpu_split < zt_split ? scpu_split : zt_split, tx, ty;
	int32_t thr;

	if (x0 < sc_x0) x0 = sc_x0;
	if (y0 < sc_y0) y0 = sc_y0;
	if (x1 >= sc_x1) x1 = sc_x1 - 1;
	if (y1 >= sc_y1) y1 = sc_y1 - 1;
	if (x0 > x1 || y0 > y1)
		return true;			/* outside the scissor: draws nothing */
	if (!zt_valid || y1 >= lim || iwmax > 0x7C000000)
		return false;
	thr = iwmax + (iwmax >> ZT_MARGIN) + 1024;
	for (ty = y0 >> ZT_SH; ty <= y1 >> ZT_SH; ty++) {
		int32_t *m = zt_min + ty * zt_w;
		uint8_t *d = zt_dirty + ty * zt_w;

		for (tx = x0 >> ZT_SH; tx <= x1 >> ZT_SH; tx++) {
			if (m[tx] > thr)
				continue;
			if (!d[tx])
				return false;
			m[tx] = zt_take(tx, ty);
			d[tx] = 0;
			if (m[tx] <= thr)
				return false;
		}
	}
	return true;
}

#ifdef LC_OCC_CHECK
/* test build: what was skipped is drawn anyway; any pixel it changes is a wrong skip */
static BitmapCol *chk_c;
static int32_t *chk_d;
static int chk_x0, chk_y0, chk_x1, chk_y1;
static cc_bool chk_busy;		/* a skipped group is being checked */
static void chk_save(int x0, int y0, int x1, int y1)
{
	int y;

	if (!chk_c) {
		chk_c = (BitmapCol *)Mem_Alloc(fb_w * fb_h, 4, "check");
		chk_d = (int32_t *)Mem_Alloc(fb_w * fb_h, 4, "check");
	}
	chk_x0 = x0 < 0 ? 0 : x0;
	chk_y0 = y0 < 0 ? 0 : y0;
	chk_x1 = x1 >= fb_w ? fb_w - 1 : x1;
	chk_y1 = y1 >= fb_h ? fb_h - 1 : y1;
	for (y = chk_y0; y <= chk_y1; y++) {
		memcpy(chk_c + y * fb_w + chk_x0, cbuf + y * fb_w + chk_x0, (chk_x1 - chk_x0 + 1) * 4);
		memcpy(chk_d + y * fb_w + chk_x0, dbuf + y * fb_w + chk_x0, (chk_x1 - chk_x0 + 1) * 4);
	}
}
static void chk_compare(const char *what)
{
	int x, y, n = 0;

	for (y = chk_y0; y <= chk_y1; y++)
		for (x = chk_x0; x <= chk_x1; x++)
			n += chk_c[y * fb_w + x] != cbuf[y * fb_w + x] || chk_d[y * fb_w + x] != dbuf[y * fb_w + x];
	if (n) {
		occ_st[6]++;
		occ_st[7] += (uint64_t)n;
		fprintf(stderr, LC_NAME ": OCC CHECK: skipped %s changed %d pixels in %d,%d..%d,%d\n", what, n, chk_x0, chk_y0, chk_x1, chk_y1);
	}
}
#endif

/* Setup of a convex polygon (any winding): rows and columns whose pixel centre is inside
 * (top-left rule). Returns 0 when it covers no pixel centre. */
static int poly_setup(const SV *p, int n, cc_bool persp_attrs, struct prec *o)
{
	int i, top = 0, bot = 0, row, row_end;
	int32_t ymin = p[0].y, ymax = p[0].y;
	int64_t area = 0;
	Recip rq;
	const SV *v0 = &p[0];

	for (i = 1; i < n; i++) {
		if (p[i].y < ymin) { ymin = p[i].y; top = i; }
		if (p[i].y > ymax) { ymax = p[i].y; bot = i; }
	}
	row = (ymin - 8 + 15) >> 4;
	row_end = (ymax - 8 + 15) >> 4;
	if (row < sc_y0) row = sc_y0;
	if (row_end > sc_y1) row_end = sc_y1;
	if (row >= row_end)
		return 0;

	/* gradients from the first non-degenerate corner (a quad is planar) */
	for (i = 1; i + 1 < n; i++) {
		area = MUL2_SUB(p[i].x - v0->x, p[i + 1].y - v0->y, p[i + 1].x - v0->x, p[i].y - v0->y);
		if (area)
			break;
	}
	if (!area)
		return 0;
	o->diw = o->diwdy = 0;
	{
		const SV *a = &p[i], *b = &p[i + 1];
		int32_t ax = a->x - v0->x, ay = a->y - v0->y, bx = b->x - v0->x, by = b->y - v0->y;
		int neg = area < 0;

		rq = recip_make((uint32_t)(neg ? -area : area));
#define GRAD_X(F) (neg ? -1 : 1) * recip_apply(MUL2_SUB(a->F - v0->F, by, b->F - v0->F, ay), rq)
#define GRAD_Y(F) (neg ? -1 : 1) * recip_apply(MUL2_SUB(b->F - v0->F, ax, a->F - v0->F, bx), rq)
		o->dU = GRAD_X(U); o->dUdy = GRAD_Y(U);
		o->dV = GRAD_X(V); o->dVdy = GRAD_Y(V);
		if (persp_attrs) {
			o->diw = GRAD_X(iw);
			o->diwdy = GRAD_Y(iw);
		}
#undef GRAD_X
#undef GRAD_Y
	}
	{
		/* attributes at the centre of pixel (0, row), stepped per row; the value at a span
		 * start is that plus dFdx * x. Exact, and modulo 2^32: the values inside the
		 * polygon fit 32 bits even where those at x = 0 do not. */
		int32_t oy = row * 16 + 8 - v0->y, ox = 8 - v0->x;

		o->rU = (uint32_t)v0->U + (uint32_t)MUL2_ADD_SHR(o->dU, ox, o->dUdy, oy, 4);
		o->rV = (uint32_t)v0->V + (uint32_t)MUL2_ADD_SHR(o->dV, ox, o->dVdy, oy, 4);
		o->rI = persp_attrs ? (uint32_t)v0->iw + (uint32_t)MUL2_ADD_SHR(o->diw, ox, o->diwdy, oy, 4) : 0;
	}
	o->n = (uint8_t)n;
	o->top = (uint8_t)top;
	o->bot = (uint8_t)bot;
	o->persp = persp_attrs;
	o->row = (int16_t)row;
	o->row_end = (int16_t)row_end;
	o->ea.idx = o->eb.idx = top;		/* chain a walks forwards from the top vertex, b backwards */
	o->ea.row_end = o->eb.row_end = -0x7FFFFFFF;
	for (i = 0; i < n; i++) {
		o->vx[i] = (int16_t)p[i].x;
		o->vy[i] = (int16_t)p[i].y;
	}
	return 1;
}

/* poly_rows, or the walker with that span in place */
static void rows_draw(struct prec *o, int lim, SpanFunc span)
{
#if LC_FUSED_ROWS
	void (*r)(struct prec *o, int lim) = span == span_atest_g ? rows_atest_g : span == span_opaque_g ? rows_opaque_g :
		span == span_atest_w ? rows_atest_w : span == span_opaque_w ? rows_opaque_w :
		span == span_atest_c ? rows_atest_c : span == span_opaque_c ? rows_opaque_c :
		span == span_blend ? rows_blend : span == span_depth ? rows_depth : span == span_blendw ? rows_blendw : NULL;

	if (r) {
		r(o, lim);
		return;
	}
#endif
	poly_rows(o, lim, span);
}

static void draw_polygon_body(SV *p, int n, SpanFunc span, cc_bool persp_attrs)
{
	struct prec o;
	int x0 = 0, x1 = 0;
#ifdef LC_OCC_CHECK
	cc_bool chk = false;
#endif

	if (persp_attrs && zt_min) {		/* 3D: the pixel columns it can touch, with one to spare */
		int32_t xmin = p[0].x, xmax = p[0].x, ymin = p[0].y, ymax = p[0].y, iwmax = p[0].iw;
		int i;

		for (i = 1; i < n; i++) {
			xmin = p[i].x < xmin ? p[i].x : xmin;
			xmax = p[i].x > xmax ? p[i].x : xmax;
			ymin = p[i].y < ymin ? p[i].y : ymin;
			ymax = p[i].y > ymax ? p[i].y : ymax;
			iwmax = p[i].iw > iwmax ? p[i].iw : iwmax;
		}
		x0 = (xmin - 8) >> 4;
		x1 = (xmax + 8) >> 4;
		if ((occ_mode & 2) && gfx_depthTest) {
			OCC_STAT(2, 1);
			if (zt_hidden(x0, (ymin - 8) >> 4, x1, (ymax + 8) >> 4, iwmax)) {
				OCC_STAT(3, 1);
#ifdef LC_OCC_CHECK
				if (!chk_busy) {
					chk = true;
					chk_save(x0 - 2, ((ymin - 8) >> 4) - 2, x1 + 2, ((ymax + 8) >> 4) + 2);
				}
#else
				return;
#endif
			}
		}
	}
	if (!poly_setup(p, n, persp_attrs, &o))
		goto done;
	if (persp_attrs && zt_min && gfx_depthWrite)
		zt_touch(x0, o.row, x1, o.row_end - 1);
	if (scpu_on && persp_attrs && o.row_end > scpu_split) {
		rows_draw(&o, scpu_split, span);	/* our rows; the SCPU draws the rest */
		scpu_push(&o, span);
	} else {
		rows_draw(&o, 0x7FFF, span);
	}
done:
#ifdef LC_OCC_CHECK
	if (chk)
		chk_compare("polygon");
#endif
	return;
}

#ifdef LC_PROF
static void draw_polygon(SV *p, int n, SpanFunc span, cc_bool persp_attrs)
{
	PROF_T(t0);

	draw_polygon_body(p, n, span, persp_attrs);
	if (!gfx_rendering2D) {
		PROF_ADD(LC_P_SETUP, t0);
		PROF_COUNT(LC_C_POLYS, 1);
	}
}
#else
#define draw_polygon draw_polygon_body
#endif

/*########################################################################################################################*
*-----------------------------------------------------------3D quads------------------------------------------------------*
*#########################################################################################################################*/
/* Guard band: |x|, |y| up to guard * w are rasterized directly, which keeps every screen
 * coordinate (28.4) below 2^15 in magnitude; 6 at the default 288x216, set by the viewport. */
static int32_t guard = 6;
#define GUARD guard
#define OC_L	0x01
#define OC_R	0x02
#define OC_B	0x04
#define OC_T	0x08
#define OC_N	0x10
#define OC_GL	0x40
#define OC_GR	0x80
#define OC_GB	0x100
#define OC_GT	0x200

static CC_INLINE int outcode(const CV *v)
{
	int c = 0;
	int32_t w = v->w, gw = w * GUARD;

	if (v->z < 0) c |= OC_N;
	if (v->x < -w) c |= OC_L;
	if (v->x > w) c |= OC_R;
	if (v->y < -w) c |= OC_B;
	if (v->y > w) c |= OC_T;
	if (v->x < -gw) c |= OC_GL;
	if (v->x > gw) c |= OC_GR;
	if (v->y < -gw) c |= OC_GB;
	if (v->y > gw) c |= OC_GT;
	return c;
}

/* (x*a + y*b + z*c) >> 16 with a 64-bit sum. On the 74Kc: mult + 2 madd into HI/LO (GCC
 * otherwise splits this into separate 64-bit products with manual carries and spills). */
#if defined __mips__ && __mips_isa_rev >= 1
static CC_INLINE int32_t dot3(int32_t x, int32_t y, int32_t z, int32_t a, int32_t b, int32_t c)
{
	int32_t lo, hi;

	__asm__("mult	%2, %3\n\tmadd	%4, %5\n\tmadd	%6, %7\n\tmflo	%0\n\tmfhi	%1"
		: "=r"(lo), "=r"(hi) : "r"(x), "r"(a), "r"(y), "r"(b), "r"(z), "r"(c) : "hi", "lo");
	return (int32_t)(((uint32_t)lo >> 16) | ((uint32_t)hi << 16));
}
#else
static CC_INLINE int32_t dot3(int32_t x, int32_t y, int32_t z, int32_t a, int32_t b, int32_t c)
{
	return (int32_t)(((int64_t)x * a + (int64_t)y * b + (int64_t)z * c) >> 16);
}
#endif

/* Two dot products at once on two of the DSP ASE's four accumulators: 6 multiply-accumulates
 * in flight instead of one dependent chain (a whole vertex costs ~26 cycles on four
 * accumulators against ~52 on HI/LO alone, measured). extr.w = (sum >> 16), truncated like the
 * C version, so the results are identical. */
#if defined __mips_dspr2
static CC_INLINE void dot3x2(int32_t x, int32_t y, int32_t z, int32_t a0, int32_t b0, int32_t c0,
			     int32_t a1, int32_t b1, int32_t c1, int32_t *r0, int32_t *r1)
{
	int32_t p, q;

	__asm__("mult	$ac1, %[x], %[a0]\n\tmult	$ac2, %[x], %[a1]\n\t"
		"madd	$ac1, %[y], %[b0]\n\tmadd	$ac2, %[y], %[b1]\n\t"
		"madd	$ac1, %[z], %[c0]\n\tmadd	$ac2, %[z], %[c1]\n\t"
		"extr.w	%[p], $ac1, 16\n\textr.w	%[q], $ac2, 16"
		: [p] "=r"(p), [q] "=r"(q)
		: [x] "r"(x), [y] "r"(y), [z] "r"(z), [a0] "r"(a0), [b0] "r"(b0), [c0] "r"(c0),
		  [a1] "r"(a1), [b1] "r"(b1), [c1] "r"(c1)
		: "$ac1hi", "$ac1lo", "$ac2hi", "$ac2lo");
	*r0 = p;
	*r1 = q;
}
#else
static CC_INLINE void dot3x2(int32_t x, int32_t y, int32_t z, int32_t a0, int32_t b0, int32_t c0,
			     int32_t a1, int32_t b1, int32_t c1, int32_t *r0, int32_t *r1)
{
	*r0 = dot3(x, y, z, a0, b0, c0);
	*r1 = dot3(x, y, z, a1, b1, c1);
}
#endif

static CC_INLINE void transform(CV *o, const int32_t *pos)
{
	int32_t x = pos[0], y = pos[1], z = pos[2];

	o->x = dot3(x, y, z, mvp[0][0], mvp[1][0], mvp[2][0]) + mvp[3][0];
	o->y = dot3(x, y, z, mvp[0][1], mvp[1][1], mvp[2][1]) + mvp[3][1];
	o->z = dot3(x, y, z, mvp[0][2], mvp[1][2], mvp[2][2]) + mvp[3][2];
	o->w = dot3(x, y, z, mvp[0][3], mvp[1][3], mvp[2][3]) + mvp[3][3];
}

static CC_INLINE void project(SV *s, const CV *c)
{
	int32_t w = c->w < 4096 ? 4096 : c->w, iw = recip40(w);
	int32_t xn = MUL_SHR(c->x, iw, 24), yn = MUL_SHR(c->y, iw, 24);

	s->x = cx16 + MUL_SHR(xn, hw16, 16);
	s->y = cy16 - MUL_SHR(yn, hh16, 16);
	s->iw = iw;
	s->U = MUL_SHR(c->u, iw, 24);
	s->V = MUL_SHR(c->v, iw, 24);
}

/* signed distance to clip plane k (keep >= 0) */
static CC_INLINE int64_t plane_dist(const CV *v, int k)
{
	switch (k) {
	case 0: return v->z;
	case 1: return (int64_t)v->x + (int64_t)v->w * GUARD;
	case 2: return (int64_t)v->w * GUARD - v->x;
	case 3: return (int64_t)v->y + (int64_t)v->w * GUARD;
	default: return (int64_t)v->w * GUARD - v->y;
	}
}

static int clip_plane(CV *out, const CV *in, int n, int k)
{
	int i, m = 0;

	for (i = 0; i < n; i++) {
		const CV *a = &in[i], *b = &in[i + 1 == n ? 0 : i + 1];
		int64_t da = plane_dist(a, k), db = plane_dist(b, k);

		if (da >= 0)
			out[m++] = *a;
		if ((da >= 0) != (db >= 0) && m < MAX_POLY) {
			int32_t t = (int32_t)((da << 16) / (da - db));	/* .16, 0..1 */
			CV *o = &out[m++];

#define LERP(f) o->f = a->f + (int32_t)(((int64_t)(b->f - a->f) * t) >> 16)
			LERP(x); LERP(y); LERP(z); LERP(w); LERP(u); LERP(v);
#undef LERP
		}
	}
	return m;
}

static SpanFunc span_for_state_(cc_bool textured)
{
	int ca = PackedCol_A(poly_col);

	if (!col_write)
		return gfx_depthTest && gfx_depthWrite && !gfx_alphaTest ? span_depth : span_generic;
	if (!textured || !gfx_depthTest)
		return span_generic;
	if (gfx_depthWrite && !gfx_alphaBlend) {
		int r = PackedCol_R(poly_col), g = PackedCol_G(poly_col), b = PackedCol_B(poly_col);
		int shade = r == 255 && g == 255 && b == 255 && ca == 255 ? 0 : r == g && g == b ? 1 : 2;

		poly_grey = (uint32_t)r;
		if (!gfx_alphaTest)
			return shade == 0 ? span_opaque_w : shade == 1 ? span_opaque_g : span_opaque_c;
		poly_athr = ca ? (32768 + ca - 1) / ca : 256;	/* smallest alpha with a * ca >> 8 >= 0x80 */
		return shade == 0 ? span_atest_w : shade == 1 ? span_atest_g : span_atest_c;
	}
	if (!gfx_depthWrite && gfx_alphaBlend && !gfx_alphaTest)
		return span_blend;
	if (gfx_depthWrite && gfx_alphaBlend && !gfx_alphaTest)
		return span_blendw;
	return span_generic;
}

static SpanFunc span_for_state(cc_bool textured)
{
	SpanFunc f = span_for_state_(textured);

#ifdef LC_PROF
	PROF_SPAN(f == span_depth ? LC_P_SPAN_DEPTH : f == span_blend || f == span_blendw ? LC_P_SPAN_BLEND : f == span_generic ? LC_P_SPAN_GENERIC :
		  (f == span_atest_w || f == span_atest_g || f == span_atest_c) ? LC_P_SPAN_ATEST : LC_P_SPAN_OPAQUE);
#endif
	return f;
}

static void draw_quad3d(const char *base, int stride, cc_bool textured)
{
	CV cv[4], ca[MAX_POLY], cbv[MAX_POLY];
	SV sv[MAX_POLY];
	int i, n, c_and, c_or;
	int32_t m0 = mvp[0][0], m1 = mvp[1][0], m2 = mvp[2][0], m3 = mvp[3][0];
	int32_t w0 = mvp[0][3], w1 = mvp[1][3], w2 = mvp[2][3], w3 = mvp[3][3];

	/* Most quads that reach here are outside the frustum (chunks are culled whole). Reject
	 * them early: x and w first (left/right planes), then y, then z. */
#pragma GCC unroll 4
	for (i = 0; i < 4; i++) {
		const int32_t *pos = (const int32_t *)(base + i * stride);

		dot3x2(pos[0], pos[1], pos[2], m0, m1, m2, w0, w1, w2, &cv[i].x, &cv[i].w);
		cv[i].x += m3;
		cv[i].w += w3;
	}
	if ((cv[0].x < -cv[0].w && cv[1].x < -cv[1].w && cv[2].x < -cv[2].w && cv[3].x < -cv[3].w) ||
	    (cv[0].x > cv[0].w && cv[1].x > cv[1].w && cv[2].x > cv[2].w && cv[3].x > cv[3].w))
		return;
	m0 = mvp[0][1]; m1 = mvp[1][1]; m2 = mvp[2][1]; m3 = mvp[3][1];
	w0 = mvp[0][2]; w1 = mvp[1][2]; w2 = mvp[2][2]; w3 = mvp[3][2];
#pragma GCC unroll 4
	for (i = 0; i < 4; i++) {
		const int32_t *pos = (const int32_t *)(base + i * stride);

		dot3x2(pos[0], pos[1], pos[2], m0, m1, m2, w0, w1, w2, &cv[i].y, &cv[i].z);
		cv[i].y += m3;
		cv[i].z += w3;
	}
	if ((cv[0].y < -cv[0].w && cv[1].y < -cv[1].w && cv[2].y < -cv[2].w && cv[3].y < -cv[3].w) ||
	    (cv[0].y > cv[0].w && cv[1].y > cv[1].w && cv[2].y > cv[2].w && cv[3].y > cv[3].w))
		return;
	c_and = ~0;
	c_or = 0;
#pragma GCC unroll 4
	for (i = 0; i < 4; i++) {
		int c;

		c = outcode(&cv[i]);
		c_and &= c;
		c_or |= c;
	}
	/* entirely outside one side plane, or behind the near plane: invisible. Nothing is cut at
	 * the far plane (as in SoftGPU): there is no fog to hide that seam, and the horizon
	 * (water, bedrock) only reaches as far as the view distance anyway. */
	if (c_and & (OC_L | OC_R | OC_B | OC_T | OC_N))
		return;
#pragma GCC unroll 4
	for (i = 0; i < 4; i++) {
		if (textured) {			/* texture repeats: 32-bit wrap-around is harmless */
			const FxTextured *t = (const FxTextured *)(base + i * stride);

			cv[i].u = (int32_t)((uint32_t)(t->u + tex_off_u) * (uint32_t)tex_w);
			cv[i].v = (int32_t)((uint32_t)(t->v + tex_off_v) * (uint32_t)tex_h);
		} else {
			cv[i].u = cv[i].v = 0;
		}
	}
	poly_col = ((const FxColoured *)base)->c;
	poly_tex = textured;

	if (!(c_or & (OC_N | OC_GL | OC_GR | OC_GB | OC_GT))) {
		n = 4;
#pragma GCC unroll 4
		for (i = 0; i < 4; i++)
			project(&sv[i], &cv[i]);
	} else {
		CV *in = cv, *out = ca;
		static const int bits[5] = { OC_N, OC_GL, OC_GR, OC_GB, OC_GT };

		n = 4;
		for (i = 0; i < 5 && n >= 3; i++) {
			if (!(c_or & bits[i]))
				continue;
			n = clip_plane(out, in, n, i);
			in = out;
			out = out == ca ? cbv : ca;
		}
		if (n < 3)
			return;
		for (i = 0; i < n; i++)
			project(&sv[i], &in[i]);
	}
	if (face_culling) {			/* same convention as SoftGPU: CCW in screen space is front */
#if defined __mips_dspr2
		int64_t a = MUL2_SUB(sv[0].x, sv[1].y, sv[1].x, sv[0].y);	/* one accumulator */

		for (i = 1; i < n; i++) {
			const SV *p = &sv[i], *q = &sv[i + 1 == n ? 0 : i + 1];

			a = __builtin_mips_msub(__builtin_mips_madd(a, p->x, q->y), q->x, p->y);
		}
#else
		int64_t a = 0;

		for (i = 0; i < n; i++) {
			const SV *p = &sv[i], *q = &sv[i + 1 == n ? 0 : i + 1];

			a += (int64_t)p->x * q->y - (int64_t)q->x * p->y;
		}
#endif
		if (a > 0)
			return;
	}
	draw_polygon(sv, n, span_for_state(textured), true);
}

/*########################################################################################################################*
*-----------------------------------------------------------2D quads------------------------------------------------------*
*#########################################################################################################################*/
static void draw_rect2d(const char *base, int stride, cc_bool textured)
{
	const FxColoured *v0 = (const FxColoured *)base, *v2 = (const FxColoured *)(base + 2 * stride);
	const FxColoured *v3 = (const FxColoured *)(base + 3 * stride);
	int x0 = (v0->x + 32767) >> 16, y0 = (v0->y + 32767) >> 16;	/* pixel centres inside */
	int x1 = (v2->x + 32767) >> 16, y1 = (v2->y + 32767) >> 16;
	int w = x1 - x0, h = y1 - y0, y;
	int32_t u0 = 0, v0t = 0, du = 0, dv = 0;
	PackedCol top = v0->c, bottom = v3->c;

	if (w <= 0 || h <= 0)
		return;
	if (textured) {
		const FxTextured *t0 = (const FxTextured *)v0, *t2 = (const FxTextured *)v2;

		u0 = (int32_t)((int64_t)t0->u * tex_w);
		v0t = (int32_t)((int64_t)t0->v * tex_h);
		du = (int32_t)(((int64_t)t2->u * tex_w - u0) / w);
		dv = (int32_t)(((int64_t)t2->v * tex_h - v0t) / h);
		u0 += du >> 1;			/* sample at pixel centres */
		v0t += dv >> 1;
	}
	poly_tex = textured;
	g_dU = du;
	g_dV = 0;
	for (y = y0; y < y1; y++) {
		int xs = x0 < sc_x0 ? sc_x0 : x0, xe = x1 > sc_x1 ? sc_x1 : x1;

		if (y < sc_y0 || y >= sc_y1 || xs >= xe)
			continue;
		if (top != bottom) {			/* vertical gradient */
			int k = (y - y0) * 256 / h;

			poly_col = PackedCol_Make(
				PackedCol_R(top) + ((PackedCol_R(bottom) - PackedCol_R(top)) * k >> 8),
				PackedCol_G(top) + ((PackedCol_G(bottom) - PackedCol_G(top)) * k >> 8),
				PackedCol_B(top) + ((PackedCol_B(bottom) - PackedCol_B(top)) * k >> 8),
				PackedCol_A(top) + ((PackedCol_A(bottom) - PackedCol_A(top)) * k >> 8));
		} else {
			poly_col = top;
		}
		span_2d(y, xs, xe, 0, u0 + du * (xs - x0), v0t + dv * (y - y0));
	}
}

static void draw_quad2d(const char *base, int stride, cc_bool textured)
{
	SV sv[4];
	int i;

	for (i = 0; i < 4; i++) {
		const FxColoured *p = (const FxColoured *)(base + i * stride);

		int32_t x = p->x >> 12, y = p->y >> 12;	/* 16.16 pixels -> 28.4 */

		/* UI quads are on screen; anything far off would break the 32-bit edge maths */
		sv[i].x = x < -16000 ? -16000 : x > 16000 ? 16000 : x;
		sv[i].y = y < -16000 ? -16000 : y > 16000 ? 16000 : y;
		sv[i].iw = 0;
		if (textured) {
			const FxTextured *t = (const FxTextured *)p;

			sv[i].U = (int32_t)((int64_t)t->u * tex_w);
			sv[i].V = (int32_t)((int64_t)t->v * tex_h);
		} else {
			sv[i].U = sv[i].V = 0;
		}
	}
	poly_col = ((const FxColoured *)base)->c;
	poly_tex = textured;
	draw_polygon(sv, 4, span_2d, false);
}

static CC_INLINE cc_bool is_rect(const char *base, int stride)
{
	const FxColoured *a = (const FxColoured *)base, *b = (const FxColoured *)(base + stride);
	const FxColoured *c = (const FxColoured *)(base + 2 * stride), *d = (const FxColoured *)(base + 3 * stride);

	return a->y == b->y && b->x == c->x && c->y == d->y && d->x == a->x && a->x < b->x && a->y < d->y;
}

/* Box entirely on the outer side of one frustum plane? The plane value is taken at the box
 * corner that maximises it; dot3() floors one 64-bit sum where the per-vertex test floors two
 * (x and w), so a margin of a few units keeps this strictly more conservative than that test:
 * a skipped quad is one the per-quad test would have dropped anyway. */
static CC_INLINE cc_bool box_outside(const struct vb_box *b)
{
	int k;

	for (k = 0; k < 5; k++) {
		const int32_t *pl = planes[k];
		int32_t x = pl[0] >= 0 ? b->mx[0] : b->mn[0];
		int32_t y = pl[1] >= 0 ? b->mx[1] : b->mn[1];
		int32_t z = pl[2] >= 0 ? b->mx[2] : b->mn[2];

		if (dot3(x, y, z, pl[0], pl[1], pl[2]) + pl[3] < -8)
			return true;
	}
	return false;
}

/* Occlusion test of a group's box (section "Occlusion culling"): its corners projected like
 * vertices give the screen rectangle its quads can touch, the nearest corner the largest 1/w. */
static cc_bool group_hidden(const struct vb_box *b)
{
	int32_t cx[8], cy[8], cw[8], xmin = INT32_MAX, xmax = INT32_MIN, ymin = INT32_MAX, ymax = INT32_MIN;
	int32_t wmin = INT32_MAX;
	int c, k, n;

	OCC_STAT(0, 1);
	/* clip x, y, w of the corners: the minimum corner plus the box's edges along x, y, z */
	dot3x2(b->mn[0], b->mn[1], b->mn[2], mvp[0][0], mvp[1][0], mvp[2][0], mvp[0][3], mvp[1][3], mvp[2][3], &cx[0], &cw[0]);
	cx[0] += mvp[3][0];
	cw[0] += mvp[3][3];
	cy[0] = dot3(b->mn[0], b->mn[1], b->mn[2], mvp[0][1], mvp[1][1], mvp[2][1]) + mvp[3][1];
	for (k = 0, n = 1; k < 3; k++, n <<= 1) {
		int32_t d = b->mx[k] - b->mn[k];
		int32_t ex = (int32_t)(((int64_t)d * mvp[k][0]) >> 16), ey = (int32_t)(((int64_t)d * mvp[k][1]) >> 16);
		int32_t ew = (int32_t)(((int64_t)d * mvp[k][3]) >> 16);

		for (c = 0; c < n; c++) {
			cx[n + c] = cx[c] + ex;
			cy[n + c] = cy[c] + ey;
			cw[n + c] = cw[c] + ew;
		}
	}
	for (c = 0; c < 8; c++) {
		int32_t w = cw[c], iw, xn, yn, sx, sy;

		if (w < 8192)
			return false;		/* near the eye's plane: no useful bound */
		wmin = w < wmin ? w : wmin;
		iw = recip40(w);
		/* x/w, y/w (16.16) kept within one screen beyond each edge: still off-screen */
		{	/* clamped while still 64-bit: far map-edge corners would wrap in 32 bits */
			int64_t x64 = ((int64_t)cx[c] * iw) >> 24, y64 = ((int64_t)cy[c] * iw) >> 24;

			xn = (int32_t)(x64 < -(1 << 17) ? -(1 << 17) : x64 > (1 << 17) ? (1 << 17) : x64);
			yn = (int32_t)(y64 < -(1 << 17) ? -(1 << 17) : y64 > (1 << 17) ? (1 << 17) : y64);
		}
		sx = cx16 + MUL_SHR(xn, hw16, 16);
		sy = cy16 - MUL_SHR(yn, hh16, 16);
		xmin = sx < xmin ? sx : xmin;
		xmax = sx > xmax ? sx : xmax;
		ymin = sy < ymin ? sy : ymin;
		ymax = sy > ymax ? sy : ymax;
	}
	/* 28.4 -> pixels, with a pixel and a half to spare (the edges above are rounded) */
	if (!zt_hidden((xmin - 24) >> 4, (ymin - 24) >> 4, (xmax + 24) >> 4, (ymax + 24) >> 4, recip40(wmin - 64)))
		return false;
	OCC_STAT(1, 1);
	return true;
}

static void DrawQuads(int start, int count, DrawHints hints)
{
	const char *base = (const char *)gfx_vertices + start * gfx_stride;
	cc_bool textured = gfx_format == VERTEX_FORMAT_TEXTURED;
	const struct vb_head *h = gfx_rendering2D ? NULL : vb_head_of(gfx_vertices);
	int i, q0 = start / 4, nq = count / 4;

	if (!gfx_vertices)
		return;
	if (!tex_px)
		Gfx_BindTexture(NULL);
	for (i = 0; i < nq; i++, base += 4 * gfx_stride) {
		if (h && !((q0 + i) % CLQ) && i + CLQ <= nq && (uint32_t)(q0 + i + CLQ) * 4 <= h->valid) {
			const struct vb_box *b = &h->box[(q0 + i) / CLQ];
			cc_bool skip = box_outside(b);

			if (!skip && (occ_mode & 1) && gfx_depthTest && zt_min && group_hidden(b)) {
#ifdef LC_OCC_CHECK
				int k;

				chk_busy = true;
				chk_save(0, 0, fb_w - 1, fb_h - 1);
				for (k = 0; k < CLQ; k++)
					draw_quad3d(base + k * 4 * gfx_stride, gfx_stride, textured);
				chk_compare("group");
				chk_busy = false;
#endif
				skip = true;
			}
			if (skip) {
				PROF_COUNT(LC_C_CULLED, CLQ);
				i += CLQ - 1;
				base += (CLQ - 1) * 4 * gfx_stride;
				continue;
			}
		}
		PROF_T(t0);

		/* vertex data streams from DRAM: fetch the quad ~3 ahead (a textured quad = 3 lines) */
		LC_PREFETCH(base + 256);
		LC_PREFETCH(base + 288);
		LC_PREFETCH(base + 320);
		if (!gfx_rendering2D) {
			draw_quad3d(base, gfx_stride, textured);
			PROF_ADD(LC_P_XFORM, t0);
			PROF_COUNT(LC_C_QUADS, 1);
			continue;
		}
		if ((hints & (DRAW_HINT_SPRITE | DRAW_HINT_RECT)) && is_rect(base, gfx_stride))
			draw_rect2d(base, gfx_stride, textured);
		else
			draw_quad2d(base, gfx_stride, textured);
		PROF_ADD(LC_P_2D, t0);
	}
}

static void SetVertexFormat(VertexFormat fmt) { }
void Gfx_DrawVb_Lines(int verticesCount) { }

void Gfx_DrawVb_IndexedTris_Range(int verticesCount, int startVertex, DrawHints hints)
{
	DrawQuads(startVertex, verticesCount, hints);
}

void Gfx_DrawVb_IndexedTris(int verticesCount)
{
	DrawQuads(0, verticesCount, DRAW_HINT_NONE);
}

void Gfx_DrawIndexedTris_T2fC4b(int verticesCount, int startVertex, DrawHints hints)
{
	DrawQuads(startVertex, verticesCount, hints);
}

/*########################################################################################################################*
*---------------------------------------------------------Other/Misc------------------------------------------------------*
*#########################################################################################################################*/
static cc_bool had_fog;

void Gfx_Begin2D(int width, int height)
{
	scpu_end();				/* 2D draws over the whole 3D picture */
	gfx_rendering2D = true;
	Gfx_SetDepthTest(false);
	Gfx_SetDepthWrite(false);
	Gfx_SetAlphaBlending(true);
	had_fog = Gfx_GetFog();
	if (had_fog)
		Gfx_SetFog(false);
}

void Gfx_End2D(void)
{
	gfx_rendering2D = false;
	Gfx_SetDepthTest(true);
	Gfx_SetDepthWrite(true);
	Gfx_SetAlphaBlending(false);
	if (had_fog)
		Gfx_SetFog(true);
}

static BitmapCol *CB_GetRow(struct Bitmap *bmp, int y, void *ctx) { return cbuf + fb_w * y; }

cc_result Gfx_TakeScreenshot(struct Stream *output)
{
	struct Bitmap bmp;

	scpu_end();
	Bitmap_Init(bmp, fb_w, fb_h, NULL);
	return Png_Encode(&bmp, output, CB_GetRow, false, NULL);
}

cc_bool Gfx_WarnIfNecessary(void) { return false; }
cc_bool Gfx_GetUIOptions(struct MenuOptionsScreen *s) { return false; }
void Gfx_BeginFrame(void) { }

#ifdef LC_FRAME_HASH
#include <stdio.h>
#endif
void Gfx_EndFrame(void)
{
	Rect2D r;

	r.x = 0;
	r.y = 0;
	r.width = fb_w;
	r.height = fb_h;
	scpu_end();
#ifdef LC_FRAME_HASH	/* test build: a hash of the 32-bit colour and depth buffers of every frame */
	{
		uint32_t hc = 2166136261u, hd = 2166136261u;
		int k_;

		scpu_end();
		for (k_ = 0; k_ < fb_w * fb_h; k_++) {
			hc = (hc ^ cbuf[k_]) * 16777619u;
			hd = (hd ^ (uint32_t)dbuf[k_]) * 16777619u;
		}
		fprintf(stderr, "luxcube: HASH %08x %08x\n", (unsigned)hc, (unsigned)hd);
	}
#endif
	Window_DrawFramebuffer(r, &fb_bmp);
}

void Gfx_SetVSync(cc_bool vsync) { gfx_vsync = vsync; }

void Gfx_OnWindowResize(int width, int height)
{
	static cc_bool scpu_tried;
	const char *mode = getenv("LUXCUBE_SCPU");
	cc_bool enable = mode ? strcmp(mode, "0") != 0 : (width == 384 && height == 216);

	scpu_end();
	if (dbuf)
		DestroyBuffers();
	fb_w = width;
	fb_h = height;
	Window_AllocFramebuffer(&fb_bmp, width, height);
	cbuf = fb_bmp.scan0;
	dbuf = (int32_t *)Mem_Alloc(width * height, 4, "depth buffer");
	zt_alloc();
	Gfx_SetViewport(0, 0, width, height);
	Gfx_SetScissor(0, 0, width, height);
	if (!enable) {
		lc_gfx_scpu_stop();
		scpu_tried = false;
	} else if (!scpu_tried) {
		scpu_tried = true;
		scpu_start();
	}
	scpu_layout();
}

void Gfx_SetViewport(int x, int y, int w, int h)
{
	int32_t m;

	cx16 = (x * 2 + w) * 8;
	cy16 = (y * 2 + h) * 8;
	hw16 = w * 8;
	hh16 = h * 8;
	m = hw16 > hh16 ? hw16 : hh16;
	guard = m ? 16000 / m - 1 : 6;		/* centre + guard * half size stays below 16000 */
	guard = guard < 1 ? 1 : guard > 6 ? 6 : guard;
}

void Gfx_SetScissor(int x, int y, int w, int h)
{
	sc_x0 = x < 0 ? 0 : x;
	sc_y0 = y < 0 ? 0 : y;
	sc_x1 = x + w > fb_w ? fb_w : x + w;
	sc_y1 = y + h > fb_h ? fb_h : y + h;
}

void Gfx_GetApiInfo(cc_string *info)
{
	String_AppendConst(info, "-- Using luxcube fixed-point software renderer --\n");
	PrintMaxTextureInfo(info);
}

cc_bool Gfx_TryRestoreContext(void) { return true; }
#endif
