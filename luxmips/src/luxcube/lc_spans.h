/* luxcube: spans and the resumable polygon row walker, shared by lc_gfx.c (74Kc) and
 * lc_scpu_kern.c (the second CPU), so that both draw with exactly the same code.
 * The includer provides BitmapCol / PackedCol and their macros, CC_INLINE, LC_PREFETCH, PROF_T,
 * PROF_SPAN_DONE, MAX_POLY and the state the spans read: cbuf, dbuf, fb_w, tex_px, tex_w,
 * tex_wmask, tex_hmask, poly_col, poly_tex, g_diw, g_dU, g_dV, sc_x0, sc_x1, gfx_depthTest,
 * gfx_depthWrite, gfx_alphaTest, gfx_alphaBlend, col_write (lc_gfx.c: the game's; the SCPU:
 * set from each record). */
#ifndef LC_SPANS_H
#define LC_SPANS_H

static CC_INLINE BitmapCol shade(BitmapCol t, PackedCol c)
{
	int r = (BitmapCol_R(t) * PackedCol_R(c)) >> 8;
	int g = (BitmapCol_G(t) * PackedCol_G(c)) >> 8;
	int b = (BitmapCol_B(t) * PackedCol_B(c)) >> 8;

	return BitmapCol_Make(r, g, b, 255);
}

static CC_INLINE BitmapCol blend(BitmapCol dst, int r, int g, int b, int a)
{
	int dr = BitmapCol_R(dst), dg = BitmapCol_G(dst), db = BitmapCol_B(dst);

	return BitmapCol_Make(dr + ((a * (r - dr)) >> 8), dg + ((a * (g - dg)) >> 8), db + ((a * (b - db)) >> 8), 255);
}

/* (a * b) >> sh of 32-bit a, b as the low 32 bits of the 64-bit product. With the DSP ASE on
 * a DSP accumulator: mult + extr.w (truncating, like the shift), 2 instructions where GCC
 * spends ~9 on 64-bit arithmetic. */
#if defined __mips_dspr2
#define MUL_SHR(a, b, sh) ((int32_t)__builtin_mips_extr_w(__builtin_mips_mult((int32_t)(a), (int32_t)(b)), (sh)))
#else
#define MUL_SHR(a, b, sh) ((int32_t)(((int64_t)(int32_t)(a) * (int32_t)(b)) >> (sh)))
#endif

/* u = U / iw, scaled: U * (2^40 / iw) >> 16; iw >> 8 is at least 128 in the visible range
 * (rec < 2^31: a signed product; rounding at the far edge can give more) */
static CC_INLINE int32_t persp(int32_t U, uint32_t rec)
{
#if defined __mips_dspr2
	if ((int32_t)rec >= 0)
		return MUL_SHR(U, rec, 16);
#endif
	return (int32_t)(((int64_t)U * rec) >> 16);
}

static CC_INLINE uint32_t persp_rec(int32_t iw)
{
	uint32_t d = (uint32_t)iw >> 8;

	return 0xFFFFFFFFu / (d ? d : 1);
}

static const int32_t inv_n[17] = { 0, 65536, 32768, 21846, 16384, 13108, 10923, 9363, 8192, 7282, 6554,
				    5958, 5462, 5042, 4682, 4370, 4096 };

/* Shading of a texel by the polygon's (flat) vertex colour, specialised: white = the texel,
 * grey (r = g = b, the world's face shading) = two channels per multiply, else per channel. */
static int poly_athr;		/* alpha test: texels with alpha below this are dropped */
static uint32_t poly_grey;	/* grey level for the packed multiply */

#define SHADE_WHITE(t)	((t) | 0xFF000000u)
#if defined __mips_dspr2
/* DSP ASE: (byte x halfword) for two bytes at once, then the high byte of each product:
 * per channel (texel * factor) >> 8, exactly as shade(); 6 cycles a texel instead of 18. */
