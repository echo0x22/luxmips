/* SPDX-License-Identifier: GPL-2.0-only */
/* luxanti video driver: a fixed-point software renderer as an IrrlichtMt driver for Luanti.
 *
 * The VF320's 74Kc has no FPU; the binary is soft-float, so every float operation is a library
 * call of 50-80 instructions. Everything per vertex and per pixel here is integer, in the
 * spirit of luxcube's lc_gfx.c (whose rasterizer core this reuses):
 *
 *  - matrices are converted from float to 16.16 by bit manipulation (no float arithmetic);
 *    view x projection once when either changes; a world matrix that is a pure translation
 *    (every map block) is folded in with 12 integer multiplies;
 *  - vertex positions and texture coordinates are read as IEEE bits and shifted into 16.16;
 *    transform = 32x32->64 bit multiply-accumulate (mult/madd);
 *  - Luanti's map meshes are lists of quads (two triangles 0,1,2 / 2,3,0): such pairs are
 *    drawn as one convex polygon; colour (light) and fog are flat per polygon (as with
 *    smooth_lighting = false, the default here);
 *  - clipping against the near plane and a guard band only; 1/w depth; perspective-correct
 *    texturing every 16 pixels; spans specialised for opaque, alpha-tested and blended.
 *
 * Luanti draws with GLSL shaders; this driver reports itself as the NULL driver, so Luanti
 * hands it plain base materials instead (shader.cpp). luxanti's patch maps each shader name to
 * one of our material types, which tells the driver which lighting model the shader would
 * have applied: nodes_shader decodes the light baked into the vertex colour (alpha = sunlight
 * share) with the current day light (another patch passes the day/night ratio), object_shader
 * also multiplies by the material colour and a directional ambient term, inventory/selection
 * shaders are plain texture x vertex colour, stars take the material colour. Fog is linear in
 * view depth, flat per polygon.
 *
 * 2D (GUI, HUD, fonts) is drawn directly in pixel coordinates. */
#include "CNullDriver.h"
#include "IMaterialRenderer.h"
#include "CImage.h"
#include "S3DVertex.h"
#include "SMaterial.h"
#include "IVertexBuffer.h"
#include "CVertexBuffer.h"
#include "IIndexBuffer.h"
#include "IMesh.h"
#include "IMeshBuffer.h"
#include "os.h"
#include "luxanti.h"
#include "la_irr.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

namespace video
{

/*########################################################################################################################*
*---------------------------------------------------------Fixed point-----------------------------------------------------*
*#########################################################################################################################*/
/* IEEE single -> fixed point with 'frac' fraction bits, truncating towards zero, saturating */
static inline int32_t f2fx(const void *fp, int frac)
{
	uint32_t b, m;
	int e, sh;
	int32_t r;

	memcpy(&b, fp, 4);
	e = (int)((b >> 23) & 0xFF);
	if (!e)
		return 0;
	m = (b & 0x7FFFFF) | 0x800000;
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

static inline int clz32(uint32_t x) { return x ? __builtin_clz(x) : 32; }

/* 2^40 / w for w > 0 (w in 16.16 -> 1/w in .24), ~17 significant bits, one 32-bit divide */
static inline int32_t recip40(int32_t w)
{
	uint32_t uw = (uint32_t)w, q;
	int s = 16 - clz32(uw);

	if (s >= 0)
		q = 0xFFFFFFFFu / (uw >> s);
	else
		q = 0xFFFFFFFFu / (uw << -s);
	s = 8 - s;
	if (s >= 0)
		return s >= 15 ? INT32_MAX : (int32_t)(q << s) < 0 ? INT32_MAX : (int32_t)(q << s);
	return (int32_t)(q >> -s);
}

typedef struct { uint32_t r; int sh; } Recip;

static inline Recip recip_make(uint32_t den)
{
	Recip q;
	int s = clz32(den);

	q.r = 0xFFFFFFFFu / ((den << s) >> 16);
	q.sh = 44 - s;
	return q;
}

static inline int32_t recip_apply(int64_t num, Recip q)
{
	int sh = q.sh;

	while (num >= ((int64_t)1 << 45) || num <= -((int64_t)1 << 45)) {
		num >>= 2;
		sh -= 2;
	}
	if (sh < 0)
		return (int32_t)((num * (int64_t)q.r) << -sh);
	return (int32_t)((num * (int64_t)q.r) >> sh);
}

/* (x*a + y*b + z*c) >> 16 with a 64-bit sum: mult + 2 madd on the 74Kc */
#if defined __mips__ && __mips_isa_rev >= 1
static inline int32_t dot3(int32_t x, int32_t y, int32_t z, int32_t a, int32_t b, int32_t c)
{
	int32_t lo, hi;

	__asm__("mult	%2, %3\n\tmadd	%4, %5\n\tmadd	%6, %7\n\tmflo	%0\n\tmfhi	%1"
		: "=r"(lo), "=r"(hi) : "r"(x), "r"(a), "r"(y), "r"(b), "r"(z), "r"(c) : "hi", "lo");
	return (int32_t)(((uint32_t)lo >> 16) | ((uint32_t)hi << 16));
}
#else
static inline int32_t dot3(int32_t x, int32_t y, int32_t z, int32_t a, int32_t b, int32_t c)
{
	return (int32_t)(((int64_t)x * a + (int64_t)y * b + (int64_t)z * c) >> 16);
}
#endif

static inline int32_t fxmul(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b) >> 16); }

static inline u32 vertex_pitch(E_VERTEX_TYPE t)
{
	return t == EVT_2TCOORDS ? sizeof(S3DVertex2TCoords) : t == EVT_TANGENTS ? sizeof(S3DVertexTangents) :
	       sizeof(S3DVertex);
}

/*########################################################################################################################*
*-----------------------------------------------------------Textures------------------------------------------------------*
*#########################################################################################################################*/
class CLuxTexture : public ITexture
{
public:
	CLuxTexture(const io::path &name, E_TEXTURE_TYPE type, const core::dimension2d<u32> &size) :
			ITexture(name, type)
	{
		init(size);
		Px = (u32 *)calloc((size_t)size.Width * size.Height + 1, 4);
	}
	/* shares the pixels of an A8R8G8B8 image instead of copying them (Luanti keeps most of its
	 * source images anyway: one copy instead of two) */
	CLuxTexture(const io::path &name, E_TEXTURE_TYPE type, IImage *img) : ITexture(name, type)
	{
		init(img->getDimension());
		Img = img;
		Img->grab();
		Px = (u32 *)Img->getData();
	}
	~CLuxTexture() override
	{
		if (Img)
			Img->drop();
		else
			free(Px);
		free(Depth);
	}
	void *lock(E_TEXTURE_LOCK_MODE mode, u32 mipmapLevel, u32 layer, E_TEXTURE_LOCK_FLAGS lockFlags) override
	{
		return mipmapLevel ? nullptr : Px;
	}
	void unlock() override {}
	void regenerateMipMapLevels() override {}
	void init(const core::dimension2d<u32> &size)
	{
		DriverType = EDT_NULL;
		OriginalColorFormat = ColorFormat = ECF_A8R8G8B8;
		OriginalSize = Size = size;
		Pitch = size.Width * 4;
		HasMipMaps = false;
		W = (int)Size.Width;
		H = (int)Size.Height;
		Pot = W > 0 && H > 0 && !(W & (W - 1)) && !(H & (H - 1));
		Wm = W - 1;
		Hm = H - 1;
	}

	u32 *Px;
	IImage *Img = nullptr;		/* the image Px belongs to (shared), or none (own copy) */
	int32_t *Depth = nullptr;	/* render targets only */
	int W, H, Wm, Hm;
	bool Pot;
};

/* white 1x1 for untextured drawing */
static u32 white_px[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu };

/*########################################################################################################################*
*---------------------------------------------------Shading kinds, materials-----------------------------------------------*
*#########################################################################################################################*/
enum { K_PLAIN, K_NODE, K_OBJECT, K_INV, K_STARS, K_CLOUD, K_N };
#define N_BASE 5	/* EMT_SOLID .. EMT_ONETEXTURE_BLEND */

class CLuxMaterialRenderer : public IMaterialRenderer
{
public:
	CLuxMaterialRenderer(bool t) : T(t) {}
	bool isTransparent() const override { return T; }
	bool T;
};

static int mat_first = -1;		/* id of (K_NODE, EMT_SOLID); kinds follow in blocks of N_BASE */

/* day light from the day/night ratio (0..1000), as get_sunlight_color(), in 1/256 */
static int day_rg = 246, day_b = 271;

}	/* namespace video */

video::E_MATERIAL_TYPE luxanti_shader_material(const std::string &name, video::E_MATERIAL_TYPE base)
{
	using namespace video;
	int kind = K_PLAIN;

	if ((u32)base >= N_BASE || mat_first < 0)
		return base;
	if (name == "nodes_shader")
		kind = K_NODE;
	else if (name == "object_shader")
		kind = K_OBJECT;
	else if (name == "inventory_shader" || name == "selection_shader" || name == "fs_model_shader")
		kind = K_INV;
	else if (name == "stars_shader")
		kind = K_STARS;
	else if (name == "cloud_shader")
		kind = K_CLOUD;
	if (kind == K_PLAIN)
		return base;
	return (E_MATERIAL_TYPE)(mat_first + (kind - 1) * N_BASE + (int)base);
}

void luxanti_set_daynight_ratio(u32 ratio)
{
	/* rg = ratio/1000 - 0.04, b = 0.98 ratio/1000 + 0.078; in 1/256 */
	int rg = (int)(ratio * 256 / 1000) - 10;

	video::day_rg = rg < 0 ? 0 : rg;
	video::day_b = (int)(ratio * 251 / 1000) + 20;
}

namespace video
{

/*########################################################################################################################*
*--------------------------------------------------------Raster state-----------------------------------------------------*
*#########################################################################################################################*/
static u32 *cbuf;			/* current colour target */
static int32_t *dbuf;			/* current depth target (1/w, larger = nearer, 0 = far) */
static int fb_w, fb_h;			/* current target size (= pitch) */
static int sc_x0, sc_y0, sc_x1, sc_y1;	/* scissor (viewport), max exclusive */
static int32_t cx16, cy16, hw16, hh16;	/* viewport centre and half size, 28.4 */
static int32_t guard = 6;

/* benchmark statistics (la_driver_stats) */
static uint64_t n_polys, n_axis, n_xform, n_reject, n_back, n_drawn, n_pixels, n_calls, n_groups_out, n_compacted, n_affine;

static const u32 *tex_px = white_px;
static int tex_w = 1, tex_h = 1, tex_wm = 0, tex_hm = 0;
static bool tex_pot = true;

/* per polygon: colour factors 0..256, fog colour share added after shading, alpha 0..256 */
static uint32_t poly_mr, poly_mg, poly_mb, poly_ma, poly_add;
static uint32_t poly_athr;			/* alpha test: texel < this (as u32) is dropped */
static int32_t g_diw, g_dU, g_dV;

/* per draw call */
enum { B_NONE, B_ALPHA, B_ADD, B_MUL };
static int st_blend, st_atest, st_ztest, st_zwrite, st_cwrite, st_tex;

static inline u32 lerp_px(u32 dst, u32 src, uint32_t a)	/* a = 0..256 */
{
	uint32_t drb = dst & 0x00FF00FFu, dg = dst & 0x0000FF00u;
	uint32_t srb = src & 0x00FF00FFu, sg = src & 0x0000FF00u;

	drb = (drb + (((srb - drb) * a) >> 8)) & 0x00FF00FFu;
	dg = (dg + (((sg - dg) * a) >> 8)) & 0x0000FF00u;
	return 0xFF000000u | drb | dg;
}

/* texel x polygon colour (+ fog): grey light = one factor, two channels per multiply */
#define SHADE_GREY(t, m, add)	(((((((t) & 0x00FF00FFu) * (m)) >> 8) & 0x00FF00FFu) | \
				  (((((t) & 0x0000FF00u) * (m)) >> 8) & 0x0000FF00u)) + (add))
#define SHADE_COL(t, mr, mg, mb, add)	((((((((t) >> 16) & 255u) * (mr)) >> 8) << 16) |	\
					  ((((((t) >> 8) & 255u) * (mg)) >> 8) << 8) |	\
					  ((((t) & 255u) * (mb)) >> 8)) + (add))

static inline u32 shade_px(u32 t)
{
	return SHADE_COL(t, poly_mr, poly_mg, poly_mb, poly_add);
}

/*########################################################################################################################*
*--------------------------------------------------------Rasterizer-------------------------------------------------------*
*#########################################################################################################################*/
/* clip-space vertex: x, y, z, w in 16.16; u, v in texels 16.16 */
typedef struct { int32_t x, y, z, w, u, v, r, g, b; } CV;	/* r, g, b: spare (drawPoly: g = a sky cell corner's colour) */
/* screen vertex: x, y in 28.4 sub-pixels; iw = 1/w in .24; U, V = u * iw */
typedef struct { int32_t x, y, iw, U, V, R, G, B; } SV;	/* R, G: u, v for affine spans (project); B unused */
#define MAX_POLY 12

