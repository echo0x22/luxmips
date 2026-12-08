// SPDX-License-Identifier: GPL-2.0-only
/* luxcube: the second CPU's half of split rendering (lc_gfx.c, section "Second CPU").
 *
 * Built twice from this file:
 * - with LC_SCPU_KERNEL: the vfrt kernels (luxcube-scpu.bin) for the D3100's second CPU, a 24KE
 *   that reports MIPS32 Release 1 and traps on R2 instructions: -march=4kc, freestanding, no
 *   libgcc (its objects are R2);
 * - without: into luxcube itself, to run the same jobs on the main CPU (LUXCUBE_SCPU=emu), so the
 *   record path is tested on the laptop.
 *
 * Jobs, in order: BEGIN (buffers, split; drop every cached line, so nothing stale is read), DRAW
 * (a chunk of records), END (write every dirty line back, so the main CPU sees the rows). The
 * main CPU writes records and texture copies back from its cache before handing them over. This
 * side only ever writes its own colour/depth rows (split .. height): records are copied to the
 * stack before use and every bound is checked, so no record can make it write elsewhere. */
#include <stdint.h>
#include "lc_spans_types.h"

#ifdef LC_SCPU_KERNEL
#include "vfrt_rt.h"
#define MEM(phys)		((void *)(0x80000000u | (uint32_t)(phys)))	/* KSEG0: cached */
#define DCACHE_INV(phys, len)	vfrt_dcache_inv(phys, len)
#define LC_PREFETCH(p)		__asm__ volatile("pref 0, 0(%0)" : : "r"(p))
/* Index_Writeback_Inv_D over the whole D-cache: 16 KiB, 2 ways x 512 sets x 16-byte lines
 * (Config1 0x00d96c9e) */
static void dcache_all(void)
{
	uint32_t a;

	for (a = 0x80000000u; a < 0x80000000u + 16384; a += 16)
		__asm__ volatile("cache 0x01, 0(%0)" : : "r"(a));
	__asm__ volatile("sync");
}
#else
static uint8_t *emu_base;
static uint32_t emu_phys;
#define MEM(phys)		((void *)(emu_base + (int32_t)((uint32_t)(phys) - emu_phys)))	/* row 0 may lie below */
#define DCACHE_INV(phys, len)	((void)0)
#define LC_PREFETCH(p)		((void)0)
static void dcache_all(void) { }
#endif

#define PROF_T(t)		((void)0)
#define PROF_SPAN_DONE(t, px)	((void)0)

/* the state the spans read (lc_gfx.c has the game's), set from each record */
static BitmapCol *cbuf;
static int32_t *dbuf;
static int fb_w;
static const BitmapCol *tex_px;
static int tex_w, tex_wmask, tex_hmask;
static PackedCol poly_col;
static cc_bool poly_tex;
static int32_t g_diw, g_dU, g_dV;
static int sc_x0, sc_x1;
static cc_bool gfx_depthTest, gfx_depthWrite, gfx_alphaTest, gfx_alphaBlend, col_write;

#include "lc_spans.h"

static int k_h, k_split, k_ok;
static uint32_t k_refused;		/* records/clears not drawn: write window not allowed */

/* The only memory this side may write (physical), fixed here so that no argument can move it:
 * the framebuffer's unused tail (smem 4 MiB at 0x04700000, the first 512 KiB can be on screen)
 * and the vfrt app area. Linux RAM ends at 0x04700000 (mem=71M). */
#define WR_FB_LO	0x04780000u
#define WR_FB_HI	0x04B00000u
#define WR_APP_LO	0x05300000u
#define WR_APP_HI	0x057FF000u

static int window_ok(uint32_t lo, uint32_t hi)
{
	return lo < hi && ((lo >= WR_FB_LO && hi <= WR_FB_HI) || (lo >= WR_APP_LO && hi <= WR_APP_HI));
}

/* a[0], a[1]: where row 0 of the colour / depth rows would be (physical; rows below the split
 * are never touched), a[2] = width | height << 16, a[3] = split row. Returns 1 if refused. */