typedef signed char lc_v4i8 __attribute__((vector_size(4)));
typedef short lc_v2q15 __attribute__((vector_size(4)));
#define SHADE_DSP(t)	((BitmapCol)__builtin_mips_precrq_qb_ph(					\
				__builtin_mips_muleu_s_ph_qbl((lc_v4i8)(t), (lc_v2q15)f_ar),		\
				__builtin_mips_muleu_s_ph_qbr((lc_v4i8)(t), (lc_v2q15)f_gb)) | 0xFF000000u)
#define SHADE_GREY(t)	SHADE_DSP(t)
#define SHADE_COLOUR(t)	SHADE_DSP(t)
#else
#define SHADE_GREY(t)	(((((t) & 0x00FF00FFu) * grey >> 8) & 0x00FF00FFu) | \
			 ((((t) & 0x0000FF00u) * grey >> 8) & 0x0000FF00u) | 0xFF000000u)
#define SHADE_COLOUR(t)	shade(t, col)
#endif

/* Alpha blending of a shaded texel (span_blend; span_blendw in lc_gfx.c). DSP ASE: the texel
 * shaded with its alpha in one go (SHADE_DSP with the alpha factor: a r g b), then per channel
 * d + (a * (s - d) >> 8) on halfword pairs: (s - d) << 7 times a as Q15 (mulq_s.ph, truncating)
 * is a * (s - d) >> 8; the same bytes as blend() for every a, s, d (exhaustively compared). */
#if defined __mips_dspr2
#define SHADE_ARGB(t)	((uint32_t)__builtin_mips_precrq_qb_ph(					\
				__builtin_mips_muleu_s_ph_qbl((lc_v4i8)(t), (lc_v2q15)fa_ar),		\
				__builtin_mips_muleu_s_ph_qbr((lc_v4i8)(t), (lc_v2q15)fa_gb)))
static CC_INLINE BitmapCol blend_dsp(BitmapCol d, uint32_t s, int a)
{
	lc_v2q15 sh = __builtin_mips_preceu_ph_qbl((lc_v4i8)s), sl = __builtin_mips_preceu_ph_qbr((lc_v4i8)s);
	lc_v2q15 dh = __builtin_mips_preceu_ph_qbl((lc_v4i8)d), dl = __builtin_mips_preceu_ph_qbr((lc_v4i8)d);
	lc_v2q15 av = (lc_v2q15)__builtin_mips_repl_ph(a);
	lc_v2q15 xh = __builtin_mips_shll_ph(__builtin_mips_subq_ph(sh, dh), 7);
	lc_v2q15 xl = __builtin_mips_shll_ph(__builtin_mips_subq_ph(sl, dl), 7);

	return (BitmapCol)__builtin_mips_precr_qb_ph(__builtin_mips_addq_ph(dh, __builtin_mips_mulq_s_ph(xh, av)),
						     __builtin_mips_addq_ph(dl, __builtin_mips_mulq_s_ph(xl, av))) | 0xFF000000u;
}
/* a = the texel's alpha times the colour's; skipped when 0, else blended into cb[x0] */
#define BLEND_TEXEL(t)	{ uint32_t s_ = SHADE_ARGB(t);						\
			  a = (int)(s_ >> 24);							\
			  if (!a)								\
				continue;							\
			  cb[x0] = blend_dsp(cb[x0], s_, a); }
#else
#define BLEND_TEXEL(t)	a = (BitmapCol_A(t) * ca) >> 8;						\
			if (!a)									\
				continue;							\
			cb[x0] = blend(cb[x0], (BitmapCol_R(t) * cr) >> 8, (BitmapCol_G(t) * cg) >> 8, \
				       (BitmapCol_B(t) * cbl) >> 8, a);
#endif

/* Textured, depth test + write, perspective-correct: exact u, v every 16 pixels, linear in
 * between. ATEST: alpha test (the world's main pass: cutout blocks like leaves).
 * SPAN_TEXTURED_LOOP is the span itself: it draws x0 .. x1 - 1 of the row cb / db from iw, U, V
 * with the constants of SPAN_TEXTURED_CONSTS; both the span functions and the row walkers that
 * draw their spans in place (ROWS_WALK) use it, so they compute the same pixels. */