static inline int32_t persp(int32_t U, uint32_t rec) { return (int32_t)(((int64_t)U * rec) >> 16); }
static inline uint32_t persp_rec(int32_t iw)
{
	uint32_t d = (uint32_t)iw >> 8;

	return 0xFFFFFFFFu / (d ? d : 1);
}
static const int32_t inv_n[17] = { 0, 65536, 32768, 21846, 16384, 13108, 10923, 9363, 8192, 7282, 6554,
				    5958, 5462, 5042, 4682, 4370, 4096 };

static inline u32 fetch(int32_t u, int32_t v)
{
	if (tex_pot)
		return tex_px[((v >> 16) & tex_hm) * tex_w + ((u >> 16) & tex_wm)];
	int x = u >> 16, y = v >> 16;

	x = x < 0 ? 0 : x > tex_wm ? tex_wm : x;
	y = y < 0 ? 0 : y > tex_hm ? tex_hm : y;
	return tex_px[y * tex_w + x];
}

/* Textured, depth test + write, perspective-correct every 16 pixels (POT textures). */
#define SPAN_TEXTURED(name, ATEST, SHADE)						\
static void name(int y, int x0, int x1, int32_t iw, int32_t U, int32_t V)		\
{											\
	u32 *cb = cbuf + y * fb_w;							\
	int32_t *db = dbuf + y * fb_w;							\
	const u32 *tp = tex_px;								\
	const int tw = tex_w, wm = tex_wm, hm = tex_hm;					\
	const uint32_t athr = poly_athr, mr = poly_mr, mg = poly_mg, mb = poly_mb, add = poly_add; \
	const int32_t diw = g_diw, dU = g_dU, dV = g_dV;				\
	uint32_t rec = persp_rec(iw);							\
	int32_t u = persp(U, rec), v = persp(V, rec);					\
	(void)athr; (void)mg; (void)mb;							\
											\
	while (x0 < x1) {								\
		int n = x1 - x0 > 16 ? 16 : x1 - x0, i;					\
		int32_t iw_e = iw + diw * n, U_e = U + dU * n, V_e = V + dV * n;	\
		int32_t u_e, v_e, du, dv;						\
											\
		rec = persp_rec(iw_e);							\
		u_e = persp(U_e, rec);							\
		v_e = persp(V_e, rec);							\
		du = n == 16 ? (u_e - u) >> 4 : (int32_t)(((int64_t)(u_e - u) * inv_n[n]) >> 16); \
		dv = n == 16 ? (v_e - v) >> 4 : (int32_t)(((int64_t)(v_e - v) * inv_n[n]) >> 16); \
		for (i = 0; i < n; i++, x0++, iw += diw, u += du, v += dv) {		\
			u32 t;								\
											\
			if (iw < db[x0])						\
				continue;						\
			t = tp[((v >> 16) & hm) * tw + ((u >> 16) & wm)];		\
			if (ATEST && t < athr)						\
				continue;						\
			db[x0] = iw;							\
			cb[x0] = SHADE | 0xFF000000u;					\
		}									\
		iw = iw_e; U = U_e; V = V_e; u = u_e; v = v_e;				\
	}										\
}

/* the same without perspective correction: U, V are texel coordinates (16.16), stepped
 * linearly - for polygons whose depth hardly changes, or that are a few pixels small */
#define SPAN_AFFINE(name, ATEST, SHADE)							\
static void name(int y, int x0, int x1, int32_t iw, int32_t u, int32_t v)		\
{											\
	u32 *cb = cbuf + y * fb_w;							\
	int32_t *db = dbuf + y * fb_w;							\
	const u32 *tp = tex_px;								\
	const int tw = tex_w, wm = tex_wm, hm = tex_hm;					\
	const uint32_t athr = poly_athr, mr = poly_mr, mg = poly_mg, mb = poly_mb, add = poly_add; \
	const int32_t diw = g_diw, du = g_dU, dv = g_dV;				\
	(void)athr; (void)mg; (void)mb;							\
											\
	for (; x0 < x1; x0++, iw += diw, u += du, v += dv) {				\
		u32 t;									\
											\
		if (iw < db[x0])							\
			continue;							\
		t = tp[((v >> 16) & hm) * tw + ((u >> 16) & wm)];			\
		if (ATEST && t < athr)							\
			continue;							\
		db[x0] = iw;								\
		cb[x0] = SHADE | 0xFF000000u;						\
	}										\
}

SPAN_AFFINE(span_opaque_g_aff, 0, SHADE_GREY(t, mr, add))
SPAN_AFFINE(span_opaque_c_aff, 0, SHADE_COL(t, mr, mg, mb, add))
SPAN_AFFINE(span_atest_g_aff, 1, SHADE_GREY(t, mr, add))
SPAN_AFFINE(span_atest_c_aff, 1, SHADE_COL(t, mr, mg, mb, add))

SPAN_TEXTURED(span_opaque_g, 0, SHADE_GREY(t, mr, add))
SPAN_TEXTURED(span_opaque_c, 0, SHADE_COL(t, mr, mg, mb, add))
SPAN_TEXTURED(span_atest_g, 1, SHADE_GREY(t, mr, add))
SPAN_TEXTURED(span_atest_c, 1, SHADE_COL(t, mr, mg, mb, add))

static inline void blend_px(u32 *d, u32 c, uint32_t a)	/* a: 0..255 */
{
	switch (st_blend) {
	case B_NONE:
		*d = c | 0xFF000000u;
		break;
	case B_ALPHA:
		if (a)
			*d = a >= 255 ? (c | 0xFF000000u) : lerp_px(*d, c, a + (a >> 7));
		break;
	case B_ADD: {
		u32 o = *d;
		uint32_t r = ((o >> 16) & 255) + ((c >> 16) & 255), g = ((o >> 8) & 255) + ((c >> 8) & 255),
			 b = (o & 255) + (c & 255);

		*d = 0xFF000000u | (r > 255 ? 255 : r) << 16 | (g > 255 ? 255 : g) << 8 | (b > 255 ? 255 : b);
		break;
	}
	case B_MUL: {
		u32 o = *d;

		*d = 0xFF000000u | ((((o >> 16) & 255) * ((c >> 16) & 255)) >> 8) << 16 |
		     ((((o >> 8) & 255) * ((c >> 8) & 255)) >> 8) << 8 | (((o & 255) * (c & 255)) >> 8);
		break;
	}
	}
}

/* Everything else in 3D: blending modes, depth-only, NPOT, untextured, no depth test. */
static void span_generic(int y, int x0, int x1, int32_t iw, int32_t U, int32_t V)
{
	u32 *cb = cbuf + y * fb_w;
	int32_t *db = dbuf + y * fb_w;
	uint32_t rec = persp_rec(iw);
	int32_t u = persp(U, rec), v = persp(V, rec);

	while (x0 < x1) {
		int n = x1 - x0 > 8 ? 8 : x1 - x0, i;
		int32_t iw_e = iw + g_diw * n, U_e = U + g_dU * n, V_e = V + g_dV * n;
		int32_t u_e = 0, v_e = 0, du = 0, dv = 0;

		if (st_tex) {
			rec = persp_rec(iw_e);
			u_e = persp(U_e, rec);
			v_e = persp(V_e, rec);
			du = (int32_t)(((int64_t)(u_e - u) * inv_n[n]) >> 16);
			dv = (int32_t)(((int64_t)(v_e - v) * inv_n[n]) >> 16);
		}
		for (i = 0; i < n; i++, x0++, iw += g_diw, u += du, v += dv) {
			u32 t = st_tex ? fetch(u, v) : 0xFFFFFFFFu;

			if (st_ztest && iw < db[x0])
				continue;
			if (st_atest && t < poly_athr)
				continue;
			if (st_zwrite)
				db[x0] = iw;
			if (st_cwrite)
				blend_px(&cb[x0], shade_px(t), ((t >> 24) * poly_ma) >> 8);
		}
		iw = iw_e; U = U_e; V = V_e; u = u_e; v = v_e;
	}
}

/* Luanti's transparent pass (liquids, glass, ...): alpha blend, depth test, no write, POT */
static void span_blend(int y, int x0, int x1, int32_t iw, int32_t U, int32_t V)
{
	u32 *cb = cbuf + y * fb_w;
	const int32_t *db = dbuf + y * fb_w;
	const u32 *tp = tex_px;
	const int tw = tex_w, wm = tex_wm, hm = tex_hm;
	const uint32_t ma = poly_ma;
	const int32_t diw = g_diw, dU = g_dU, dV = g_dV;
	uint32_t rec = persp_rec(iw);
	int32_t u = persp(U, rec), v = persp(V, rec);

	while (x0 < x1) {
		int n = x1 - x0 > 8 ? 8 : x1 - x0, i;
		int32_t iw_e = iw + diw * n, U_e = U + dU * n, V_e = V + dV * n;
		int32_t u_e, v_e, du, dv;

		rec = persp_rec(iw_e);
		u_e = persp(U_e, rec);
		v_e = persp(V_e, rec);
		du = n == 8 ? (u_e - u) >> 3 : (int32_t)(((int64_t)(u_e - u) * inv_n[n]) >> 16);
		dv = n == 8 ? (v_e - v) >> 3 : (int32_t)(((int64_t)(v_e - v) * inv_n[n]) >> 16);
		for (i = 0; i < n; i++, x0++, iw += diw, u += du, v += dv) {
			u32 t;
			uint32_t a;

			if (iw < db[x0])
				continue;
			t = tp[((v >> 16) & hm) * tw + ((u >> 16) & wm)];
			a = ((t >> 24) * ma) >> 8;
			if (!a)
				continue;
			cb[x0] = lerp_px(cb[x0], shade_px(t), a + (a >> 7));
		}
		iw = iw_e; U = U_e; V = V_e; u = u_e; v = v_e;
	}
}

/* 2D: no depth, affine; U, V in texels 16.16 */
static void span_2d(int y, int x0, int x1, int32_t iw, int32_t u, int32_t v)
{
	u32 *cb = cbuf + y * fb_w;

	for (; x0 < x1; x0++, u += g_dU, v += g_dV) {
		u32 t = st_tex ? fetch(u, v) : 0xFFFFFFFFu;

		if (st_atest && t < poly_athr)
			continue;
		blend_px(&cb[x0], shade_px(t), ((t >> 24) * poly_ma) >> 8);
	}
}

typedef void (*SpanFunc)(int y, int x0, int x1, int32_t iw, int32_t U, int32_t V);

/* x in 16.16 pixels along one polygon edge, stepped per row */
struct edge { int32_t x, slope; int row_end, idx; };

static void edge_start(struct edge *e, const SV *a, const SV *b, int row)
{
	int32_t dx = b->x - a->x, dy = b->y - a->y, oy = row * 16 + 8 - a->y;

	e->row_end = (b->y - 8 + 15) >> 4;
	if (e->row_end <= row)
		return;
	/* one divide per edge: x at this row's pixel centre from the 16.16 slope (both polygons
	 * along a shared edge compute it from the same top vertex, so they still meet exactly) */
	e->slope = dx > -32768 && dx < 32768 ? dx * 65536 / dy : (int32_t)(((int64_t)dx << 16) / dy);
	e->x = a->x * 4096 + (int32_t)(((int64_t)e->slope * oy) >> 4);
}

static int chain_advance(struct edge *e, const SV *p, int n, int dir, int bot, int row)
{
	while (e->row_end <= row) {
		int cur = e->idx, nx = cur + dir;

		if (cur == bot)
			return 0;
		nx = nx == n ? 0 : nx < 0 ? n - 1 : nx;
		e->idx = nx;
		if (p[nx].y > p[cur].y)
			edge_start(e, &p[cur], &p[nx], row);
	}
	return 1;
}