uint32_t vfrt_cube_begin(const uint32_t *a)
{
	uint32_t w = a[2] & 0xffff, h = a[2] >> 16, split = a[3], first, end;

	dcache_all();
	k_ok = 0;
	k_refused = 0;	/* a fresh pass, including after an earlier game exited */
	if (!w || w > 2048 || h > 2048 || split >= h)
		return 1;
	first = split * w * 4;			/* at most 16 MiB: no wrap */
	end = h * w * 4;
	if (!window_ok(a[0] + first, a[0] + end) || !window_ok(a[1] + first, a[1] + end))
		return 1;
	cbuf = (BitmapCol *)MEM(a[0]);
	dbuf = (int32_t *)MEM(a[1]);
	fb_w = (int)w;
	k_h = (int)h;
	k_split = (int)split;
	k_ok = 1;
	return 0;
}

static void fill_rows(uint32_t *p, uint32_t v, int n)
{
	uint32_t *end = p + n;

	while (p < end)
		*p++ = v;
}

/* a[0] = first record (physical), a[1] = count */
uint32_t vfrt_cube_draw(const uint32_t *a)
{
	const struct lc_rec *r = (const struct lc_rec *)MEM(a[0]);
	uint32_t i, n = a[1];

	if (!k_ok) {
		k_refused += n;
		return 0;
	}
	DCACHE_INV(a[0], n * sizeof(struct lc_rec));
	for (i = 0; i < n; i++, r++) {
		struct prec o;
		uint8_t f = r->flags;

		if (!r->p.n) {
			if (f & LC_RF_CLEAR_COL)
				fill_rows((uint32_t *)cbuf + k_split * fb_w, r->col, (k_h - k_split) * fb_w);
			if (f & LC_RF_CLEAR_DEP)
				fill_rows((uint32_t *)dbuf + k_split * fb_w, 0, (k_h - k_split) * fb_w);
			continue;
		}
		if (r->span >= LC_NSPANS || r->p.n > MAX_POLY || r->p.n < 3 || r->p.row < k_split ||
		    r->p.top >= r->p.n || r->p.bot >= r->p.n || r->p.ea.idx >= r->p.n || r->p.eb.idx >= r->p.n)
			continue;		/* never draw outside our rows */
		o = r->p;
		tex_px = (const BitmapCol *)MEM(r->tex);
		tex_w = r->tex_w;
		tex_wmask = r->tex_wmask;
		tex_hmask = r->tex_hmask;
		poly_col = r->col;
		poly_grey = r->grey;
		poly_athr = r->athr;
		poly_tex = (f & LC_RF_TEX) != 0;
		sc_x0 = r->sc_x0 < 0 ? 0 : r->sc_x0;
		sc_x1 = r->sc_x1 > fb_w ? fb_w : r->sc_x1;
		gfx_depthTest = (f & LC_RF_DTEST) != 0;
		gfx_depthWrite = (f & LC_RF_DWRITE) != 0;
		gfx_alphaTest = (f & LC_RF_ATEST) != 0;
		gfx_alphaBlend = (f & LC_RF_ABLEND) != 0;
		col_write = (f & LC_RF_CWRITE) != 0;
		poly_rows(&o, k_h, lc_span_table[r->span]);
	}
	return n;
}

/* returns how many records were refused so far (0: every write stayed in the allowed memory) */
uint32_t vfrt_cube_end(const uint32_t *a)
{
	(void)a;
	dcache_all();
	return k_refused;
}

#ifdef LC_SCPU_KERNEL
uint32_t vfrt_cube_hello(const uint32_t *a) { (void)a; return VFRT_CUBE_ABI; }
#ifndef LC_SCPU_RESIDENT
const vfrt_kernel_t vfrt_kernels[] = { vfrt_cube_begin, vfrt_cube_draw, vfrt_cube_end };	/* LC_JOB_* */
const uint32_t vfrt_nkernels = sizeof(vfrt_kernels) / sizeof(vfrt_kernels[0]);
#endif
#else
uint32_t lc_scpu_emu(uint32_t fn, const uint32_t *a, uint8_t *base, uint32_t phys);
uint32_t lc_scpu_emu(uint32_t fn, const uint32_t *a, uint8_t *base, uint32_t phys)
{
	emu_base = base;
	emu_phys = phys;
	return fn == LC_JOB_BEGIN ? vfrt_cube_begin(a) : fn == LC_JOB_DRAW ? vfrt_cube_draw(a) : vfrt_cube_end(a);
}
#endif