#define SPAN_TEXTURED_CONSTS(diw_, dU_, dV_)						\
	const BitmapCol *tp = tex_px;							\
	const int tw = tex_w, wm = tex_wmask, hm = tex_hmask;				\
	const uint32_t athr = (uint32_t)poly_athr << 24, grey = poly_grey;		\
	const PackedCol col = poly_col;							\
	/* DSP factors: R in the low half of f_ar (alpha's is unused), G and B in f_gb */	\
	const uint32_t f_ar = PackedCol_R(col), f_gb = (uint32_t)PackedCol_G(col) << 16 | PackedCol_B(col); \
	const int32_t diw = (diw_), dU = (dU_), dV = (dV_);	/* the stores may alias globals */ \
	(void)athr; (void)grey; (void)col; (void)f_ar; (void)f_gb;

#define SPAN_TEXTURED_LOOP(ATEST, SHADE)						\
	{										\
	uint32_t rec = persp_rec(iw);							\
	int32_t u = persp(U, rec), v = persp(V, rec);					\
											\
	while (x0 < x1) {								\
		int n = x1 - x0 > 16 ? 16 : x1 - x0, i;					\
		int32_t iw_e = iw + diw * n, U_e = U + dU * n, V_e = V + dV * n;	\
		int32_t u_e, v_e, du, dv;						\
											\
		rec = persp_rec(iw_e);							\
		u_e = persp(U_e, rec);							\
		v_e = persp(V_e, rec);							\
		du = n == 16 ? (u_e - u) >> 4 : MUL_SHR(u_e - u, inv_n[n], 16); \
		dv = n == 16 ? (v_e - v) >> 4 : MUL_SHR(v_e - v, inv_n[n], 16); \
		for (i = 0; i < n; i++, x0++, iw += diw, u += du, v += dv) {		\
			BitmapCol t;							\
											\
			if (iw < db[x0])						\
				continue;						\
			t = tp[((v >> 16) & hm) * tw + ((u >> 16) & wm)];		\
			if (ATEST && t < athr)						\
				continue;						\
			db[x0] = iw;							\
			cb[x0] = SHADE(t);						\
		}									\
		iw = iw_e; U = U_e; V = V_e; u = u_e; v = v_e;				\
	}										\
	}

#define SPAN_TEXTURED(name, ATEST, SHADE)						\
static void name(int y, int x0, int x1, int32_t iw, int32_t U, int32_t V)		\
{											\
	BitmapCol *cb = cbuf + y * fb_w;						\
	int32_t *db = dbuf + y * fb_w;							\
	SPAN_TEXTURED_CONSTS(g_diw, g_dU, g_dV)						\
	SPAN_TEXTURED_LOOP(ATEST, SHADE)						\
}

SPAN_TEXTURED(span_opaque_w, 0, SHADE_WHITE)
SPAN_TEXTURED(span_opaque_g, 0, SHADE_GREY)
SPAN_TEXTURED(span_opaque_c, 0, SHADE_COLOUR)
SPAN_TEXTURED(span_atest_w, 1, SHADE_WHITE)
SPAN_TEXTURED(span_atest_g, 1, SHADE_GREY)
SPAN_TEXTURED(span_atest_c, 1, SHADE_COLOUR)

/* Translucent pass 1: depth only (no colour, no alpha test) - no texture needed at all. */
#define SPAN_DEPTH_CONSTS(diw_, dU_, dV_)						\
	const int32_t diw = (diw_);							\
	(void)(dU_); (void)(dV_);

#define SPAN_DEPTH_LOOP									\
	{										\
	int32_t *dp = db + x0, *de = db + x1;						\
											\
	for (; dp < de; dp++, iw += diw)						\
		if (iw >= *dp)								\
			*dp = iw;							\
	}

static void span_depth(int y, int x0, int x1, int32_t iw, int32_t U, int32_t V)
{
	int32_t *db = dbuf + y * fb_w + x0, *end = dbuf + y * fb_w + x1;
	const int32_t diw = g_diw;

	for (; db < end; db++, iw += diw)	/* SPAN_DEPTH_LOOP (kept apart: the SCPU's image stays as it is) */
		if (iw >= *db)
			*db = iw;
}