/* Scan-convert a convex polygon (any winding), top-left fill rule, pixel centres. */
static void draw_polygon(const SV *p, int n, SpanFunc span, bool persp_attrs)
{
	int i, top = 0, bot = 0, row, row_end;
	int32_t ymin = p[0].y, ymax = p[0].y;
	int64_t area = 0;
	struct edge ea, eb;
	int32_t diwdy = 0, dUdy = 0, dVdy = 0;
	Recip rq;
	const SV *o = &p[0];

	for (i = 1; i < n; i++) {
		if (p[i].y < ymin) { ymin = p[i].y; top = i; }
		if (p[i].y > ymax) { ymax = p[i].y; bot = i; }
	}
	row = (ymin - 8 + 15) >> 4;
	row_end = (ymax - 8 + 15) >> 4;
	if (row < sc_y0) row = sc_y0;
	if (row_end > sc_y1) row_end = sc_y1;
	if (row >= row_end)
		return;
	for (i = 1; i + 1 < n; i++) {
		area = (int64_t)(p[i].x - o->x) * (p[i + 1].y - o->y) - (int64_t)(p[i + 1].x - o->x) * (p[i].y - o->y);
		if (area)
			break;
	}
	if (!area)
		return;
	{
		const SV *a = &p[i], *b = &p[i + 1];
		int32_t ax = a->x - o->x, ay = a->y - o->y, bx = b->x - o->x, by = b->y - o->y;
		int neg = area < 0;

		rq = recip_make((uint32_t)(neg ? -area : area));
#define GRAD_X(F) (neg ? -1 : 1) * recip_apply((int64_t)(a->F - o->F) * by - (int64_t)(b->F - o->F) * ay, rq)
#define GRAD_Y(F) (neg ? -1 : 1) * recip_apply((int64_t)(b->F - o->F) * ax - (int64_t)(a->F - o->F) * bx, rq)
		g_dU = GRAD_X(U); dUdy = GRAD_Y(U);
		g_dV = GRAD_X(V); dVdy = GRAD_Y(V);
		if (persp_attrs) {
			g_diw = GRAD_X(iw);
			diwdy = GRAD_Y(iw);
		} else {
			g_diw = 0;
		}
#undef GRAD_X
#undef GRAD_Y
	}

	ea.idx = eb.idx = top;
	ea.row_end = eb.row_end = -0x7FFFFFFF;
	{
		int32_t oy = row * 16 + 8 - o->y, ox = 8 - o->x;
		uint32_t rU = (uint32_t)o->U + (uint32_t)(int32_t)(((int64_t)g_dU * ox + (int64_t)dUdy * oy) >> 4);
		uint32_t rV = (uint32_t)o->V + (uint32_t)(int32_t)(((int64_t)g_dV * ox + (int64_t)dVdy * oy) >> 4);
		uint32_t rI = persp_attrs ? (uint32_t)o->iw + (uint32_t)(int32_t)(((int64_t)g_diw * ox + (int64_t)diwdy * oy) >> 4) :
					    (uint32_t)o->iw;

		for (; row < row_end; row++, rU += (uint32_t)dUdy, rV += (uint32_t)dVdy, rI += (uint32_t)diwdy) {
			int x0, x1;
			int32_t iw;

			if (ea.row_end <= row && !chain_advance(&ea, p, n, 1, bot, row))
				return;
			if (eb.row_end <= row && !chain_advance(&eb, p, n, -1, bot, row))
				return;
			x0 = ((ea.x < eb.x ? ea.x : eb.x) + 32767) >> 16;
			x1 = ((ea.x < eb.x ? eb.x : ea.x) + 32767) >> 16;
			ea.x += ea.slope;
			eb.x += eb.slope;
			if (x0 < sc_x0) x0 = sc_x0;
			if (x1 > sc_x1) x1 = sc_x1;
			if (x0 >= x1)
				continue;
			iw = (int32_t)(rI + (uint32_t)g_diw * (uint32_t)x0);
			if (persp_attrs && iw < 256)
				iw = 256;
			if (row + 1 < row_end) {
				LA_PREFETCH(cbuf + (row + 1) * fb_w + x0);
				LA_PREFETCH(dbuf + (row + 1) * fb_w + x0);
			}
			n_pixels += (uint64_t)(x1 - x0);
			span(row, x0, x1, iw, (int32_t)(rU + (uint32_t)g_dU * (uint32_t)x0),
			     (int32_t)(rV + (uint32_t)g_dV * (uint32_t)x0));
		}
	}
}

/* untextured, one colour, alpha blended, no depth (the sky's fog bands) */
static void span_flat_blend(int y, int x0, int x1, int32_t iw, int32_t U, int32_t V)
{
	u32 *cb = cbuf + y * fb_w;
	const uint32_t a = poly_ma > 256 ? 256 : poly_ma;
	const u32 c = ((poly_mr > 255 ? 255 : poly_mr) << 16) | ((poly_mg > 255 ? 255 : poly_mg) << 8) |
		      (poly_mb > 255 ? 255 : poly_mb);

	if (a >= 256) {
		for (; x0 < x1; x0++)
			cb[x0] = c | 0xFF000000u;
		return;
	}
	for (; x0 < x1; x0++)
		cb[x0] = lerp_px(cb[x0], c, a);
}

/*########################################################################################################################*
*-------------------------------------------------------3D polygons-------------------------------------------------------*
*#########################################################################################################################*/
#define OC_L	0x01
#define OC_R	0x02
#define OC_B	0x04
#define OC_T	0x08
#define OC_N	0x10
#define OC_GL	0x40
#define OC_GR	0x80
#define OC_GB	0x100
#define OC_GT	0x200
#define OC_GUARD (OC_N | OC_GL | OC_GR | OC_GB | OC_GT)

static inline int outcode(const CV *v)
{
	int c = 0;
	int32_t w = v->w, x = v->x, y = v->y;

	if (v->z < -w || w <= 0) c |= OC_N;	/* IrrlichtMt's cameras project z to [-w, w] (OpenGL style) */
	if (x < -w) c |= OC_L;
	if (x > w) c |= OC_R;
	if (y < -w) c |= OC_B;
	if (y > w) c |= OC_T;
	if (w < (1 << 27)) {			/* w * guard (<= 16) fits 32 bits */
		int32_t gw = w * guard;

		if (x < -gw) c |= OC_GL;
		if (x > gw) c |= OC_GR;
		if (y < -gw) c |= OC_GB;
		if (y > gw) c |= OC_GT;
	} else {				/* the sky box is ~10000 units away */
		int64_t gw = (int64_t)w * guard;

		if (x < -gw) c |= OC_GL;
		if (x > gw) c |= OC_GR;
		if (y < -gw) c |= OC_GB;
		if (y > gw) c |= OC_GT;
	}
	return c;
}

static void project(SV *s, const CV *c)
{
	int32_t w = c->w < 4096 ? 4096 : c->w, iw = recip40(w);
	int32_t xn = (int32_t)(((int64_t)c->x * iw) >> 24), yn = (int32_t)(((int64_t)c->y * iw) >> 24);

	s->x = cx16 + (int32_t)(((int64_t)xn * hw16) >> 16);
	s->y = cy16 - (int32_t)(((int64_t)yn * hh16) >> 16);
	s->iw = iw;
	s->U = (int32_t)(((int64_t)c->u * iw) >> 24);
	s->V = (int32_t)(((int64_t)c->v * iw) >> 24);
	s->R = c->u;		/* raw texel coordinates, for affine polygons */
	s->G = c->v;
	s->B = 0;
}

static inline int64_t plane_dist(const CV *v, int k)
{
	switch (k) {
	case 0: return (int64_t)v->z + v->w;	/* near plane: z >= -w */
	case 1: return (int64_t)v->x + (int64_t)v->w * guard;
	case 2: return (int64_t)v->w * guard - v->x;
	case 3: return (int64_t)v->y + (int64_t)v->w * guard;
	default: return (int64_t)v->w * guard - v->y;
	}
}

static int clip_plane(CV *out, const CV *in, int n, int k)
{
	int m = 0;

	for (int i = 0; i < n; i++) {
		const CV *a = &in[i], *b = &in[i + 1 == n ? 0 : i + 1];
		int64_t da = plane_dist(a, k), db = plane_dist(b, k);

		if (da >= 0 && m < MAX_POLY)
			out[m++] = *a;
		if ((da >= 0) != (db >= 0) && m < MAX_POLY) {
			int32_t t = (int32_t)((da << 16) / (da - db));
			CV *o = &out[m++];

#define LERP(f) o->f = a->f + (int32_t)(((int64_t)(b->f - a->f) * t) >> 16)
			LERP(x); LERP(y); LERP(z); LERP(w); LERP(u); LERP(v); LERP(r); LERP(g); LERP(b);
#undef LERP
		}
	}
	return m;
}

/* transformed vertex: clip coordinates + outcode; the screen vertex is made on demand */
struct TV {
	CV c;
	SV s;
	int oc, projected;
	u32 stamp;		/* == tv_stamp: transformed for the current draw call */
};
static std::vector<TV> tv;
static u32 tv_stamp;

struct LuxGroup { u32 k0, k1; int32_t mn[3], mx[3]; };
#define GROUP_POLYS 16

/* compact map mesh vertex (16 bytes instead of Luanti's 40): position in 1/64 world units,
 * texture coordinates in 1/2048, colour, face normal as an axis code (0..5 = +x -x +y -y +z -z,
 * 7 = other) */
struct CVx { int16_t x, y, z; uint8_t axis, pad; u32 color; int16_t u, v; };
static_assert(sizeof(CVx) == 16, "CVx");
#define CVX_COLOR 8
static bool Cpt;		/* the vertices being drawn are CVx */

/*########################################################################################################################*
*-------------------------------------------------------The driver--------------------------------------------------------*
*#########################################################################################################################*/
class CLuxDriver : public CNullDriver
{
public:
	CLuxDriver(io::IFileSystem *io, const core::dimension2d<u32> &size) : CNullDriver(io, size)
	{
		W = (int)size.Width;
		H = (int)size.Height;
		Color = (u32 *)calloc((size_t)W * H, 4);
		Depth = (int32_t *)calloc((size_t)W * H, 4);
		for (auto &m : Mat)
			m.makeIdentity();
		bindTarget(nullptr);
	}
	~CLuxDriver() override
	{
		free(Color);
		free(Depth);
	}

	E_DRIVER_TYPE getDriverType() const override { return EDT_NULL; }
	const char *getName() const override { return "luxanti software"; }
	bool queryFeature(E_VIDEO_DRIVER_FEATURE f) const override
	{
		return f == EVDF_TEXTURE_NPOT || f == EVDF_TEXTURE_NSQUARE || f == EVDF_RENDER_TO_TARGET ||
		       f == EVDF_TEXTURE_MATRIX;
	}

	/* ---- frame ---- */
	bool beginScene(u16 clearFlag, SColor clearColor, f32 clearDepth, u8 clearStencil,
			const SExposedVideoData &videoData, core::rect<s32> *sourceRect) override
	{
		la_mark(LA_MARK_RENDER);
		CNullDriver::beginScene(clearFlag, clearColor, clearDepth, clearStencil, videoData, sourceRect);
		bindTarget(nullptr);
		clearBuffers(clearFlag, clearColor, clearDepth, clearStencil);
		return true;
	}

	bool endScene() override
	{
		/* a compacted buffer has no other copy of its vertices: its link may only expire
		 * with the buffer itself (when we hold the last reference) */
		for (LuxVBLink *l : Compacted)
			if (l->Buffer && l->Buffer->getReferenceCount() > 1)
				l->UnusedCounter = 0;
		CNullDriver::endScene();
		drawPointer();
		la_present(Color, W, H);
		return true;
	}

	void clearBuffers(u16 flag, SColor color, f32 depth, u8 stencil) override
	{
		if (flag & ECBF_COLOR)
			fill32(cbuf, color.color | 0xFF000000u, fb_w * fb_h);
		if (flag & ECBF_DEPTH) {
			/* cleared lazily, for the viewport of the next 3D draw: Luanti clears the depth
			 * before every inventory item it draws as a mesh */
			DepthPending = true;
			DepthCleared = core::rect<s32>(0, 0, 0, 0);
		}
	}

	/* ---- state ---- */
	void setTransform(E_TRANSFORMATION_STATE state, const core::matrix4 &mat) override
	{
		if ((int)state >= ETS_COUNT)
			return;
		Mat[state] = mat;
		if (state == ETS_VIEW || state == ETS_PROJECTION)
			VPDirty = true;
	}
	const core::matrix4 &getTransform(E_TRANSFORMATION_STATE state) const override
	{
		return Mat[(int)state < ETS_COUNT ? state : ETS_WORLD];
	}
	void setMaterial(const SMaterial &material) override { Material = material; }

	void setViewPort(const core::rect<s32> &area) override
	{
		core::rect<s32> vp = area;

		vp.clipAgainst(core::rect<s32>(0, 0, fb_w, fb_h));
		if (vp.getHeight() > 0 && vp.getWidth() > 0)
			ViewPort = vp;
		applyViewport();
	}

	bool setRenderTargetEx(IRenderTarget *target, u16 clearFlag, SColor clearColor, f32 clearDepth, u8 clearStencil) override
	{
		if (target)
			return false;	/* render target objects (multiple attachments): not supported */
		bindTarget(nullptr);
		clearBuffers(clearFlag, clearColor, clearDepth, clearStencil);
		return true;
	}
	bool setRenderTarget(ITexture *texture, u16 clearFlag, SColor clearColor, f32 clearDepth, u8 clearStencil) override
	{
		bindTarget(static_cast<CLuxTexture *>(texture));
		clearBuffers(clearFlag, clearColor, clearDepth, clearStencil);
		return true;
	}

	/* ---- textures ---- */
	ITexture *createDeviceDependentTexture(const io::path &name, E_TEXTURE_TYPE type,
			const std::vector<IImage *> &images) override
	{
		if (type != ETT_2D || images.empty() || !images[0])
			return nullptr;
		IImage *img = images[0];
		CLuxTexture *t;

		if (getenv("LUXANTI_TRACETEX"))
			fprintf(stderr, "TEX %ux%u %s\n", img->getDimension().Width, img->getDimension().Height,
				name.c_str());

		if (img->getColorFormat() == ECF_A8R8G8B8 && img->getPitch() == img->getDimension().Width * 4)
			return new CLuxTexture(name, type, img);
		t = new CLuxTexture(name, type, img->getDimension());
		img->copyToScaling(t->Px, (u32)t->W, (u32)t->H, ECF_A8R8G8B8, (u32)t->W * 4);
		return t;
	}
	ITexture *addRenderTargetTexture(const core::dimension2d<u32> &size, const io::path &name,
			const ECOLOR_FORMAT format) override
	{
		CLuxTexture *t = new CLuxTexture(name, ETT_2D, size);

		t->Depth = (int32_t *)calloc((size_t)t->W * t->H + 1, 4);
		addTexture(t);
		t->drop();
		return t;
	}

