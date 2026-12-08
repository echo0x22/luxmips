/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMenu display internals shared by disp_dev.c and disp_sim.c */
#ifndef LM_DISP_H
#define LM_DISP_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "lm.h"

/* Video plane memory: physical 0x04B00000-0x04C7FFFF (1.5 MiB, outside the framebuffer).
 * Coefficient table at +0, then 640x360 frames (tiled Y + tiled CbCr) for page flipping: three
 * in rotation, and a fourth that joins them only while the second CPU writes drift pages (the
 * page it is busy with is not available, and the menu must always find a free one). */
#define PLANE_PAGES 4
#define PLANE_CPU_PAGES 3
#define PLANE_PHYS	0x04B00000u
#define PLANE_LEN	0x00180000u
#define PLANE_YSZ	(40u * 512 * 12)		/* vp_plane_size(640, 360) */
#define PLANE_CSZ	(40u * 512 * 6)		/* vp_plane_size(640, 180) */
#define PLANE_Y(k)	(0x1000u + (k) * (PLANE_YSZ + PLANE_CSZ))
#define PLANE_C(k)	(PLANE_Y(k) + PLANE_YSZ)

_Static_assert(PLANE_C(PLANE_PAGES - 1) + PLANE_CSZ <= PLANE_LEN, "video pages fit their reservation");

extern long fb_bytes, plane_bytes;
void disp_common_init(void);
void present_rects_list(uint32_t *fb, const rect *D, int n, size_t *lo, size_t *hi);
void present_rects(uint32_t *fb, size_t *lo, size_t *hi);
void present_cleared(void);
void present_boot_overlay(uint32_t *fb, int alpha, int force, size_t *lo, size_t *hi);
void plane_put_y(uint8_t *yp, int r, int mb0, int mb1, const uint8_t *src);
void plane_put_c(uint8_t *cp, int r, int mb0, int mb1, const uint8_t *u, const uint8_t *v);
void plane_untile(const uint8_t *yp, const uint8_t *cp, uint8_t *y, uint8_t *u, uint8_t *v);

/* 4 pixels at once: o = s (+/-) ((f + d) >> 3), saturating (DSP ASE rev 2 on
 * the 74Kc) */
#if defined(__mips_dsp)
typedef signed char v4i8 __attribute__((vector_size(4)));
static inline uint32_t qb(v4i8 v) {
  uint32_t r;
  memcpy(&r, &v, 4);
  return r;
}
static inline v4i8 vq(uint32_t r) {
  v4i8 v;
  memcpy(&v, &r, 4);
  return v;
}
static inline uint32_t add_field(uint32_t s, uint32_t f, uint32_t d) {
  return qb(__builtin_mips_addu_s_qb(
      vq(s),
      __builtin_mips_shrl_qb(__builtin_mips_addu_s_qb(vq(f), vq(d)), 3)));
}
static inline uint32_t sub_field(uint32_t s, uint32_t f, uint32_t d) {
  return qb(__builtin_mips_subu_s_qb(
      vq(s),
      __builtin_mips_shrl_qb(__builtin_mips_addu_s_qb(vq(f), vq(d)), 3)));
}
#else
static inline uint32_t bytewise(uint32_t s, uint32_t f, uint32_t d, int sign) {
  uint32_t r = 0;
  int i;

  for (i = 0; i < 32; i += 8) {
    int a = (int)(f >> i & 255) + (int)(d >> i & 255), v;

    v = (int)(s >> i & 255) + sign * ((a > 255 ? 255 : a) >> 3);
    r |= (uint32_t)(v < 0 ? 0 : v > 255 ? 255 : v) << i;
  }
  return r;
}
static inline uint32_t add_field(uint32_t s, uint32_t f, uint32_t d) {
  return bytewise(s, f, d, 1);
}
static inline uint32_t sub_field(uint32_t s, uint32_t f, uint32_t d) {
  return bytewise(s, f, d, -1);
}
#endif

/* The drift at rest (soft.c's plane_out): a row of the shown frame with the light added on the
 * way into the page, out = add_field(s, f, d) (chroma: sub_field(add_field(s, fp, d), fn, d)),
 * no row buffer in between. f, s: the whole row (word-aligned), macroblocks [mb0, mb1) are
 * written. soft.c declares disp_*_drift weak: a display without them (sim/test_soft_pages.c)
 * gets finished rows through disp_plane_y/c as before. */
void plane_put_y_drift(uint8_t *yp, int r, int mb0, int mb1, const uint8_t *src, const uint32_t *f, uint32_t d);
void plane_put_c_drift(uint8_t *cp, int r, int mb0, int mb1, const uint8_t *u, const uint8_t *v,
		       const uint32_t *const f[4], uint32_t d);
void disp_plane_y_drift(int k, int r, int mb0, int mb1, const uint8_t *src, const uint32_t *f, uint32_t d);
void disp_plane_c_drift(int k, int r, int mb0, int mb1, const uint8_t *u, const uint8_t *v,
			const uint32_t *const f[4], uint32_t d);

/* The second CPU (vfrt, kernels_menu.c: vfrt_menu_drift) as the writer of whole drift pages at
 * rest; soft.c's scpu_*() use it and fall back to the 74Kc whenever one of these says no.
 *   open   0: the kernel is there and the lease is ours; *base, *light = the shared picture and
 *          table buffers (uncached). -1: not now (no firmware, another client has the second
 *          CPU, an app has the screen, fewer than three plane pages).
 *   start  queue the jobs that write page k (from disp_plane_begin()) from base + light; 0 = ok.
 *          Page k stays out of disp_plane_begin() until poll says it is finished.
 *   poll   1: page written; 0: still at it; -1: no page will come (not open, or no answer in
 *          250 ms: then the second CPU is left alone for a while). */
struct vfrt_menu_light;
int disp_scpu_open(uint8_t **base, struct vfrt_menu_light **light);
int disp_scpu_start(int k);
int disp_scpu_poll(void);
#endif