/* Translucent pass 2: textured, depth test against pass 1 (no write), alpha blend. */
#define SPAN_BLEND_CONSTS(diw_, dU_, dV_)						\
	const BitmapCol *tp = tex_px;							\
	const int tw = tex_w, wm = tex_wmask, hm = tex_hmask;				\
	const PackedCol col = poly_col;							\
	const int ca = PackedCol_A(col), cr = PackedCol_R(col), cg = PackedCol_G(col), cbl = PackedCol_B(col); \
	const uint32_t fa_ar = (uint32_t)ca << 16 | (uint32_t)cr, fa_gb = (uint32_t)cg << 16 | (uint32_t)cbl; \
	const int32_t diw = (diw_), dU = (dU_), dV = (dV_);	/* locals: the pixel stores may alias globals */ \
	(void)fa_ar; (void)fa_gb;

#define SPAN_BLEND_LOOP									\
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
		du = n == 8 ? (u_e - u) >> 3 : MUL_SHR(u_e - u, inv_n[n], 16);		\
		dv = n == 8 ? (v_e - v) >> 3 : MUL_SHR(v_e - v, inv_n[n], 16);		\
		for (i = 0; i < n; i++, x0++, iw += diw, u += du, v += dv) {		\
			BitmapCol t;							\
			int a;								\
											\
			if (iw < db[x0])						\
				continue;						\
			t = tp[((v >> 16) & hm) * tw + ((u >> 16) & wm)];		\
			BLEND_TEXEL(t)							\
		}									\
		iw = iw_e; U = U_e; V = V_e; u = u_e; v = v_e;				\
	}										\
	}

static void span_blend(int y, int x0, int x1, int32_t iw, int32_t U, int32_t V)
{
	BitmapCol *cb = cbuf + y * fb_w;
	const int32_t *db = dbuf + y * fb_w;
	SPAN_BLEND_CONSTS(g_diw, g_dU, g_dV)
	SPAN_BLEND_LOOP
}

/* Everything else in 3D: alpha test, blending, depth-only, untextured. */
static void span_generic(int y, int x0, int x1, int32_t iw, int32_t U, int32_t V)
{
	BitmapCol *cb = cbuf + y * fb_w;
	int32_t *db = dbuf + y * fb_w;
	const PackedCol col = poly_col;
	const int ca = PackedCol_A(col), cr = PackedCol_R(col), cg = PackedCol_G(col), cbl = PackedCol_B(col);
	uint32_t rec = persp_rec(iw);
	int32_t u = persp(U, rec), v = persp(V, rec);

	while (x0 < x1) {
		int n = x1 - x0 > 8 ? 8 : x1 - x0, i;
		int32_t iw_e = iw + g_diw * n, U_e = U + g_dU * n, V_e = V + g_dV * n;
		int32_t u_e = 0, v_e = 0, du = 0, dv = 0;

		if (poly_tex) {
			rec = persp_rec(iw_e);
			u_e = persp(U_e, rec);
			v_e = persp(V_e, rec);
			du = MUL_SHR(u_e - u, inv_n[n], 16);
			dv = MUL_SHR(v_e - v, inv_n[n], 16);
		}
		for (i = 0; i < n; i++, x0++, iw += g_diw, u += du, v += dv) {
			int r = cr, g = cg, b = cbl, a = ca;

			if (gfx_depthTest && iw < db[x0])
				continue;
			if (poly_tex) {
				BitmapCol t = tex_px[((v >> 16) & tex_hmask) * tex_w + ((u >> 16) & tex_wmask)];

				a = (BitmapCol_A(t) * ca) >> 8;
				r = (BitmapCol_R(t) * cr) >> 8;
				g = (BitmapCol_G(t) * cg) >> 8;
				b = (BitmapCol_B(t) * cbl) >> 8;
			}
			if (gfx_alphaTest && a < 0x80)
				continue;
			if (gfx_depthWrite)
				db[x0] = iw;
			if (!col_write)
				continue;
			if (gfx_alphaBlend && a < 255) {
				if (a)
					cb[x0] = blend(cb[x0], r, g, b, a);
			} else {
				cb[x0] = BitmapCol_Make(r, g, b, 255);
			}
		}
		iw = iw_e; U = U_e; V = V_e; u = u_e; v = v_e;
	}
}