	IImage *createScreenShot() override
	{
		IImage *img = createImage(ECF_A8R8G8B8, core::dimension2d<u32>((u32)W, (u32)H));

		if (img)
			memcpy(img->getData(), Color, (size_t)W * H * 4);
		return img;
	}

	/* ---- 3D ---- */
	void drawVertexPrimitiveList(const void *vertices, u32 vertexCount, const void *indexList, u32 primitiveCount,
			E_VERTEX_TYPE vType, scene::E_PRIMITIVE_TYPE pType, E_INDEX_TYPE iType) override;
	void drawBuffers(const scene::IVertexBuffer *vb, const scene::IIndexBuffer *ib, u32 primCount,
			scene::E_PRIMITIVE_TYPE pType) override
	{
		if (!vb || !ib)
			return;
		LuxVBLink *cv = static_cast<LuxVBLink *>(vb->Link);

		if (!cv && pType == scene::EPT_TRIANGLES && vb->MappingHint == scene::EHM_STATIC &&
		    vb->getType() == EVT_STANDARD && vb->getCount() >= 4 && compactable())
			cv = compact(vb);
		if (pType == scene::EPT_TRIANGLES && ib->MappingHint == scene::EHM_STATIC &&
		    primCount * 3 == ib->getCount() && ib->getCount() >= 6 * GROUP_POLYS) {
			auto *l = static_cast<LuxIBLink *>(getBufferLink(ib));

			if (l) {
				l->UnusedCounter = 0;
				const void *vd = cv ? (const void *)cv->v.data() : vb->getData();
				u32 vn = cv ? (u32)cv->v.size() : vb->getCount();

				if (l->ChangedID != ib->getChangedID() || l->vdata != vd || l->vcount != vn ||
				    l->vchanged != vb->getChangedID()) {
					Cpt = cv != nullptr;
					buildGroups(l, (const u8 *)vd, vn, cv ? sizeof(CVx) : vertex_pitch(vb->getType()),
						     ib->getData(), ib->getType(), ib->getCount());
					Cpt = false;
					l->ChangedID = ib->getChangedID();
					l->vdata = vd;
					l->vcount = vn;
					l->vchanged = vb->getChangedID();
				}
				Groups = l;
			}
		}
		if (cv) {
			cv->UnusedCounter = 0;
			Cpt = true;
			drawVertexPrimitiveList(cv->v.data(), (u32)cv->v.size(), ib->getData(), primCount, EVT_STANDARD,
						pType, ib->getType());
			Cpt = false;
		} else {
			drawVertexPrimitiveList(vb->getData(), vb->getCount(), ib->getData(), primCount, vb->getType(),
						pType, ib->getType());
		}
		Groups = nullptr;
	}
	/* Map block meshes: static, opaque or alpha-tested node materials, drawn with a pure
	 * translation in perspective (inventory and wield meshes are rotated or orthographic, and
	 * Luanti recolours some of those on the CPU: they keep their float vertices). */
	bool compactable()
	{
		u32 mt = (u32)Material.MaterialType;

		if (mat_first < 0 || mt < (u32)mat_first || mt >= (u32)(mat_first + N_BASE))
			return false;		/* not a nodes_shader material */
		mt -= (u32)mat_first;
		if (mt != EMT_SOLID && mt != EMT_TRANSPARENT_ALPHA_CHANNEL_REF)
			return false;
		updateMVP();
		return CamOK;
	}
	/* a new map block mesh (luxanti_mesh_ready): compact its static node buffers now */
	void precompact(const scene::IMeshBuffer *mb)
	{
		const scene::IVertexBuffer *vb = mb->getVertexBuffer();
		u32 mt = (u32)mb->getMaterial().MaterialType;


		if (!vb || vb->Link || vb->MappingHint != scene::EHM_STATIC || vb->getType() != EVT_STANDARD ||
		    vb->getCount() < 4 || mb->getPrimitiveType() != scene::EPT_TRIANGLES)
			return;
		if (mat_first < 0 || mt < (u32)mat_first || mt >= (u32)(mat_first + N_BASE))
			return;
		mt -= (u32)mat_first;
		if (mt == EMT_SOLID || mt == EMT_TRANSPARENT_ALPHA_CHANNEL_REF)
			compact(vb);
	}
	SHWBufferLink *createHardwareBuffer(const scene::HWBuffer *buf) override;
	void draw3DLine(const core::vector3df &start, const core::vector3df &end, SColor color) override
	{
		S3DVertex v[2];
		u16 idx[2] = { 0, 1 };
		SMaterial keep = Material;

		v[0].Pos = start;
		v[1].Pos = end;
		v[0].Color = v[1].Color = color;
		Material = SMaterial();
		drawVertexPrimitiveList(v, 2, idx, 1, EVT_STANDARD, scene::EPT_LINES, EIT_16BIT);
		Material = keep;
	}

	/* ---- 2D ---- */
	void draw2DImage(const ITexture *texture, const core::position2d<s32> &destPos, const core::rect<s32> &sourceRect,
			const core::rect<s32> *clipRect, SColor color, bool useAlpha) override
	{
		if (!texture)
			return;
		core::rect<s32> dest(destPos, sourceRect.getSize());
		SColor c[4] = { color, color, color, color };

		blit(static_cast<const CLuxTexture *>(texture), dest, sourceRect, clipRect, c, useAlpha);
	}
	void draw2DImage(const ITexture *texture, const core::rect<s32> &destRect, const core::rect<s32> &sourceRect,
			const core::rect<s32> *clipRect, const SColor *const colors, bool useAlpha) override
	{
		SColor c[4] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };

		if (!texture)
			return;
		if (colors)
			for (int i = 0; i < 4; i++)
				c[i] = colors[i];
		blit(static_cast<const CLuxTexture *>(texture), destRect, sourceRect, clipRect, c, useAlpha);
	}
	void draw2DImageBatch(const ITexture *texture, const core::array<core::position2d<s32>> &positions,
			const core::array<core::rect<s32>> &sourceRects, const core::rect<s32> *clipRect,
			SColor color, bool useAlpha) override
	{
		const u32 n = core::min_<u32>(positions.size(), sourceRects.size());

		for (u32 i = 0; i < n; i++)
			draw2DImage(texture, positions[i], sourceRects[i], clipRect, color, useAlpha);
	}
	void draw2DRectangle(const core::rect<s32> &pos, SColor lu, SColor ru, SColor ld, SColor rd,
			const core::rect<s32> *clip) override;
	void draw2DLine(const core::position2d<s32> &start, const core::position2d<s32> &end, SColor color) override;
	void draw2DVertexPrimitiveList(const void *vertices, u32 vertexCount, const void *indexList, u32 primitiveCount,
			E_VERTEX_TYPE vType, scene::E_PRIMITIVE_TYPE pType, E_INDEX_TYPE iType) override;

	/* ---- internals ---- */
	void bindTarget(CLuxTexture *t)
	{
		if (t && t->Depth) {
			cbuf = t->Px;
			dbuf = t->Depth;
			fb_w = t->W;
			fb_h = t->H;
			CurrentRenderTargetSize = core::dimension2d<u32>((u32)t->W, (u32)t->H);
		} else {
			cbuf = Color;
			dbuf = Depth;
			fb_w = W;
			fb_h = H;
			CurrentRenderTargetSize = core::dimension2d<u32>(0, 0);
		}
		ViewPort = core::rect<s32>(0, 0, fb_w, fb_h);
		applyViewport();
	}
	void applyViewport()
	{
		int w = ViewPort.getWidth(), h = ViewPort.getHeight(), m = w > h ? w : h;

		sc_x0 = ViewPort.UpperLeftCorner.X;
		sc_y0 = ViewPort.UpperLeftCorner.Y;
		sc_x1 = ViewPort.LowerRightCorner.X;
		sc_y1 = ViewPort.LowerRightCorner.Y;
		cx16 = (sc_x0 + sc_x1) * 8;	/* 28.4 */
		cy16 = (sc_y0 + sc_y1) * 8;
		hw16 = w * 8;			/* half size in 28.4 */
		hh16 = h * 8;
		/* |x| <= guard * w keeps screen coordinates below 2^15 sub-pixels */
		guard = m ? 3800 / m : 6;
		guard = guard > 16 ? 16 : guard < 2 ? 2 : guard;
	}
	static void fill32(u32 *p, u32 v, int n)
	{
		u32 *end = p + n;

#if defined __mips__
		while (p < end && ((uintptr_t)p & 31))
			*p++ = v;
		for (; p + 8 <= end; p += 8) {
			LA_PREPARE_FOR_STORE(p);
			p[0] = v; p[1] = v; p[2] = v; p[3] = v;
			p[4] = v; p[5] = v; p[6] = v; p[7] = v;
		}
#endif
		while (p < end)
			*p++ = v;
	}
	void depthForViewport()
	{
		if (!DepthPending)
			return;
		if (DepthCleared.getArea() > 0 && DepthCleared.isPointInside(ViewPort.UpperLeftCorner) &&
		    DepthCleared.isPointInside(ViewPort.LowerRightCorner - core::position2d<s32>(1, 1)))
			return;
		for (int y = sc_y0; y < sc_y1; y++)
			memset(dbuf + y * fb_w + sc_x0, 0, (size_t)(sc_x1 - sc_x0) * 4);
		if (DepthCleared.getArea() == 0) {
			DepthCleared = ViewPort;
		} else {
			DepthCleared.addInternalPoint(ViewPort.UpperLeftCorner);
			DepthCleared.addInternalPoint(ViewPort.LowerRightCorner);
		}
	}
	void updateMVP();
	void xform(TV *t, const u8 *p);
	void xformC(TV *t, const u8 *p);
	void drawTriangles(const u8 *vb, u32 vertexCount, u32 stride, const void *indexList, E_INDEX_TYPE iType,
			   u32 k0, u32 k1, u32 nidx, int kind);
	void drawGroups(const u8 *vb, u32 vertexCount, u32 stride, const void *indexList, E_INDEX_TYPE iType, int kind);
	struct LuxIBLink : public SHWBufferLink {
		LuxIBLink(const scene::HWBuffer *b) : SHWBufferLink(b) {}
		const void *vdata = nullptr;
		u32 vcount = 0, vchanged = 0;
		std::vector<LuxGroup> groups;
	};
	static void buildGroups(LuxIBLink *l, const u8 *vb, u32 vertexCount, u32 stride, const void *indexList,
				E_INDEX_TYPE iType, u32 nidx);
	struct LuxVBLink : public SHWBufferLink {
		LuxVBLink(const scene::HWBuffer *b) : SHWBufferLink(b) {}
		std::vector<CVx> v;
	};
	std::vector<LuxVBLink *> Compacted;
	LuxVBLink *compact(const scene::IVertexBuffer *vb);
	void deleteHardwareBuffer(SHWBufferLink *link) override
	{
		for (size_t i = 0; i < Compacted.size(); i++)
			if (Compacted[i] == link) {
				Compacted[i] = Compacted.back();
				Compacted.pop_back();
				break;
			}
		CNullDriver::deleteHardwareBuffer(link);
	}
	LuxIBLink *Groups = nullptr;	/* cached groups of the index buffer being drawn */
	int setupMaterial();
	void polyColour(int kind, u32 vc, const u8 *v0);
	void drawPoly(TV *const *v, int n, int kind, const u8 *const *vp);
	void drawPolyC(TV *const *v, int n, int kind, const u32 *vc, const u8 *v0);
	void drawLine(int x0, int y0, int x1, int y1, u32 c);
	void blit(const CLuxTexture *t, const core::rect<s32> &dest, const core::rect<s32> &src,
		  const core::rect<s32> *clip, const SColor *c, bool useAlpha);
	void drawPointer();
	SpanFunc spanFor(bool grey);

	int W, H;
	u32 *Color;
	int32_t *Depth;
	core::matrix4 Mat[ETS_COUNT];
	SMaterial Material;
	bool VPDirty = true, DepthPending = false, Ortho = false, TexMat = false, FogOn = false;
	core::rect<s32> DepthCleared;
	int32_t VP[4][4], MVP[4][4], Tex[3][2];
	int32_t CamW[3];		/* camera position in world space, 16.16 */
	int32_t CamM[3];		/* ... in the space of the current mesh (translation-only world) */
	bool CamOK = false;
	int32_t FogE = 0, FogR = 0;	/* clarity (0..256) = (FogE - w) * FogR, w in 28.4 */
	u32 FogCol = 0;
	int Kind = K_PLAIN, Cull = 0;
	u32 CacheIn = 1;		/* polygon colour cache: vertex colour -> factors */
	int32_t CacheW = 0;
	uint32_t CacheOut[5];
};

/* row-vector 4x4 (Irrlicht's memory layout M[4 * row + col]) to 16.16 */
static void mat_to_fx(int32_t d[4][4], const core::matrix4 &m)
{
	const f32 *f = m.pointer();

	for (int i = 0; i < 16; i++)
		d[i >> 2][i & 3] = f2fx(&f[i], 16);
}

static void mat_mul(int32_t d[4][4], int32_t a[4][4], int32_t b[4][4])
{
	for (int r = 0; r < 4; r++)
		for (int c = 0; c < 4; c++)
			d[r][c] = (int32_t)(((int64_t)a[r][0] * b[0][c] + (int64_t)a[r][1] * b[1][c] +
					     (int64_t)a[r][2] * b[2][c] + (int64_t)a[r][3] * b[3][c]) >> 16);
}

/* a world matrix that is a pure translation (1.0f and 0.0f as bits): no conversion beyond it */
static bool is_translation(const core::matrix4 &m)
{
	u32 b[16];

	memcpy(b, m.pointer(), sizeof(b));
	for (int i = 0; i < 12; i++) {
		u32 want = (i == 0 || i == 5 || i == 10) ? 0x3F800000u : 0;

		if ((b[i] & 0x7FFFFFFFu) != want)
			return false;
	}
	return b[15] == 0x3F800000u;
}

void CLuxDriver::updateMVP()
{
	if (VPDirty) {
		int32_t v[4][4], p[4][4];

		mat_to_fx(v, Mat[ETS_VIEW]);
		mat_to_fx(p, Mat[ETS_PROJECTION]);
		mat_mul(VP, v, p);
		/* camera: c * R + t = 0 -> c = -t * R^T (R orthonormal) */
		for (int j = 0; j < 3; j++)
			CamW[j] = -(fxmul(v[3][0], v[j][0]) + fxmul(v[3][1], v[j][1]) + fxmul(v[3][2], v[j][2]));
		/* orthographic (w does not depend on z): no perspective, depth = drawing order */
		Ortho = p[2][3] == 0;
		VPDirty = false;
	}
	if (is_translation(Mat[ETS_WORLD])) {
		const f32 *t = Mat[ETS_WORLD].pointer() + 12;
		int32_t tx = f2fx(&t[0], 16), ty = f2fx(&t[1], 16), tz = f2fx(&t[2], 16);

		memcpy(MVP, VP, sizeof(MVP));
		for (int c = 0; c < 4; c++)
			MVP[3][c] = VP[3][c] + fxmul(tx, VP[0][c]) + fxmul(ty, VP[1][c]) + fxmul(tz, VP[2][c]);
		CamM[0] = CamW[0] - tx;
		CamM[1] = CamW[1] - ty;
		CamM[2] = CamW[2] - tz;
		CamOK = !Ortho;
	} else {
		CamOK = false;
		int32_t w[4][4];

		mat_to_fx(w, Mat[ETS_WORLD]);
		mat_mul(MVP, w, VP);
	}
}

/* Material -> raster state; returns the shading kind. */
int CLuxDriver::setupMaterial()
{
	const SMaterial &m = Material;
	u32 mt = (u32)m.MaterialType;
	int base = (int)EMT_SOLID, kind = K_PLAIN;
	const CLuxTexture *t = static_cast<const CLuxTexture *>(m.TextureLayers[0].Texture);

	if (mt < N_BASE) {
		base = (int)mt;
	} else if (mat_first >= 0 && (int)mt >= mat_first && (int)mt < mat_first + (K_N - 1) * N_BASE) {
		kind = 1 + ((int)mt - mat_first) / N_BASE;
		base = ((int)mt - mat_first) % N_BASE;
	}
	if (t && t->Px && t->W > 0 && t->H > 0) {
		tex_px = t->Px;
		tex_w = t->W;
		tex_h = t->H;
		tex_wm = t->Wm;
		tex_hm = t->Hm;
		tex_pot = t->Pot;
		st_tex = 1;
	} else {
		tex_px = white_px;
		tex_w = tex_h = 1;
		tex_wm = tex_hm = 0;
		tex_pot = true;
		st_tex = 0;
	}
	st_blend = B_NONE;
	st_atest = 0;
	poly_athr = 0;
	switch (base) {
	case EMT_TRANSPARENT_ALPHA_CHANNEL_REF: {
		int32_t ref = f2fx(&m.MaterialTypeParam, 8);

		st_atest = 1;
		if (ref <= 0)
			ref = 128;
		poly_athr = (uint32_t)(ref > 255 ? 255 : ref) << 24;
		break;
	}
	case EMT_TRANSPARENT_ALPHA_CHANNEL:
	case EMT_TRANSPARENT_VERTEX_ALPHA:
		st_blend = B_ALPHA;
		break;
	case EMT_ONETEXTURE_BLEND: {
		E_BLEND_FACTOR sf, df;
		E_MODULATE_FUNC mod;
		u32 as;

		unpack_textureBlendFunc(sf, df, mod, as, m.MaterialTypeParam);
		if (sf == EBF_ONE && df == EBF_ONE)
			st_blend = B_ADD;
		else if ((sf == EBF_DST_COLOR && df == EBF_ZERO) || (sf == EBF_ZERO && df == EBF_SRC_COLOR))
			st_blend = B_MUL;
		else if (sf == EBF_ONE && df == EBF_ZERO)
			st_blend = B_NONE;
		else
			st_blend = B_ALPHA;
		break;
	}
	}
	st_ztest = m.ZBuffer != ECFN_DISABLED && m.ZBuffer != ECFN_ALWAYS;
	st_zwrite = m.ZWriteEnable == EZW_ON ||
		    (m.ZWriteEnable == EZW_AUTO && (AllowZWriteOnTransparent || !needsTransparentRenderPass(m)));
	if (m.ZBuffer == ECFN_DISABLED)
		st_zwrite = 0;
	st_cwrite = m.ColorMask != ECP_NONE;
	Cull = m.BackfaceCulling ? 1 : m.FrontfaceCulling ? -1 : 0;

	/* texture matrix (entity texture animation): 2D affine part, 16.16 */
	const core::matrix4 &tm = m.TextureLayers[0].getTextureMatrix();
	TexMat = &tm != &core::IdentityMatrix && !tm.isIdentity();
	if (TexMat) {
		const f32 *f = tm.pointer();

		Tex[0][0] = f2fx(&f[0], 16); Tex[0][1] = f2fx(&f[1], 16);
		Tex[1][0] = f2fx(&f[4], 16); Tex[1][1] = f2fx(&f[5], 16);
		Tex[2][0] = f2fx(&f[8], 16) + f2fx(&f[12], 16);
		Tex[2][1] = f2fx(&f[9], 16) + f2fx(&f[13], 16);
	}

	/* fog: Luanti's clarity = P - P * dist / end with P = 1 / (1 - start / end), i.e. linear
	 * from start (clear) to end (fog colour); dist ~ view depth w */
	FogOn = false;
	if (m.FogEnable && !Ortho && kind != K_INV && kind != K_STARS) {
		int32_t s = f2fx(&FogStart, 4), e = f2fx(&FogEnd, 4);	/* 28.4 world units */

		if (e > s + 16 && e > 0 && e < (1 << 26)) {
			FogOn = true;
			FogE = e;
			FogR = (int32_t)(((int64_t)256 << 16) / (e - s));	/* clarity per 28.4 unit, .16 */
			FogCol = FogColor.color;
		}
	}
	CacheIn = 1;
	return kind;
}

/* Luanti's lighting models (see the header) for one polygon -> poly_m*, poly_add.
 * vc = colour of the polygon's first vertex, v0 = that vertex (normal for objects). */
void CLuxDriver::polyColour(int kind, u32 vc, const u8 *v0)
{
	uint32_t r = (vc >> 16) & 255, g = (vc >> 8) & 255, b = vc & 255, a = vc >> 24;
	const u32 mc = Material.ColorParam.color;

	switch (kind) {
	case K_OBJECT:
		r = r * ((mc >> 16) & 255) / 255;
		g = g * ((mc >> 8) & 255) / 255;
		b = b * (mc & 255) / 255;
		a = a * (mc >> 24) / 255;
		/* fall through */
	case K_NODE: {
		/* rgb = rgb * (a * day + (1 - a) * 1.04) * 2; a = sunlight share of the light */
		uint32_t lrg = (a * (uint32_t)day_rg + (255 - a) * 266) / 255;	/* 1/256 */
		uint32_t lb = (a * (uint32_t)day_b + (255 - a) * 266) / 255;
		int br, e;

		r = r * lrg >> 7;
		g = g * lrg >> 7;
		b = b * lb >> 7;
		if (kind == K_OBJECT && v0) {
			/* directional ambient from the (model space) vertex normal */
			const f32 *n = (const f32 *)(v0 + 12);
			int32_t nx = f2fx(&n[0], 12), ny = f2fx(&n[1], 12), nz = f2fx(&n[2], 12);
			int64_t len2 = (int64_t)nx * nx + (int64_t)ny * ny + (int64_t)nz * nz;

			if (len2 > 0) {
				int64_t d = (int64_t)nx * nx * 172 + (int64_t)nz * nz * 214 +
					    (int64_t)ny * ny * (ny < 0 ? 114 : 256);
				uint32_t f = (uint32_t)(d / len2);

				r = r * f >> 8;
				g = g * f >> 8;
				b = b * f >> 8;
			}
		}
		r = r > 255 ? 255 : r;
		g = g > 255 ? 255 : g;
		b = b > 255 ? 255 : b;
		/* emphasise blue a bit in darker places */
		br = (int)(r + g + b) / 3;
		e = 5 - abs(br / 5 - 5) + br * 7 / 100;
		if (e > 0)
			b = b + (uint32_t)e > 255 ? 255 : b + (uint32_t)e;
		a = 255;
		break;
	}
	case K_STARS:
		r = (mc >> 16) & 255;
		g = (mc >> 8) & 255;
		b = mc & 255;
		a = mc >> 24;
		break;
	case K_CLOUD:
		r = r * ((mc >> 16) & 255) / 255;
		g = g * ((mc >> 8) & 255) / 255;
		b = b * (mc & 255) / 255;
		a = a * (mc >> 24) / 255;
		break;
	default:
		break;
	}
	poly_mr = r + (r >> 7);		/* 0..256: 255 keeps the texel */
	poly_mg = g + (g >> 7);
	poly_mb = b + (b >> 7);
	poly_ma = a + (a >> 7);
	poly_add = 0;
}

SpanFunc CLuxDriver::spanFor(bool grey)
{
	if (!st_tex && !st_ztest && !st_zwrite && st_cwrite && !st_atest && (st_blend == B_ALPHA || st_blend == B_NONE) &&
	    !poly_add)
		return span_flat_blend;
	static int trace = -1;

	if (trace < 0)
		trace = getenv("LUXANTI_TRACESPAN") ? 1 : 0;
	if (trace) {
		static u32 seen[64];
		const ITexture *t = Material.TextureLayers[0].Texture;
		u32 key = (u32)(uintptr_t)t ^ (u32)st_blend << 1 ^ (u32)st_zwrite << 4 ^ (u32)st_ztest << 5 ^ (u32)st_atest << 6 ^
			  (u32)Material.MaterialType << 8;
		int i;

		for (i = 0; i < 64 && seen[i] && seen[i] != key; i++)
			;
		if (i < 64 && !seen[i]) {
			seen[i] = key;
			fprintf(stderr, "SPAN mt %u tex %s pot %d blend %d atest %d ztest %d zwrite %d cwrite %d\n",
				(unsigned)Material.MaterialType, t ? t->getName().getPath().c_str() : "-", tex_pot,
				st_blend, st_atest, st_ztest, st_zwrite, st_cwrite);
		}
	}
	if (!st_cwrite || !st_tex || !tex_pot || !st_ztest)
		return span_generic;
	if (st_zwrite && st_blend == B_NONE)
		return st_atest ? (grey ? span_atest_g : span_atest_c) : (grey ? span_opaque_g : span_opaque_c);
	if (!st_zwrite && st_blend == B_ALPHA && !st_atest)
		return span_blend;
	return span_generic;
}