typedef void (*SpanFunc)(int y, int x0, int x1, int32_t iw, int32_t U, int32_t V);
/* the spans a polygon handed to the SCPU can use, by number (same table on both CPUs) */
static const SpanFunc lc_span_table[] = {
	span_opaque_w, span_opaque_g, span_opaque_c, span_atest_w, span_atest_g, span_atest_c,
	span_depth, span_blend, span_generic
};
#define LC_NSPANS ((int)(sizeof(lc_span_table) / sizeof(lc_span_table[0])))

/* x in 16.16 pixels along one polygon edge, stepped per row */
struct edge { int32_t x, slope; int row_end, idx; };

/* A polygon after setup: gradients, the attributes at (0, row), the two edge walkers and the
 * corners; `row` advances as rows are drawn, so drawing can stop at a row and go on later
 * (on the other CPU). Screen corners fit 16 bits (guard band: |x|, |y| < 16000 sub-pixels). */
struct prec {
	uint8_t n, top, bot, persp;
	uint16_t st;			/* unused */
	int16_t row, row_end;		/* next row to draw, end (exclusive) */
	int32_t dU, dV, diw, dUdy, dVdy, diwdy;
	uint32_t rU, rV, rI;		/* at the centre of pixel (0, row) */
	struct edge ea, eb;
	int16_t vx[MAX_POLY], vy[MAX_POLY];
};

/* Edge a->b (a above b) for the rows whose pixel centre y_c has a.y <= y_c < b.y. Screen
 * coordinates are below 2^15 sub-pixels (guard band), so 32-bit divides are exact enough. */
static void edge_start(struct edge *e, int32_t ax, int32_t ay, int32_t bx, int32_t by, int row)
{
	int32_t dx = bx - ax, dy = by - ay, oy = row * 16 + 8 - ay, num, q, r;

	e->row_end = (by - 8 + 15) >> 4;
	if (e->row_end <= row)
		return;				/* ends above this row's centre: not used */
	e->slope = dx * 65536 / dy;		/* pixels per row, 16.16 */
	num = dx * oy;				/* 0 <= oy < dy */
	q = num / dy;
	r = num - q * dy;
	e->x = (ax + q) * 4096 + r * 4096 / dy;
}

/* walk one chain (dir +1 / -1 through the corners) until its edge covers 'row' */
static int chain_advance(struct edge *e, const struct prec *p, int dir, int row)
{
	while (e->row_end <= row) {
		int cur = e->idx, nx = cur + dir;

		if (cur == p->bot)
			return 0;
		nx = nx == p->n ? 0 : nx < 0 ? p->n - 1 : nx;
		e->idx = nx;
		if (p->vy[nx] > p->vy[cur])
			edge_start(e, p->vx[cur], p->vy[cur], p->vx[nx], p->vy[nx], row);
	}
	return 1;
}