/* one convex polygon of n transformed vertices; vp: the source vertices (colour, normal) */
void CLuxDriver::drawPoly(TV *const *v, int n, int kind, const u8 *const *vp)
{
	u32 vc[4];
	int i;

	for (i = 0; i < n; i++)
		memcpy(&vc[i], vp[i] + (Cpt ? CVX_COLOR : 24), 4);
	if ((kind == K_PLAIN || kind == K_CLOUD) && (vc[1] != vc[0] || vc[2] != vc[0] || (n == 4 && vc[3] != vc[0]))) {
		/* vertex colours differ (the sky dome's gradient): a quad is cut into 4x4 cells,
		 * interpolated in clip space (exact under perspective), each drawn in its own flat
		 * colour; a triangle gets the average colour */
		if (n == 4 && !((v[0]->oc & v[1]->oc & v[2]->oc & v[3]->oc) & (OC_L | OC_R | OC_B | OC_T | OC_N))) {
			TV g[25];

			for (int y = 0; y <= 4; y++)
				for (int x = 0; x <= 4; x++) {
					/* bilinear weights in 1/16: corners 0 (0,0), 1 (1,0), 2 (1,1), 3 (0,1) */
					int w0 = (4 - x) * (4 - y), w1 = x * (4 - y), w2 = x * y, w3 = (4 - x) * y;
					TV *t = &g[y * 5 + x];

#define BL(f) t->c.f = (int32_t)(((int64_t)v[0]->c.f * w0 + (int64_t)v[1]->c.f * w1 + \
				   (int64_t)v[2]->c.f * w2 + (int64_t)v[3]->c.f * w3) / 16)
					BL(x); BL(y); BL(z); BL(w); BL(u); BL(v);
#undef BL
					t->oc = outcode(&t->c);
					t->projected = 0;
					t->c.r = 0;
					{
						u32 c = 0;

						for (int sh = 0; sh < 32; sh += 8)
							c |= (u32)((((vc[0] >> sh) & 255) * w0 + ((vc[1] >> sh) & 255) * w1 +
								    ((vc[2] >> sh) & 255) * w2 + ((vc[3] >> sh) & 255) * w3) / 16) << sh;
						t->c.g = (int32_t)c;	/* the corner's colour, for the cell average */
					}
				}
			for (int y = 0; y < 4; y++)
				for (int x = 0; x < 4; x++) {
					TV *q[4] = { &g[y * 5 + x], &g[y * 5 + x + 1], &g[(y + 1) * 5 + x + 1], &g[(y + 1) * 5 + x] };
					u32 cc[4], avg = 0;

					for (int sh = 0; sh < 32; sh += 8) {
						u32 sum = 0;

						for (int k = 0; k < 4; k++)
							sum += ((u32)q[k]->c.g >> sh) & 255;
						avg |= (sum / 4) << sh;
					}
					cc[0] = cc[1] = cc[2] = cc[3] = avg;
					drawPolyC(q, 4, kind, cc, vp[0]);
				}
			return;
		}
		{
			u32 avg = 0;

			for (int sh = 0; sh < 32; sh += 8) {
				u32 sum = 0;

				for (i = 0; i < n; i++)
					sum += (vc[i] >> sh) & 255;
				avg |= (sum / (u32)n) << sh;
			}
			for (i = 0; i < n; i++)
				vc[i] = avg;
		}
	}
	drawPolyC(v, n, kind, vc, vp[0]);
}

/* ... with the colour given (vc[0] is used: light is flat per polygon) */
void CLuxDriver::drawPolyC(TV *const *v, int n, int kind, const u32 *vc, const u8 *v0)
{
	int c_and = ~0, c_or = 0, i, m;
	SV sv[MAX_POLY];
	int32_t wsum = 0;

	for (i = 0; i < n; i++) {
		c_and &= v[i]->oc;
		c_or |= v[i]->oc;
	}
	if (c_and & (OC_L | OC_R | OC_B | OC_T | OC_N)) {
		n_reject++;
		return;
	}
	if (!(c_or & OC_GUARD)) {
		for (i = 0; i < n; i++) {
			TV *t = v[i];

			if (!t->projected) {
				project(&t->s, &t->c);
				t->projected = 1;
			}
			sv[i] = t->s;
		}
		m = n;
	} else {
		CV ca[MAX_POLY], cb[MAX_POLY], *in = ca, *out = cb;
		static const int bits[5] = { OC_N, OC_GL, OC_GR, OC_GB, OC_GT };

		for (i = 0; i < n; i++)
			ca[i] = v[i]->c;
		m = n;
		for (int k = 0; k < 5 && m >= 3; k++) {
			if (!(c_or & bits[k]))
				continue;
			m = clip_plane(out, in, m, k);
			CV *t = in;
			in = out;
			out = t;
		}
		if (m < 3)
			return;
		for (i = 0; i < m; i++)
			project(&sv[i], &in[i]);
	}
	if (Cull) {
		int64_t a = 0;

		for (i = 0; i < m; i++) {
			const SV *p = &sv[i], *q = &sv[i + 1 == m ? 0 : i + 1];

			a += (int64_t)p->x * q->y - (int64_t)q->x * p->y;
		}
		if ((Cull > 0 && a < 0) || (Cull < 0 && a > 0) || !a) {
			n_back++;
			return;
		}
	}
	n_drawn++;
	/* colour: cached on the first vertex's colour (neighbouring faces share their light) */
	if (vc[0] != CacheIn || kind == K_OBJECT) {
		polyColour(kind, vc[0], v0);
		CacheIn = vc[0];
		CacheOut[0] = poly_mr; CacheOut[1] = poly_mg; CacheOut[2] = poly_mb; CacheOut[3] = poly_ma;
	} else {
		poly_mr = CacheOut[0]; poly_mg = CacheOut[1]; poly_mb = CacheOut[2]; poly_ma = CacheOut[3];
	}
	if (FogOn) {
		int32_t cl;
		uint32_t f;

		for (i = 0; i < n; i++)
			wsum += (v[i]->c.w >> 12) / n;		/* 28.4 */
		cl = (int32_t)(((int64_t)(FogE - wsum) * FogR) >> 16);
		cl = cl < 0 ? 0 : cl > 256 ? 256 : cl;
		f = 256 - (uint32_t)cl;
		poly_mr = poly_mr * (uint32_t)cl >> 8;
		poly_mg = poly_mg * (uint32_t)cl >> 8;
		poly_mb = poly_mb * (uint32_t)cl >> 8;
		poly_add = ((((FogCol >> 16) & 255) * f >> 8) << 16) | ((((FogCol >> 8) & 255) * f >> 8) << 8) |
			   ((FogCol & 255) * f >> 8);
	} else {
		poly_add = 0;
	}
	{
		SpanFunc sp = spanFor(poly_mr == poly_mg && poly_mg == poly_mb);
		SpanFunc aff = sp == span_opaque_g ? span_opaque_g_aff : sp == span_opaque_c ? span_opaque_c_aff :
			       sp == span_atest_g ? span_atest_g_aff : sp == span_atest_c ? span_atest_c_aff : nullptr;

		if (aff) {
			/* depth (1/w) nearly constant over the polygon (< 1/8 change), or a small
			 * polygon (< 12 px) with < 1/2 change: the texture error stays below a texel */
			int32_t mn = sv[0].iw, mx = sv[0].iw, x0 = sv[0].x, x1 = sv[0].x, y0 = sv[0].y, y1 = sv[0].y;

			for (i = 1; i < m; i++) {
				mn = sv[i].iw < mn ? sv[i].iw : mn;
				mx = sv[i].iw > mx ? sv[i].iw : mx;
				x0 = sv[i].x < x0 ? sv[i].x : x0;
				x1 = sv[i].x > x1 ? sv[i].x : x1;
				y0 = sv[i].y < y0 ? sv[i].y : y0;
				y1 = sv[i].y > y1 ? sv[i].y : y1;
			}
			if ((int64_t)(mx - mn) * 8 <= mn ||
			    ((x1 - x0) < 12 * 16 && (y1 - y0) < 12 * 16 && (int64_t)(mx - mn) * 2 <= mn)) {
				for (i = 0; i < m; i++) {
					sv[i].U = sv[i].R;
					sv[i].V = sv[i].G;
				}
				n_affine++;
				draw_polygon(sv, m, aff, true);
				return;
			}
		}
		draw_polygon(sv, m, sp, true);
	}
}

void CLuxDriver::drawLine(int x0, int y0, int x1, int y1, u32 c)
{
	int dx = abs(x1 - x0), dy = -abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx + dy;
	uint32_t a = c >> 24;

	for (int guard_n = 0; guard_n < 4096; guard_n++) {
		if (x0 >= sc_x0 && x0 < sc_x1 && y0 >= sc_y0 && y0 < sc_y1) {
			u32 *d = &cbuf[y0 * fb_w + x0];

			*d = a >= 255 ? (c | 0xFF000000u) : lerp_px(*d, c, a + (a >> 7));
		}
		if (x0 == x1 && y0 == y1)
			break;
		int e2 = 2 * err;
		if (e2 >= dy) { err += dy; x0 += sx; }
		if (e2 <= dx) { err += dx; y0 += sy; }
	}
}

/* IEEE bits -> 16.16 for values below 2^15 in magnitude (vertex positions and texture
 * coordinates): no saturation, few branches */
static inline int32_t f2fx16(const u8 *p)
{
	uint32_t b, m;
	int sh;
	int32_t r, s;

	memcpy(&b, p, 4);
	sh = (int)((b >> 23) & 0xFF) - 134;
	m = (b & 0x7FFFFF) | 0x800000;
	r = sh >= 0 ? (int32_t)(m << (sh & 31)) : sh > -24 ? (int32_t)(m >> -sh) : 0;
	s = (int32_t)b >> 31;
	return (r ^ s) - s;
}

/* one vertex: clip coordinates, outcode, texture coordinates in texels (16.16) */
void CLuxDriver::xform(TV *t, const u8 *p)
{
	int32_t x = f2fx16(p), y = f2fx16(p + 4), z = f2fx16(p + 8);
	int32_t u = f2fx16(p + 28), v = f2fx16(p + 32);

	t->c.x = dot3(x, y, z, MVP[0][0], MVP[1][0], MVP[2][0]) + MVP[3][0];
	t->c.y = dot3(x, y, z, MVP[0][1], MVP[1][1], MVP[2][1]) + MVP[3][1];
	t->c.z = dot3(x, y, z, MVP[0][2], MVP[1][2], MVP[2][2]) + MVP[3][2];
	t->c.w = dot3(x, y, z, MVP[0][3], MVP[1][3], MVP[2][3]) + MVP[3][3];
	if (TexMat) {
		int32_t u2 = fxmul(u, Tex[0][0]) + fxmul(v, Tex[1][0]) + Tex[2][0];
		int32_t v2 = fxmul(u, Tex[0][1]) + fxmul(v, Tex[1][1]) + Tex[2][1];

		u = u2;
		v = v2;
	}
	/* wrap-around of large repeats is harmless (masked) */
	t->c.u = (int32_t)((uint32_t)u * (uint32_t)tex_w);
	t->c.v = (int32_t)((uint32_t)v * (uint32_t)tex_h);
	t->oc = outcode(&t->c);
	t->projected = 0;
	t->stamp = tv_stamp;
	n_xform++;
}

/* the same from a compact vertex: positions 1/64 unit -> 16.16 (<< 10), texture 1/2048 (<< 5) */
void CLuxDriver::xformC(TV *t, const u8 *p)
{
	const CVx *c = (const CVx *)p;
	int32_t x = (int32_t)c->x << 10, y = (int32_t)c->y << 10, z = (int32_t)c->z << 10;
	int32_t u = (int32_t)c->u << 5, v = (int32_t)c->v << 5;

	t->c.x = dot3(x, y, z, MVP[0][0], MVP[1][0], MVP[2][0]) + MVP[3][0];
	t->c.y = dot3(x, y, z, MVP[0][1], MVP[1][1], MVP[2][1]) + MVP[3][1];
	t->c.z = dot3(x, y, z, MVP[0][2], MVP[1][2], MVP[2][2]) + MVP[3][2];
	t->c.w = dot3(x, y, z, MVP[0][3], MVP[1][3], MVP[2][3]) + MVP[3][3];
	if (TexMat) {
		int32_t u2 = fxmul(u, Tex[0][0]) + fxmul(v, Tex[1][0]) + Tex[2][0];
		int32_t v2 = fxmul(u, Tex[0][1]) + fxmul(v, Tex[1][1]) + Tex[2][1];

		u = u2;
		v = v2;
	}
	t->c.u = (int32_t)((uint32_t)u * (uint32_t)tex_w);
	t->c.v = (int32_t)((uint32_t)v * (uint32_t)tex_h);
	t->oc = outcode(&t->c);
	t->projected = 0;
	t->stamp = tv_stamp;
	n_xform++;
}

static inline bool axis_backface_c(const u8 *v0, const int32_t *cam, int cull)
{
	const CVx *c = (const CVx *)v0;
	int axis = c->axis >> 1, neg = c->axis & 1;

	if (c->axis > 5)
		return false;
	int32_t plane = (int32_t)(&c->x)[axis] << 10, cp = cam[axis];
	bool front = neg ? cp < plane : cp > plane;

	return cull > 0 ? !front : front;
}

/* float vertices -> CVx, then Luanti's float copy is released; nullptr (and nothing changed)
 * when a value does not fit */
CLuxDriver::LuxVBLink *CLuxDriver::compact(const scene::IVertexBuffer *vb)
{
	auto *svb = dynamic_cast<scene::SVertexBuffer *>(const_cast<scene::IVertexBuffer *>(vb));
	std::vector<CVx> out;

	if (!svb || la_bench_nocompact())
		return nullptr;
	out.resize(svb->Data.size());
	for (size_t i = 0; i < svb->Data.size(); i++) {
		const video::S3DVertex &s = svb->Data[i];
		const u8 *p = (const u8 *)&s;
		int32_t q[5];

		for (int k = 0; k < 3; k++)
			q[k] = f2fx(p + 4 * k, 6);		/* 1/64 unit */
		q[3] = f2fx(p + 28, 11);			/* 1/2048 */
		q[4] = f2fx(p + 32, 11);
		for (int k = 0; k < 5; k++)
			if (q[k] < -32768 || q[k] > 32767) {
				if (getenv("LUXANTI_TRACEMESH"))
					fprintf(stderr, "MESH compact failed: %u vertices, value %d of %d\n",
						(unsigned)svb->Data.size(), k, (int)q[k]);
				return nullptr;
			}
		CVx &c = out[i];

		c.x = (int16_t)q[0]; c.y = (int16_t)q[1]; c.z = (int16_t)q[2];
		c.u = (int16_t)q[3]; c.v = (int16_t)q[4];
		c.color = s.Color.color;
		c.pad = 0;
		{
			u32 n[3], a = 7;

			memcpy(n, p + 12, 12);
			for (int k = 0; k < 3; k++)
				if ((n[k] & 0x7FFFFFFFu) == 0x3F800000u && !(n[(k + 1) % 3] & 0x7FFFFFFFu) &&
				    !(n[(k + 2) % 3] & 0x7FFFFFFFu))
					a = (u32)(2 * k + (n[k] >> 31));
			c.axis = (uint8_t)a;
		}
	}
	LuxVBLink *l = new LuxVBLink(vb);

	l->v.swap(out);
	registerHardwareBuffer(l);
	Compacted.push_back(l);
	n_compacted += svb->Data.size();
	std::vector<video::S3DVertex>().swap(svb->Data);	/* Luanti does not read them again */
	return l;
}

/* Back face of an axis-aligned quad (every node face), decided from the face normal's bits
 * and the camera position before any vertex is transformed: about half of all faces. */
static inline bool axis_backface(const u8 *v0, const int32_t *cam, int cull)
{
	u32 n[3];
	int axis = -1, neg = 0;

	memcpy(n, v0 + 12, 12);
	for (int i = 0; i < 3; i++) {
		u32 a = n[i] & 0x7FFFFFFFu;

		if (a == 0x3F800000u) {
			if (axis >= 0)
				return false;
			axis = i;
			neg = n[i] >> 31;
		} else if (a) {
			return false;
		}
	}
	if (axis < 0)
		return false;
	int32_t plane = f2fx(v0 + 4 * axis, 16), c = cam[axis];
	bool front = neg ? c < plane : c > plane;

	return cull > 0 ? !front : front;
}

/* triangles k0 .. k1 (index positions) of an index list of nidx entries; a quad (a, b, c)
 * (c, d, a) is one polygon */
void CLuxDriver::drawTriangles(const u8 *vb, u32 vertexCount, u32 stride, const void *indexList, E_INDEX_TYPE iType,
		u32 k0, u32 k1, u32 nidx, int kind)
{
	const u16 *i16 = (const u16 *)indexList;
	const u32 *i32 = (const u32 *)indexList;

	for (u32 k = k0; k + 2 < k1; k += 3) {
		u32 a, b, c, d = 0;
		TV *pv[4];
		int n = 3;

		if (iType == EIT_16BIT) {
			a = i16[k]; b = i16[k + 1]; c = i16[k + 2];
			if (k + 5 < nidx && i16[k + 3] == c && i16[k + 5] == a) {
				d = i16[k + 4];
				n = 4;
			} else if (k + 5 < nidx && i16[k + 3] == a && i16[k + 4] == c) {	/* (a,b,c)(a,c,d) */
				d = i16[k + 5];
				n = 4;
			}
		} else {
			a = i32[k]; b = i32[k + 1]; c = i32[k + 2];
			if (k + 5 < nidx && i32[k + 3] == c && i32[k + 5] == a) {
				d = i32[k + 4];
				n = 4;
			} else if (k + 5 < nidx && i32[k + 3] == a && i32[k + 4] == c) {
				d = i32[k + 5];
				n = 4;
			}
		}
		if (a >= vertexCount || b >= vertexCount || c >= vertexCount || (n == 4 && d >= vertexCount))
			continue;
		if (n == 4)
			k += 3;
		const u8 *src[4] = { vb + a * stride, vb + b * stride, vb + c * stride, vb + d * stride };

		n_polys++;
		if (Cull && CamOK && (Cpt ? axis_backface_c(src[0], CamM, Cull) : axis_backface(src[0], CamM, Cull))) {
			n_axis++;
			continue;
		}
		pv[0] = &tv[a]; pv[1] = &tv[b]; pv[2] = &tv[c]; pv[3] = &tv[d];
		for (int j = 0; j < n; j++)
			if (pv[j]->stamp != tv_stamp)
				Cpt ? xformC(pv[j], src[j]) : xform(pv[j], src[j]);
		drawPoly(pv, n, kind, src);
	}
}

/*########################################################################################################################*
*---------------------------------------------Groups: frustum culling per 16 polygons--------------------------------------*
*#########################################################################################################################*/
/* Static index buffers (Luanti's map block meshes) get a cached list of groups of up to 16
 * consecutive polygons with their bounding box (16.16), kept in IrrlichtMt's hardware buffer
 * link of the index buffer (rebuilt when the index or vertex buffer changes, dropped with the
 * buffer). A group entirely outside one frustum plane is skipped without transforming any of
 * its vertices - in a partly visible block most of them are. */
void CLuxDriver::buildGroups(LuxIBLink *l, const u8 *vb, u32 vertexCount, u32 stride, const void *indexList,
		E_INDEX_TYPE iType, u32 nidx)
{
	const u16 *i16 = (const u16 *)indexList;
	const u32 *i32 = (const u32 *)indexList;
	LuxGroup g;
	int polys = 0;

	l->groups.clear();
	g.k0 = 0;
	for (int i = 0; i < 3; i++)
		g.mn[i] = INT32_MAX, g.mx[i] = INT32_MIN;
	for (u32 k = 0; k + 2 < nidx; k += 3) {
		u32 idx[4];
		int n = 3;

		for (int j = 0; j < 3; j++)
			idx[j] = iType == EIT_16BIT ? i16[k + j] : i32[k + j];
		if (k + 5 < nidx) {
			u32 c3 = iType == EIT_16BIT ? i16[k + 3] : i32[k + 3], c5 = iType == EIT_16BIT ? i16[k + 5] : i32[k + 5];

			if (c3 == idx[2] && c5 == idx[0]) {
				idx[3] = iType == EIT_16BIT ? i16[k + 4] : i32[k + 4];
				n = 4;
			}
		}
		for (int j = 0; j < n; j++) {
			if (idx[j] >= vertexCount)
				continue;
			const u8 *p = vb + idx[j] * stride;

			for (int c = 0; c < 3; c++) {
				int32_t v = Cpt ? (int32_t)((const int16_t *)p)[c] << 10 : f2fx(p + 4 * c, 16);

				if (v < g.mn[c]) g.mn[c] = v;
				if (v > g.mx[c]) g.mx[c] = v;
			}
		}
		if (n == 4)
			k += 3;
		if (++polys == GROUP_POLYS || k + 3 >= nidx) {
			g.k1 = k + 3 > nidx ? nidx : k + 3;
			l->groups.push_back(g);
			g.k0 = g.k1;
			for (int i = 0; i < 3; i++)
				g.mn[i] = INT32_MAX, g.mx[i] = INT32_MIN;
			polys = 0;
		}
	}
}

CNullDriver::SHWBufferLink *CLuxDriver::createHardwareBuffer(const scene::HWBuffer *buf)
{
	if (!buf || buf->getBufferType() != scene::HWBuffer::Type::INDEX || buf->MappingHint != scene::EHM_STATIC)
		return nullptr;
	LuxIBLink *l = new LuxIBLink(buf);

	registerHardwareBuffer(l);
	return l;
}

/* the groups that are at least partly inside the 5 frustum planes (model space, from MVP) */
void CLuxDriver::drawGroups(const u8 *vb, u32 vertexCount, u32 stride, const void *indexList, E_INDEX_TYPE iType,
		int kind)
{
	int32_t pl[5][4];
	const u32 nidx = Groups->groups.empty() ? 0 : Groups->groups.back().k1;

	for (int i = 0; i < 4; i++) {
		pl[0][i] = MVP[i][3] + MVP[i][0];
		pl[1][i] = MVP[i][3] - MVP[i][0];
		pl[2][i] = MVP[i][3] + MVP[i][1];
		pl[3][i] = MVP[i][3] - MVP[i][1];
		pl[4][i] = MVP[i][3] + MVP[i][2];
	}
	for (const LuxGroup &g : Groups->groups) {
		bool out = false;

		for (int k = 0; k < 5 && !out; k++) {
			const int32_t *q = pl[k];
			int64_t d = ((int64_t)q[0] * (q[0] >= 0 ? g.mx[0] : g.mn[0]) +
				     (int64_t)q[1] * (q[1] >= 0 ? g.mx[1] : g.mn[1]) +
				     (int64_t)q[2] * (q[2] >= 0 ? g.mx[2] : g.mn[2])) / 65536 + q[3];

			out = d < 0;
		}
		if (out) {
			n_groups_out++;
			continue;
		}
		drawTriangles(vb, vertexCount, stride, indexList, iType, g.k0, g.k1, nidx, kind);
	}
}

void CLuxDriver::drawVertexPrimitiveList(const void *vertices, u32 vertexCount, const void *indexList,
		u32 primitiveCount, E_VERTEX_TYPE vType, scene::E_PRIMITIVE_TYPE pType, E_INDEX_TYPE iType)
{
	const u8 *vb = (const u8 *)vertices;
	const u32 stride = Cpt ? sizeof(CVx) : vertex_pitch(vType);
	const u16 *i16 = (const u16 *)indexList;
	const u32 *i32 = (const u32 *)indexList;
	int kind;

	if (!vertices || !vertexCount || !primitiveCount || la_bench_norender())
		return;
	/* both faces culled: Luanti hides the local player's model this way in first person */
	if (Material.BackfaceCulling && Material.FrontfaceCulling)
		return;
	FrameStats.Drawcalls++;
	FrameStats.PrimitivesDrawn += primitiveCount;
	n_calls++;
	kind = setupMaterial();
	updateMVP();
	depthForViewport();
	if (tv.size() < vertexCount)
		tv.resize(vertexCount + 256);

	tv_stamp++;

	switch (pType) {
	case scene::EPT_TRIANGLES:
		if (Groups) {
			drawGroups(vb, vertexCount, stride, indexList, iType, kind);
			break;
		}
		drawTriangles(vb, vertexCount, stride, indexList, iType, 0, primitiveCount * 3, primitiveCount * 3, kind);
		break;
	case scene::EPT_TRIANGLE_STRIP:
	case scene::EPT_TRIANGLE_FAN:
		for (u32 k = 0; k < primitiveCount; k++) {
			u32 a, b, c;
			TV *pv[3];

#define IX(j) (iType == EIT_16BIT ? (u32)i16[j] : i32[j])
			if (pType == scene::EPT_TRIANGLE_FAN) {
				a = IX(0); b = IX(k + 1); c = IX(k + 2);
			} else if (k & 1) {
				a = IX(k + 1); b = IX(k); c = IX(k + 2);
			} else {
				a = IX(k); b = IX(k + 1); c = IX(k + 2);
			}
#undef IX
			if (a >= vertexCount || b >= vertexCount || c >= vertexCount)
				continue;
			const u8 *src[3] = { vb + a * stride, vb + b * stride, vb + c * stride };

			pv[0] = &tv[a]; pv[1] = &tv[b]; pv[2] = &tv[c];
			for (int j = 0; j < 3; j++)
				if (pv[j]->stamp != tv_stamp)
					xform(pv[j], src[j]);
			drawPoly(pv, 3, kind, src);
		}
		break;
	case scene::EPT_LINES:
	case scene::EPT_LINE_STRIP:
	case scene::EPT_LINE_LOOP:
		for (u32 k = 0; k < primitiveCount; k++) {
			u32 a, b;
			TV *ta, *tb;
			u32 col;

			if (pType == scene::EPT_LINES) {
				a = iType == EIT_16BIT ? i16[2 * k] : i32[2 * k];
				b = iType == EIT_16BIT ? i16[2 * k + 1] : i32[2 * k + 1];
			} else {
				a = iType == EIT_16BIT ? i16[k] : i32[k];
				b = iType == EIT_16BIT ? i16[k + 1] : i32[k + 1];
			}
			if (a >= vertexCount || b >= vertexCount)
				continue;
			ta = &tv[a];
			tb = &tv[b];
			if (ta->stamp != tv_stamp)
				xform(ta, vb + a * stride);
			if (tb->stamp != tv_stamp)
				xform(tb, vb + b * stride);
			if ((ta->oc | tb->oc) & OC_GUARD)
				continue;	/* lines are short (selection box, debug): drop, don't clip */
			if (!ta->projected) { project(&ta->s, &ta->c); ta->projected = 1; }
			if (!tb->projected) { project(&tb->s, &tb->c); tb->projected = 1; }
			memcpy(&col, vb + a * stride + 24, 4);
			drawLine(ta->s.x >> 4, ta->s.y >> 4, tb->s.x >> 4, tb->s.y >> 4, col);
		}
		break;
	default:
		break;
	}
}

/*########################################################################################################################*
*----------------------------------------------------------2D-------------------------------------------------------------*
*#########################################################################################################################*/
static core::rect<s32> clip2d(const core::rect<s32> &r, const core::rect<s32> *clip, int fw, int fh)
{
	core::rect<s32> c = r;

	c.clipAgainst(core::rect<s32>(0, 0, fw, fh));
	if (clip)
		c.clipAgainst(*clip);
	return c;
}

static void set_poly_colour(SColor c)
{
	u32 v = c.color;
	uint32_t r = (v >> 16) & 255, g = (v >> 8) & 255, b = v & 255, a = v >> 24;

	poly_mr = r + (r >> 7);
	poly_mg = g + (g >> 7);
	poly_mb = b + (b >> 7);
	poly_ma = a + (a >> 7);
	poly_add = 0;
}