/* draw rows o->row .. min(lim, o->row_end) - 1 and remember where it stopped */
static void poly_rows(struct prec *o, int lim, SpanFunc span)
{
	int row = o->row, row_end = o->row_end < lim ? o->row_end : lim;
	uint32_t rU = o->rU, rV = o->rV, rI = o->rI;
	const uint32_t dUdy = (uint32_t)o->dUdy, dVdy = (uint32_t)o->dVdy, diwdy = (uint32_t)o->diwdy;
	const int persp = o->persp;

	g_dU = o->dU;
	g_dV = o->dV;
	g_diw = o->diw;
	for (; row < row_end; row++, rU += dUdy, rV += dVdy, rI += diwdy) {
		int x0, x1;
		int32_t iw;

		if (o->ea.row_end <= row && !chain_advance(&o->ea, o, 1, row))
			break;
		if (o->eb.row_end <= row && !chain_advance(&o->eb, o, -1, row))
			break;
		x0 = ((o->ea.x < o->eb.x ? o->ea.x : o->eb.x) + 32767) >> 16;
		x1 = ((o->ea.x < o->eb.x ? o->eb.x : o->ea.x) + 32767) >> 16;
		o->ea.x += o->ea.slope;
		o->eb.x += o->eb.slope;
		if (x0 < sc_x0) x0 = sc_x0;
		if (x1 > sc_x1) x1 = sc_x1;
		if (x0 >= x1)
			continue;
		iw = (int32_t)(rI + (uint32_t)g_diw * (uint32_t)x0);
		if (persp && iw < 256)
			iw = 256;		/* rounding at the far edge: keep 1/w positive */
		if (row + 1 < row_end) {	/* the next row's lines arrive while this one is drawn */
			LC_PREFETCH(cbuf + (row + 1) * fb_w + x0);
			if (persp)
				LC_PREFETCH(dbuf + (row + 1) * fb_w + x0);
		}
		{
			PROF_T(ts);

			span(row, x0, x1, iw, (int32_t)(rU + (uint32_t)g_dU * (uint32_t)x0),
			     (int32_t)(rV + (uint32_t)g_dV * (uint32_t)x0));
			PROF_SPAN_DONE(ts, x1 - x0);
		}
	}
	o->row = (int16_t)row;
	o->rU = rU;
	o->rV = rV;
	o->rI = rI;
}

#ifdef LC_SPANS_ROWS
/* ROWS_SKIP_HIDDEN (default 1): before a span's perspective set-up, its pixels' 1/w are compared
 * with the depth buffer exactly as the span would (all its spans test depth); a span whose every
 * pixel fails is not drawn, which changes no pixel */
#ifndef ROWS_SKIP_HIDDEN
#define ROWS_SKIP_HIDDEN 1
#endif
/* poly_rows with the span drawn in place (lc_gfx.c, LC_FUSED_ROWS): the same rows, edges,
 * attributes and span arithmetic, without a call per row and without reloading the polygon's
 * and the span's state from memory each time. CONSTS(diw, dU, dV) declares what LOOP reads
 * besides cb, db (the row), x0, x1, iw, U, V (SPAN_*_CONSTS / SPAN_*_LOOP above). */
#define ROWS_WALK(name, CONSTS, LOOP)							\
static void name(struct prec *o, int lim)						\
{											\
	int row = o->row, row_end = o->row_end < lim ? o->row_end : lim;		\
	uint32_t rU = o->rU, rV = o->rV, rI = o->rI;					\
	const uint32_t dUdy = (uint32_t)o->dUdy, dVdy = (uint32_t)o->dVdy, diwdy = (uint32_t)o->diwdy; \
	const int pc = o->persp, w = fb_w, xa = sc_x0, xb = sc_x1;			\
	BitmapCol *const cbase = cbuf;							\
	int32_t *const dbase = dbuf;							\
	int32_t ax = o->ea.x, as = o->ea.slope, bx = o->eb.x, bs = o->eb.slope;	\
	int ae = o->ea.row_end, be = o->eb.row_end;					\
	const int32_t wdiw = o->diw, wdU = o->dU, wdV = o->dV;			\
	CONSTS(wdiw, wdU, wdV)							\
											\
	g_dU = wdU;									\
	g_dV = wdV;									\
	g_diw = wdiw;								\
	for (; row < row_end; row++, rU += dUdy, rV += dVdy, rI += diwdy) {		\
		int x0, x1;								\
		int32_t iw, U, V;							\
		BitmapCol *cb;								\
		int32_t *db;								\
											\
		if (ae <= row) {							\
			int ok;								\
											\
			o->ea.x = ax;							\
			ok = chain_advance(&o->ea, o, 1, row);				\
			ax = o->ea.x; as = o->ea.slope; ae = o->ea.row_end;		\
			if (!ok)							\
				break;							\
		}									\
		if (be <= row) {							\
			int ok;								\
											\
			o->eb.x = bx;							\
			ok = chain_advance(&o->eb, o, -1, row);				\
			bx = o->eb.x; bs = o->eb.slope; be = o->eb.row_end;		\
			if (!ok)							\
				break;							\
		}									\
		x0 = ((ax < bx ? ax : bx) + 32767) >> 16;				\
		x1 = ((ax < bx ? bx : ax) + 32767) >> 16;				\
		ax += as;								\
		bx += bs;								\
		if (x0 < xa) x0 = xa;							\
		if (x1 > xb) x1 = xb;							\
		if (x0 >= x1)								\
			continue;							\
		iw = (int32_t)(rI + (uint32_t)wdiw * (uint32_t)x0);			\
		if (pc && iw < 256)							\
			iw = 256;							\
		if (row + 1 < row_end) {						\
			LC_PREFETCH(cbase + (row + 1) * w + x0);			\
			if (pc)								\
				LC_PREFETCH(dbase + (row + 1) * w + x0);		\
		}									\
		U = (int32_t)(rU + (uint32_t)wdU * (uint32_t)x0);			\
		V = (int32_t)(rV + (uint32_t)wdV * (uint32_t)x0);			\
		cb = cbase + row * w;							\
		db = dbase + row * w;							\
		if (ROWS_SKIP_HIDDEN) {	/* every pixel fails the depth test: no span */	\
			const int32_t *dp = db + x0, *de = db + x1;			\
			int32_t t = iw;							\
											\
			while (dp < de && t < *dp)					\
				dp++, t += wdiw;					\
			if (dp == de)							\
				continue;						\
		}									\
		{									\
			const int px = x1 - x0;						\
			PROF_T(ts);							\
											\
			(void)px; (void)cb; (void)U; (void)V;				\
			LOOP							\
			PROF_SPAN_DONE(ts, px);						\
		}									\
	}										\
	o->row = (int16_t)row;								\
	o->rU = rU;									\
	o->rV = rV;									\
	o->rI = rI;									\
	o->ea.x = ax; o->ea.slope = as; o->ea.row_end = ae;				\
	o->eb.x = bx; o->eb.slope = bs; o->eb.row_end = be;				\
}