/* scaled (nearest) blit of a texture rectangle with colour modulation; Irrlicht's colours
 * are upper-left, lower-left, lower-right, upper-right: a vertical gradient is honoured */
void CLuxDriver::blit(const CLuxTexture *t, const core::rect<s32> &dest, const core::rect<s32> &src,
		const core::rect<s32> *clip, const SColor *c, bool useAlpha)
{
	core::rect<s32> d;
	int dw = dest.getWidth(), dh = dest.getHeight(), sw = src.getWidth(), sh = src.getHeight();
	int32_t du, dv, u0, v0;
	bool grad = c[0] != c[1];
	const u32 *px;
	int pitch, tw, th;

	static int trace = -1;

	if (trace < 0)
		trace = getenv("LUXANTI_TRACE2D") ? atoi(getenv("LUXANTI_TRACE2D")) : 0;
	if (trace > 0) {
		trace--;
		fprintf(stderr, "2D %s %dx%d dest %d,%d %dx%d src %d,%d %dx%d col %08x alpha %d\n",
			t ? t->getName().getPath().c_str() : "-", t ? t->W : 0, t ? t->H : 0,
			dest.UpperLeftCorner.X, dest.UpperLeftCorner.Y, dw, dh, src.UpperLeftCorner.X,
			src.UpperLeftCorner.Y, sw, sh, c[0].color, useAlpha);
	}
	if (!t || !t->Px || dw <= 0 || dh <= 0 || sw == 0 || sh == 0 || la_bench_norender())
		return;
	d = clip2d(dest, clip, fb_w, fb_h);
	if (d.getWidth() <= 0 || d.getHeight() <= 0)
		return;
	FrameStats.Drawcalls++;
	px = t->Px;
	pitch = t->W;
	tw = t->W;
	th = t->H;
	du = (int32_t)(((int64_t)sw << 16) / dw);
	dv = (int32_t)(((int64_t)sh << 16) / dh);
	u0 = (src.UpperLeftCorner.X << 16) + du / 2 + du * (d.UpperLeftCorner.X - dest.UpperLeftCorner.X);
	v0 = (src.UpperLeftCorner.Y << 16) + dv / 2 + dv * (d.UpperLeftCorner.Y - dest.UpperLeftCorner.Y);
	set_poly_colour(c[0]);
	const bool plain = !grad && c[0].color == 0xFFFFFFFFu;
	const bool blend = useAlpha || c[0].getAlpha() < 255 || c[1].getAlpha() < 255;

	for (int y = d.UpperLeftCorner.Y; y < d.LowerRightCorner.Y; y++, v0 += dv) {
		int sy = v0 >> 16;
		u32 *o = cbuf + y * fb_w;
		int32_t u = u0;

		sy = sy < 0 ? 0 : sy >= th ? th - 1 : sy;
		if (grad) {
			int k = (y - dest.UpperLeftCorner.Y) * 256 / dh;
			u32 a = c[0].color, b = c[1].color, m = 0;

			for (int s = 0; s < 32; s += 8) {
				int ca = (a >> s) & 255, cb = (b >> s) & 255;
				m |= (u32)(ca + ((cb - ca) * k >> 8)) << s;
			}
			set_poly_colour(SColor(m));
		}
		const u32 *row = px + sy * pitch;

		for (int x = d.UpperLeftCorner.X; x < d.LowerRightCorner.X; x++, u += du) {
			int sx = u >> 16;
			u32 tx, s;

			sx = sx < 0 ? 0 : sx >= tw ? tw - 1 : sx;
			tx = row[sx];
			if (plain && !useAlpha) {
				o[x] = tx | 0xFF000000u;
				continue;
			}
			s = plain ? tx : shade_px(tx);
			if (blend) {
				uint32_t a = useAlpha ? ((tx >> 24) * poly_ma) >> 8 : poly_ma > 255 ? 255 : poly_ma;

				if (a >= 255)
					o[x] = s | 0xFF000000u;
				else if (a)
					o[x] = lerp_px(o[x], s, a + (a >> 7));
			} else {
				o[x] = s | 0xFF000000u;
			}
		}
	}
}

void CLuxDriver::draw2DRectangle(const core::rect<s32> &pos, SColor lu, SColor ru, SColor ld, SColor rd,
		const core::rect<s32> *clip)
{
	core::rect<s32> d = clip2d(pos, clip, fb_w, fb_h);
	int h = pos.getHeight();

	if (getenv("LUXANTI_TRACE2D"))
		fprintf(stderr, "RECT %d,%d %dx%d col %08x %08x clip %d\n", pos.UpperLeftCorner.X, pos.UpperLeftCorner.Y,
			pos.getWidth(), pos.getHeight(), lu.color, ld.color, clip != nullptr);

	if (d.getWidth() <= 0 || d.getHeight() <= 0 || la_bench_norender())
		return;
	FrameStats.Drawcalls++;
	for (int y = d.UpperLeftCorner.Y; y < d.LowerRightCorner.Y; y++) {
		u32 col = lu.color, lo = ld.color, m = 0;
		int k = h > 1 ? (y - pos.UpperLeftCorner.Y) * 256 / h : 0;
		uint32_t a;
		u32 *o = cbuf + y * fb_w;

		/* vertical gradient (left column); horizontal ones are rare in Luanti's GUI */
		for (int s = 0; s < 32; s += 8) {
			int ca = (col >> s) & 255, cb = (lo >> s) & 255;
			m |= (u32)(ca + ((cb - ca) * k >> 8)) << s;
		}
		(void)ru;
		(void)rd;
		a = m >> 24;
		if (!a)
			continue;
		if (a >= 255) {
			for (int x = d.UpperLeftCorner.X; x < d.LowerRightCorner.X; x++)
				o[x] = m;
		} else {
			for (int x = d.UpperLeftCorner.X; x < d.LowerRightCorner.X; x++)
				o[x] = lerp_px(o[x], m, a + (a >> 7));
		}
	}
}

void CLuxDriver::draw2DLine(const core::position2d<s32> &start, const core::position2d<s32> &end, SColor color)
{
	int keep[4] = { sc_x0, sc_y0, sc_x1, sc_y1 };

	if (la_bench_norender())
		return;
	sc_x0 = 0; sc_y0 = 0; sc_x1 = fb_w; sc_y1 = fb_h;
	drawLine(start.X, start.Y, end.X, end.Y, color.color);
	sc_x0 = keep[0]; sc_y0 = keep[1]; sc_x1 = keep[2]; sc_y1 = keep[3];
}

/* 2D triangles in pixel coordinates (inventory slot backgrounds) */
void CLuxDriver::draw2DVertexPrimitiveList(const void *vertices, u32 vertexCount, const void *indexList,
		u32 primitiveCount, E_VERTEX_TYPE vType, scene::E_PRIMITIVE_TYPE pType, E_INDEX_TYPE iType)
{
	const u8 *vb = (const u8 *)vertices;
	const u32 stride = vertex_pitch(vType);
	int keep[4] = { sc_x0, sc_y0, sc_x1, sc_y1 };

	if (!vertices || !vertexCount || la_bench_norender())
		return;
	setupMaterial();
	sc_x0 = 0; sc_y0 = 0; sc_x1 = fb_w; sc_y1 = fb_h;
	if (pType == scene::EPT_TRIANGLES) {
		for (u32 k = 0; k < primitiveCount; k++) {
			SV sv[3];
			u32 vc;

			for (int j = 0; j < 3; j++) {
				u32 i = iType == EIT_16BIT ? ((const u16 *)indexList)[3 * k + j] : ((const u32 *)indexList)[3 * k + j];
				const u8 *p = vb + (i < vertexCount ? i : 0) * stride;

				sv[j].x = f2fx(p, 4);
				sv[j].y = f2fx(p + 4, 4);
				sv[j].iw = 0;
				sv[j].U = (int32_t)((uint32_t)f2fx(p + 28, 16) * (uint32_t)tex_w);
				sv[j].V = (int32_t)((uint32_t)f2fx(p + 32, 16) * (uint32_t)tex_h);
			}
			memcpy(&vc, vb + (((iType == EIT_16BIT) ? ((const u16 *)indexList)[3 * k] : ((const u32 *)indexList)[3 * k]) % vertexCount) * stride + 24, 4);
			set_poly_colour(SColor(vc));
			if (st_blend == B_NONE && (vc >> 24) < 255)
				st_blend = B_ALPHA;
			draw_polygon(sv, 3, span_2d, false);
		}
	} else if (pType == scene::EPT_LINES) {
		for (u32 k = 0; k < primitiveCount; k++) {
			u32 a = iType == EIT_16BIT ? ((const u16 *)indexList)[2 * k] : ((const u32 *)indexList)[2 * k];
			u32 b = iType == EIT_16BIT ? ((const u16 *)indexList)[2 * k + 1] : ((const u32 *)indexList)[2 * k + 1];
			u32 c;

			if (a >= vertexCount || b >= vertexCount)
				continue;
			memcpy(&c, vb + a * stride + 24, 4);
			drawLine(f2fx(vb + a * stride, 0), f2fx(vb + a * stride + 4, 0),
				 f2fx(vb + b * stride, 0), f2fx(vb + b * stride + 4, 0), c);
		}
	}
	sc_x0 = keep[0]; sc_y0 = keep[1]; sc_x1 = keep[2]; sc_y1 = keep[3];
}

/* the menu pointer (no OS cursor here): an arrow with a dark outline */
void CLuxDriver::drawPointer()
{
	static const char *const arrow[11] = {
		"X", "XX", "X.X", "X..X", "X...X", "X....X", "X.....X", "X..XXXX", "X.X", "XX", "X",
	};
	int px, py;

	if (la_cursor_relative() || !la_cursor_visible())
		return;
	la_cursor_get(&px, &py);
	for (int y = 0; y < 11; y++)
		for (int x = 0; arrow[y][x]; x++) {
			int sx = px + x, sy = py + y;

			if (sx < 0 || sy < 0 || sx >= W || sy >= H)
				continue;
			Color[sy * W + sx] = arrow[y][x] == 'X' ? 0xFF101010u : 0xFFFFFFFFu;
		}
}

}	/* namespace video */

/* counters since the last call, per frame */
void la_driver_stats(unsigned frames)
{
	using namespace video;
	uint64_t f = frames ? frames : 1;

	fprintf(stderr, LA_NAME ": BENCH 3D per frame: %llu groups of %d polygons outside, %llu polygons affine; %llu vertices compacted so far\n",
		(unsigned long long)(n_groups_out / f), GROUP_POLYS, (unsigned long long)(n_affine / f), (unsigned long long)n_compacted);
	fprintf(stderr, LA_NAME ": BENCH 3D per frame: %llu draw calls, %llu polygons (%llu back faces by normal, "
		"%llu outside, %llu back faces by winding, %llu drawn), %llu vertices transformed, %llu pixels\n",
		(unsigned long long)(n_calls / f), (unsigned long long)(n_polys / f), (unsigned long long)(n_axis / f),
		(unsigned long long)(n_reject / f), (unsigned long long)(n_back / f), (unsigned long long)(n_drawn / f),
		(unsigned long long)(n_xform / f), (unsigned long long)(n_pixels / f));
	n_calls = n_polys = n_axis = n_reject = n_back = n_drawn = n_xform = n_pixels = n_groups_out = n_affine = 0;
}

namespace video
{

static CLuxDriver *the_driver;

/* a material renderer for base type b (EMT_SOLID .. EMT_ONETEXTURE_BLEND); returns its id */
static s32 add_material(CLuxDriver *d, u32 b)
{
	bool t = b == EMT_TRANSPARENT_ALPHA_CHANNEL || b == EMT_TRANSPARENT_VERTEX_ALPHA || b == EMT_ONETEXTURE_BLEND;
	IMaterialRenderer *imr = new CLuxMaterialRenderer(t);
	s32 id = d->addMaterialRenderer(imr);

	imr->drop();
	return id;
}

IVideoDriver *createLuxDriver(io::IFileSystem *io, const core::dimension2d<u32> &screenSize)
{
	CLuxDriver *d = new CLuxDriver(io, screenSize);

	the_driver = d;

	/* the built-in material types 0..4 (plain shading) */
	for (u32 i = 0; sBuiltInMaterialTypeNames[i]; ++i)
		add_material(d, i);
	/* one block of the same five per shading kind */
	for (int k = 1; k < K_N; k++)
		for (u32 b = 0; b < N_BASE; b++) {
			s32 id = add_material(d, b);

			if (k == 1 && b == 0)
				mat_first = id;
		}
	return d;
}

}	/* namespace video */

/* Called by Luanti (patch 0006, Client::step, main thread) when a map block mesh arrives.
 * Compacting on the first draw alone leaves the float vertices of every block that has not
 * been in view yet (behind the camera, or re-meshed when a neighbour arrived): ~1 MB. */
void luxanti_mesh_ready(scene::IMesh *mesh)
{
	if (!mesh || !video::the_driver)
		return;
	for (u32 i = 0; i < mesh->getMeshBufferCount(); i++)
		video::the_driver->precompact(mesh->getMeshBuffer(i));
}