ROWS_WALK(rows_opaque_w, SPAN_TEXTURED_CONSTS, SPAN_TEXTURED_LOOP(0, SHADE_WHITE))
ROWS_WALK(rows_opaque_g, SPAN_TEXTURED_CONSTS, SPAN_TEXTURED_LOOP(0, SHADE_GREY))
ROWS_WALK(rows_opaque_c, SPAN_TEXTURED_CONSTS, SPAN_TEXTURED_LOOP(0, SHADE_COLOUR))
ROWS_WALK(rows_atest_w, SPAN_TEXTURED_CONSTS, SPAN_TEXTURED_LOOP(1, SHADE_WHITE))
ROWS_WALK(rows_atest_g, SPAN_TEXTURED_CONSTS, SPAN_TEXTURED_LOOP(1, SHADE_GREY))
ROWS_WALK(rows_atest_c, SPAN_TEXTURED_CONSTS, SPAN_TEXTURED_LOOP(1, SHADE_COLOUR))
ROWS_WALK(rows_depth, SPAN_DEPTH_CONSTS, SPAN_DEPTH_LOOP)
ROWS_WALK(rows_blend, SPAN_BLEND_CONSTS, SPAN_BLEND_LOOP)
#endif

/* What the 74Kc hands the SCPU (in memory both reach, physical addresses): a polygon from its
 * first SCPU row on, with the render state its span reads; or, n = 0, a clear of the SCPU's
 * rows (LC_RF_CLEAR_*, colour in col). */
struct lc_rec {
	struct prec p;
	uint32_t tex;			/* texture pixels */
	uint32_t col, grey;
	int16_t tex_w, tex_wmask, tex_hmask, athr;
	int16_t sc_x0, sc_x1;
	uint8_t span, flags;
	uint8_t pad[2];
};
#define LC_RF_DTEST	0x01
#define LC_RF_DWRITE	0x02
#define LC_RF_ATEST	0x04
#define LC_RF_ABLEND	0x08
#define LC_RF_CWRITE	0x10
#define LC_RF_TEX	0x20
#define LC_RF_CLEAR_COL	0x40
#define LC_RF_CLEAR_DEP	0x80

/* SCPU jobs (vfrt kernel numbers) */
enum { LC_JOB_BEGIN, LC_JOB_DRAW, LC_JOB_END };
#endif
