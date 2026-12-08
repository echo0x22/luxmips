/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMenu soft layer: glows, the spectrum fan, halos (design section 2, "soft
 * below").
 *
 * The soft picture is a 640x360 YCbCr 4:2:0 frame built from a pre-rendered
 * still plus small additive patches. Plane path: the frame goes to the video
 * plane (disp_plane_write), which the display engine scales to 1280x720 under
 * the graphics layer; a change may cross-fade in a few steps. Graphics-only
 * path: the frame is scaled and converted here (integers, ordered dither)
 * whenever a dirty rectangle of the graphics layer is erased, and a change of
 * the soft frame turns the rows that differ into dirty rectangles. */
#include "disp.h"
#include "lm.h"
#include "vfrt_menu.h" /* clean_dev/linux_modern/vfrt: the drift on the second CPU */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define YS (PW * PH)
#define CS (PW * PH / 4)

static uint8_t *ty, *tu, *tv; /* target: being built */
static uint8_t *sy, *su, *sv; /* shown */
static uint8_t *fy, *fu, *fv; /* cross-fade start */
static const struct still *key_still;
static struct {
  const struct patch *p;
  int cx, cy;
} kp[4], shown_kp[4];
static int nkp, shown_nkp, forced = 1;
static const struct still *shown_still;
static void plane_out(void);
static void scpu_settle(int flip);
static int plane_retry, drift_hold, settle_full, drift_want, half_base_valid;
static int small_pages; /* the last plane write was a reduced page */
/* counts the changes of the shown frame, and of what the full-size pages are
 * good for (a page the second CPU was given for an older count is thrown away) */
static uint32_t shown_gen = 1;

/* What each of the plane buffers still lacks of the shown frame (+ drift): per
 * row a span of macroblocks [lo, hi) (16 picture px each; chroma rows 8 Cb + 8
 * Cr). Changes of the shown frame mark every buffer; a plane update writes only
 * its buffer's spans. */
#define NMB (PW / 16)
static uint8_t need_y[PLANE_PAGES][PH][2], need_c[PLANE_PAGES][PH / 2][2];
static uint32_t buf_drift[PLANE_PAGES] = {
    [0 ... PLANE_PAGES - 1] =
        UINT32_MAX}; /* drift time each buffer was written with */

static void need_y_span(int r, int x0,
                        int x1) /* picture bytes [x0, x1) of row r */
{
  int k, a = x0 / 16, b = (x1 + 15) / 16;

  shown_gen++;
  for (k = 0; k < PLANE_PAGES; k++) {
    if (need_y[k][r][1] <= need_y[k][r][0]) {
      need_y[k][r][0] = (uint8_t)a;
      need_y[k][r][1] = (uint8_t)b;
      continue;
    }
    if (a < need_y[k][r][0])
      need_y[k][r][0] = (uint8_t)a;
    if (b > need_y[k][r][1])
      need_y[k][r][1] = (uint8_t)b;
  }
}

static void need_c_span(int r, int x0,
                        int x1) /* chroma bytes [x0, x1) of chroma row r */
{
  int k, a = x0 / 8, b = (x1 + 7) / 8;

  shown_gen++;
  for (k = 0; k < PLANE_PAGES; k++) {
    if (need_c[k][r][1] <= need_c[k][r][0]) {
      need_c[k][r][0] = (uint8_t)a;
      need_c[k][r][1] = (uint8_t)b;
      continue;
    }
    if (a < need_c[k][r][0])
      need_c[k][r][0] = (uint8_t)a;
    if (b > need_c[k][r][1])
      need_c[k][r][1] = (uint8_t)b;
  }
}

static void need_buf_all(int k) {
  int r;

  for (r = 0; r < PH; r++) {
    need_y[k][r][0] = 0;
    need_y[k][r][1] = NMB;
  }
  for (r = 0; r < PH / 2; r++) {
    need_c[k][r][0] = 0;
    need_c[k][r][1] = NMB;
  }
}

static void need_all(void) {
  shown_gen++;
  for (int k = 0; k < PLANE_PAGES; k++)
    need_buf_all(k);
}

void soft_init(void) {
  ty = calloc(YS, 1);
  tu = calloc(CS, 1);
  tv = calloc(CS, 1);
  sy = calloc(YS, 1);
  su = calloc(CS, 1);
  sv = calloc(CS, 1);
  fy = calloc(YS, 1);
  fu = calloc(CS, 1);
  fv = calloc(CS, 1);
  if (!ty || !tu || !tv || !sy || !su || !sv || !fy || !fu || !fv) {
    fprintf(stderr, "luxmenu: out of memory\n");
    exit(1);
  }
  memset(sy, 16, YS);
  memset(su, 128, CS);
  memset(sv, 128, CS);
}

const uint8_t *soft_frame_y(void) { return sy; }
const uint8_t *soft_frame_u(void) { return su; }
const uint8_t *soft_frame_v(void) { return sv; }
static int scpu_base_ok;
void soft_force(void) {
  forced = 1;
  scpu_base_ok = 0; /* (an app had the second CPU and the shared buffers) */
}

/* The picture already on the plane (the loader's, at boot) becomes the shown
 * one: the first change dissolves from it instead of starting from black. */
static int inherited;

void soft_inherit(const uint8_t *yp, const uint8_t *cp) {
  plane_untile(yp, cp, sy, su, sv);
  half_base_valid = 0;
  inherited = 1;
}

/* Without a recognized loader frame, Home starts with its own complete
 * background. */
void soft_start_from(const char *still) {
  const struct still *st = still_get(still);
  const uint8_t *y, *u, *v;

  if (inherited || !st || still_planes(st, &y, &u, &v))
    return;
  memcpy(sy, y, YS);
  memcpy(su, u, CS);
  memcpy(sv, v, CS);
  half_base_valid = 0;
}

/* Start from the dark corner background of `still` for the full 60 Hz boot
 * intro wipe. */
void soft_start_bg(const char *still) {
  const struct still *st = still_get(still);
  const uint8_t *y, *u, *v;

  if (!st || still_planes(st, &y, &u, &v))
    return;
  inherited = 0;
  memset(sy, y[0], YS);
  memset(su, u[0], CS);
  memset(sv, v[0], CS);
  half_base_valid = 0;
}

void soft_set(const char *name) {
  key_still = still_get(name);
  nkp = 0;
}

void soft_add_patch(const char *name, int cx, int cy) {
  const struct patch *p = patch_get(name);

  if (p && nkp < 4) {
    kp[nkp].p = p;
    kp[nkp].cx = cx;
    kp[nkp].cy = cy;
    nkp++;
  }
}

static void build_target(void) {
  int i, x, y;
  const uint8_t *py, *pu, *pv;

  if (key_still && !still_planes(key_still, &py, &pu, &pv)) {
    memcpy(ty, py, YS);
    memcpy(tu, pu, CS);
    memcpy(tv, pv, CS);
  } else {
    memset(ty, 16, YS);
    memset(tu, 128, CS);
    memset(tv, 128, CS);
  }
  for (i = 0; i < nkp; i++) {
    const struct patch *p = kp[i].p;
    int x0 = (kp[i].cx - p->cx) & ~1, y0 = (kp[i].cy - p->cy) & ~1;

    for (y = 0; y < p->h; y++)
      for (x = 0; x < p->w; x++) {
        int X = x0 + x, Y = y0 + y, v;

        if (X < 0 || Y < 0 || X >= PW || Y >= PH)
          continue;
        v = ty[Y * PW + X] + p->dy[y * p->w + x];
        ty[Y * PW + X] = (uint8_t)(v < 16 ? 16 : v > 235 ? 235 : v);
      }
    for (y = 0; y < p->h / 2; y++)
      for (x = 0; x < p->w / 2; x++) {
        int X = x0 / 2 + x, Y = y0 / 2 + y, v, w;

        if (X < 0 || Y < 0 || X >= PW / 2 || Y >= PH / 2)
          continue;
        v = tu[Y * PW / 2 + X] + p->du[y * (p->w / 2) + x];
        w = tv[Y * PW / 2 + X] + p->dv[y * (p->w / 2) + x];
        tu[Y * PW / 2 + X] = (uint8_t)(v < 16 ? 16 : v > 240 ? 240 : v);
        tv[Y * PW / 2 + X] = (uint8_t)(w < 16 ? 16 : w > 240 ? 240 : w);
      }
  }
}

/* graphics-only path: rows where shown and target differ -> dirty bands of 16
 * screen rows */
static void diff_bands(void) {
  int bx0[SH / 16], bx1[SH / 16], r, b;

  for (b = 0; b < SH / 16; b++) {
    bx0[b] = SW;
    bx1[b] = 0;
  }
#define MARK(ya, yb, xa, xb)                                                   \
  do {                                                                         \
    int _y;                                                                    \
    for (_y = (ya) < 0 ? 0 : (ya); _y < (yb) && _y < SH;                       \
         _y += 16 - (_y & 15)) {                                               \
      if ((xa) < bx0[_y >> 4])                                                 \
        bx0[_y >> 4] = (xa);                                                   \
      if ((xb) > bx1[_y >> 4])                                                 \
        bx1[_y >> 4] = (xb);                                                   \
    }                                                                          \
  } while (0)
  for (r = 0; r < PH; r++) {
    const uint8_t *a = sy + r * PW, *c = ty + r * PW;
    int x0 = 0, x1 = PW - 1;

    if (!memcmp(a, c, PW))
      continue;
    while (a[x0] == c[x0])
      x0++;
    while (a[x1] == c[x1])
      x1--;
    MARK(2 * r - 1, 2 * r + 3, 2 * x0 - 2, 2 * x1 + 4);
  }
  for (r = 0; r < PH / 2; r++) {
    const uint8_t *a = su + r * PW / 2, *c = tu + r * PW / 2,
                  *d = sv + r * PW / 2, *e = tv + r * PW / 2;
    int x0 = PW / 2, x1 = -1, x;

    if (!memcmp(a, c, PW / 2) && !memcmp(d, e, PW / 2))
      continue;
    for (x = 0; x < PW / 2; x++)
      if (a[x] != c[x] || d[x] != e[x]) {
        if (x < x0)
          x0 = x;
        x1 = x;
      }
    MARK(4 * r - 3, 4 * r + 7, 4 * x0 - 4, 4 * x1 + 8);
  }
#undef MARK
  for (b = 0; b < SH / 16; b++)
    if (bx1[b] > bx0[b])
      dirty_add(bx0[b], b * 16, bx1[b], b * 16 + 16);
}

/* ---------------------------------------------------------------- cross-fades
 * Time-based (smoothstep over fade_ms, evaluated at every frame, 60 Hz), and
 * only where the two pictures differ: the rows and spans are found once when
 * the fade starts. */
static int16_t span_y[PH][2], span_c[PH / 2][2];
static uint32_t fade_t0;
static int fade_ms, fading, compact_fade;
static int fold_phase = -1, fold_small;
static uint8_t small_y[YS / 4] __attribute__((aligned(4)));
static uint8_t small_u[CS / 4] __attribute__((aligned(4)));
static uint8_t small_v[CS / 4] __attribute__((aligned(4)));
/* Packed fade endpoints fit in 169 KiB. A reversal materializes the current
 * full-size plate once, before either of its source images is replaced. */
struct fade_grid {
  uint8_t y[YS / 4], u[CS / 4], v[CS / 4];
} __attribute__((aligned(4)));
static struct fade_grid fade_start, fade_end, half_base;
static int compact_weight = -1;
static uint32_t fade_t0_us;
static int wipe_set = -1, wipe_x0, wipe_x1, wiping;
static void half_sample(uint8_t *out, const uint8_t *src, int w, int h);
static void quarter_sample(uint8_t *out, const uint8_t *src, int w, int h);
static void drift_half_out(int use_drift);

/* The next soft_commit() reveals the new picture left to right, its edge
 * running from plane column x0 to x1 (the boot intro's spectrum). */
void soft_wipe(int x0, int x1) {
  wipe_set = 1;
  wipe_x0 = x0;
  wipe_x1 = x1;
}

#define WIPE_RAMP 45 /* plane px of soft edge (90 picture px) */
static int wipe_done;

static void blend_wipe(int edge, int parity) {
  static uint16_t wy[PW];
  int r, x, b0 = wipe_done - WIPE_RAMP, b1 = edge;

  half_base_valid = 0;
  for (x = 0; x < PW; x++) {
    int w = (edge - x) * 256 / WIPE_RAMP;
    wy[x] = (uint16_t)(w < 0 ? 0 : w > 256 ? 256 : w);
  }
  if (b0 < 0)
    b0 = 0;
  if (b1 > PW)
    b1 = PW;
  for (r = 0; r < PH; r++)
    if (span_y[r][1] && (parity < 0 || (r & 1) == parity)) {
      uint8_t *o = sy + r * PW;
      const uint8_t *f = fy + r * PW, *t = ty + r * PW;
      int x0 = span_y[r][0] > b0 ? span_y[r][0] : b0,
          x1 = span_y[r][1] < b1 ? span_y[r][1] : b1;

      if (x1 <= x0)
        continue;
      for (x = x0; x < x1; x++)
        o[x] = (uint8_t)(f[x] + (((t[x] - f[x]) * wy[x] + 128) >> 8));
      need_y_span(r, x0, x1);
    }
  for (r = 0; r < PH / 2; r++)
    if (span_c[r][1] && (parity < 0 || (r & 1) == parity)) {
      int x0 = span_c[r][0] > b0 / 2 ? span_c[r][0] : b0 / 2,
          x1 = span_c[r][1] < (b1 + 1) / 2 ? span_c[r][1] : (b1 + 1) / 2;

      if (x1 <= x0)
        continue;
      for (x = x0; x < x1; x++) {
        int i = r * PW / 2 + x, w = wy[2 * x];

        su[i] = (uint8_t)(fu[i] + (((tu[i] - fu[i]) * w + 128) >> 8));
        sv[i] = (uint8_t)(fv[i] + (((tv[i] - fv[i]) * w + 128) >> 8));
      }
      need_c_span(r, x0, x1);
    }
  wipe_done = edge - WIPE_RAMP > wipe_done ? edge - WIPE_RAMP : wipe_done;
}

static void fade_words(uint8_t *out, const uint8_t *a, const uint8_t *b,
                       size_t n, unsigned w) {
  const uint32_t *left = (const uint32_t *)a, *right = (const uint32_t *)b;
  uint32_t *d = (uint32_t *)out, mask = 0x00ff00ff, k = 256 - w;
  for (size_t i = 0; i < n / 4; i++) {
    uint32_t l = left[i], r = right[i];
    uint32_t even = (l & mask) * k + (r & mask) * w + 0x00800080;
    uint32_t odd = ((l >> 8) & mask) * k + ((r >> 8) & mask) * w + 0x00800080;
    d[i] = ((even >> 8) & mask) | (odd & ~mask);
  }
}

static void light_small_fold(int shift);
static const struct still *fold_home;

static void find_spans(void) {
  int r, x0, x1;

  for (r = 0; r < PH; r++) {
    const uint8_t *a = fy + r * PW, *c = ty + r * PW;

    span_y[r][0] = span_y[r][1] = 0;
    if (!memcmp(a, c, PW))
      continue;
    for (x0 = 0; a[x0] == c[x0]; x0++)
      ;
    for (x1 = PW - 1; a[x1] == c[x1]; x1--)
      ;
    span_y[r][0] = (int16_t)x0;
    span_y[r][1] = (int16_t)(x1 + 1);
  }
  for (r = 0; r < PH / 2; r++) {
    const uint8_t *a = fu + r * PW / 2, *c = tu + r * PW / 2,
                  *d = fv + r * PW / 2, *e = tv + r * PW / 2;

    span_c[r][0] = span_c[r][1] = 0;
    if (!memcmp(a, c, PW / 2) && !memcmp(d, e, PW / 2))
      continue;
    for (x0 = 0; a[x0] == c[x0] && d[x0] == e[x0]; x0++)
      ;
    for (x1 = PW / 2 - 1; a[x1] == c[x1] && d[x1] == e[x1]; x1--)
      ;
    span_c[r][0] = (int16_t)x0;
    span_c[r][1] = (int16_t)(x1 + 1);
  }
}

static inline void blend_span(uint8_t *o, const uint8_t *f, const uint8_t *t,
                              int x0, int x1, int w) {
  int a = x0 & ~3, b = (x1 + 3) & ~3;

  if (b > a)
    fade_words(o + a, f + a, t + a, (size_t)(b - a), (unsigned)w);
}

/* shown = from + (target - from) * w / 256 on the spans; parity 0/1: even/odd
 * rows only, -1: all (a dissolve step is spread over two frames, rows
 * interleaved: every frame stays short, and the scaler's vertical filter hides
 * the half-step difference between neighbouring rows) */
static void blend_into_shown(int w, int parity) {
  int r;

  half_base_valid = 0;
  for (r = 0; r < PH; r++)
    if (span_y[r][1] && (parity < 0 || (r & 1) == parity)) {
      blend_span(sy + r * PW, fy + r * PW, ty + r * PW, span_y[r][0],
                 span_y[r][1], w);
      need_y_span(r, span_y[r][0], span_y[r][1]);
    }
  for (r = 0; r < PH / 2; r++)
    if (span_c[r][1] && (parity < 0 || (r & 1) == parity)) {
      blend_span(su + r * PW / 2, fu + r * PW / 2, tu + r * PW / 2,
                 span_c[r][0], span_c[r][1], w);
      blend_span(sv + r * PW / 2, fv + r * PW / 2, tv + r * PW / 2,
                 span_c[r][0], span_c[r][1], w);
      need_c_span(r, span_c[r][0], span_c[r][1]);
    }
}

/* one set of rows in four: r % 4 == set */
static void blend_into_shown4(int w, int set) {
  int r;

  half_base_valid = 0;
  for (r = set; r < PH; r += 4)
    if (span_y[r][1]) {
      blend_span(sy + r * PW, fy + r * PW, ty + r * PW, span_y[r][0],
                 span_y[r][1], w);
      need_y_span(r, span_y[r][0], span_y[r][1]);
    }
  for (r = set; r < PH / 2; r += 4)
    if (span_c[r][1]) {
      blend_span(su + r * PW / 2, fu + r * PW / 2, tu + r * PW / 2,
                 span_c[r][0], span_c[r][1], w);
      blend_span(sv + r * PW / 2, fv + r * PW / 2, tv + r * PW / 2,
                 span_c[r][0], span_c[r][1], w);
      need_c_span(r, span_c[r][0], span_c[r][1]);
    }
}

/* Make the target the shown picture, cross-fading over `ms` after `delay` ms
 * (plane path; ms 0 = at once). Returns 1 when something changed. */
int soft_commit(int ms, int delay) {
  int same = (fold_phase < 0 || settle_full) && !forced &&
             key_still == shown_still && nkp == shown_nkp &&
             !memcmp(kp, shown_kp, sizeof(kp[0]) * nkp);

	if (same) {
		wipe_set = -1;
		return 0;
	}
	int was_fold = fold_phase >= 0;
	int from_boot = forced || inherited || !shown_still || !strcmp(shown_still->name, "intro");
	if (fading && compact_weight >= 0) {
		fade_words(sy, fy, ty, YS, compact_weight);
		fade_words(su, fu, tu, CS, compact_weight);
		fade_words(sv, fv, tv, CS, compact_weight);
		half_base_valid = 0;
		need_all();				/* (the reduced write may not have come yet) */
	}
	compact_weight = -1;
	fold_phase = -1;
	settle_full = 0;
	half_base_valid = 0;
	build_target();
	shown_still = key_still;
	shown_nkp = nkp;
	memcpy(shown_kp, kp, sizeof(kp));
	if (!gfx_plane) {
		if (forced) dirty_all(); else diff_bands();
		memcpy(sy, ty, YS); memcpy(su, tu, CS); memcpy(sv, tv, CS);
		half_base_valid = 0;
		forced = 0;
		wipe_set = -1;
		return 1;
	}
	if (forced && ms > 0 && (inherited || wipe_set > 0)) {
		need_all();				/* shown (black, or the loader's picture) */
		plane_out();
		forced = 0;
	}
	inherited = 0;
	if (ms > 0 && !forced && !was_fold) {			/* from = what is on the plane now (maybe mid-fade) */
		memcpy(fy, sy, YS); memcpy(fu, su, CS); memcpy(fv, sv, CS);
		fade_t0 = now_ms() + (uint32_t)delay;	/* the first step comes with a later frame */
		fade_t0_us = frame_us() + (uint32_t)delay * 1000u;
		fade_ms = ms;
		wiping = wipe_set > 0;
		wipe_set = -1;
		wipe_done = wipe_x0 - WIPE_RAMP;
		compact_fade = !wiping && (!delay || drift_want == DRIFT_SETTINGS) && ms <= 400 && !from_boot && shown_still && strcmp(shown_still->name, "intro");
		if (compact_fade && disp_fold_supported()) {
			half_sample(fade_start.y, fy, PW, PH);
			half_sample(fade_start.u, fu, PW / 2, PH / 2);
			half_sample(fade_start.v, fv, PW / 2, PH / 2);
			half_sample(fade_end.y, ty, PW, PH);
			half_sample(fade_end.u, tu, PW / 2, PH / 2);
			half_sample(fade_end.v, tv, PW / 2, PH / 2);
			compact_weight = 0;
		} else {
			find_spans();
		}
		fading = 1;
		return 1;
	}
	fading = 0;
	wiping = 0;
	wipe_set = -1;
	memcpy(sy, ty, YS); memcpy(su, tu, CS); memcpy(sv, tv, CS);
	half_base_valid = 0;
	need_all();
	plane_out();
	forced = 0;
	return 1;
}

/* Align the glow baked into both stills with the moving crisp lens.
 * Fixed-point 12.4 coordinates (1/16 plane px) keep the piecewise knots
 * continuous as the lens moves by sub-pixel increments, eliminating staircase
 * shimmer on the fan and glow. */
static void fold_span_fp(uint16_t *map, int x0, int x1, int d0_16, int d1_16,
                         int s0_16, int s1_16, int max16) {
  int span = d1_16 - d0_16;
  if (x0 >= x1 || span <= 0)
    return;
  int64_t step = ((int64_t)(s1_16 - s0_16) << 16) / span;
  int64_t pos = ((int64_t)s0_16 << 16) +
                ((int64_t)(x0 * 16 - d0_16) * (s1_16 - s0_16) << 16) / span +
                32768;
  for (int x = x0; x < x1; x++, pos += step * 16) {
    int s = (int)(pos >> 16);
    if (s < 0)
      s = 0;
    else if (s > max16)
      s = max16;
    map[x] = (uint16_t)s;
  }
}

static void fold_axis_fp(uint16_t *map, int extent, int center16, int radius16,
                         int old16, int old_radius16) {
  int max16 = (extent - 1) * 16;
  int lo = (center16 - radius16 + 15) >> 4;
  int hi = (center16 + radius16 + 15) >> 4;
  if (lo < 0)
    lo = 0;
  if (lo > extent)
    lo = extent;
  if (hi < lo)
    hi = lo;
  if (hi > extent)
    hi = extent;
  fold_span_fp(map, 0, lo, 0, center16 - radius16, 0, old16 - old_radius16,
               max16);
  fold_span_fp(map, lo, hi, center16 - radius16, center16 + radius16,
               old16 - old_radius16, old16 + old_radius16, max16);
  fold_span_fp(map, hi, extent, center16 + radius16, extent * 16,
               old16 + old_radius16, extent * 16, max16);
}

static int smooth4096_soft(int t) {
  return (int)(((int64_t)t * t * (12288 - 2 * t)) >> 24);
}

static inline int sample_bilin(const uint8_t *r0, const uint8_t *r1, int x16,
                               int fy, int maxx) {
  int ix = x16 >> 4, fx = x16 & 15;
  int jx = ix < maxx ? ix + 1 : ix;
  int top = (r0[ix] << 4) + (r0[jx] - r0[ix]) * fx;
  int bot = (r1[ix] << 4) + (r1[jx] - r1[ix]) * fx;
  return ((top << 4) + (bot - top) * fy + 128) >> 8;
}

static inline uint8_t fold_mix12(int a, int b, int phase) {
  return (uint8_t)(a + (((b - a) * phase + 2048) >> 12));
}

/* L1-cache-resident 160x90 / 80x45 source grids (22 KiB each, +1 guard row
 * for branch-free vertical bilinear sampling) used by the hardware small=2
 * prism morph. Matches quarter_sample() (rows 4*q+3, cols 4*x) bit-for-bit. */
struct quarter_grid {
  uint8_t y[(PW / 4) * (PH / 4 + 1)];
  uint8_t u[(PW / 8) * (PH / 8 + 1)];
  uint8_t v[(PW / 8) * (PH / 8 + 1)];
};
static struct quarter_grid fold_qa, fold_qb;
static const struct still *fold_qa_still, *fold_qb_still;

static void quarter_grid_fill(struct quarter_grid *g, const uint8_t *y,
                              const uint8_t *u, const uint8_t *v) {
  const int qw = PW / 4, qh = PH / 4, cw = PW / 8, ch = PH / 8;
  quarter_sample(g->y, y, PW, PH);
  memcpy(g->y + qh * qw, g->y + (qh - 1) * qw, qw);
  quarter_sample(g->u, u, PW / 2, PH / 2);
  memcpy(g->u + ch * cw, g->u + (ch - 1) * cw, cw);
  quarter_sample(g->v, v, PW / 2, PH / 2);
  memcpy(g->v + ch * cw, g->v + (ch - 1) * cw, cw);
}

/* Column-major L1-resident bilinear warp on 160x90 (sub=0) or 80x45 (sub=1)
 * quarter grids. Active 32-col vertical strips of a+b+out total ~8.4 KiB
 * (< 32 KiB 74Kc L1D), running all three planes in ~1.5 ms on hardware. */
static void fold_plane_q(uint8_t *out, const uint8_t *a, const uint8_t *b,
                         const uint16_t *ax, const uint16_t *bx,
                         const int32_t *y0a, const int32_t *dya,
                         const int32_t *y0b, const int32_t *dyb,
                         int sub, int blend) {
  const int out_w = (PW >> 2) >> sub, out_h = (PH >> 2) >> sub;
  const int maxx = out_w - 1, maxy16 = (out_h - 1) * 16;

  if (blend <= 0) {
    for (int x = 0; x < out_w; x++) {
      int col = x << sub;
      int xa = ax[x] >> 2;
      int ixa = xa >> 4, fxa = xa & 15;
      if (ixa >= maxx) { ixa = maxx; fxa = 0; }
      const uint8_t *c0 = a + ixa, *c1 = c0 + (ixa < maxx ? 1 : 0);
      int32_t ca = (y0a[col] >> sub) + dya[col] * 3 - 12288;
      int32_t sa = dya[col] << 2;
      uint8_t *dst = out + x;
      for (int r = 0; r < out_h; r++, dst += out_w) {
        int pa = ca >> 10;
        ca += sa;
        if (pa < 0) pa = 0;
        else if (pa > maxy16) pa = maxy16;
        int off = (pa >> 4) * out_w, fy = pa & 15;
        int top = (c0[off] << 4) + (c1[off] - c0[off]) * fxa;
        int off2 = off + out_w;
        int bot = (c0[off2] << 4) + (c1[off2] - c0[off2]) * fxa;
        *dst = (uint8_t)(((top << 4) + (bot - top) * fy + 128) >> 8);
      }
    }
  } else if (blend >= 4096) {
    for (int x = 0; x < out_w; x++) {
      int col = x << sub;
      int xb = bx[x] >> 2;
      int ixb = xb >> 4, fxb = xb & 15;
      if (ixb >= maxx) { ixb = maxx; fxb = 0; }
      const uint8_t *c0 = b + ixb, *c1 = c0 + (ixb < maxx ? 1 : 0);
      int32_t cb = (y0b[col] >> sub) + dyb[col] * 3 - 12288;
      int32_t sb = dyb[col] << 2;
      uint8_t *dst = out + x;
      for (int r = 0; r < out_h; r++, dst += out_w) {
        int pb = cb >> 10;
        cb += sb;
        if (pb < 0) pb = 0;
        else if (pb > maxy16) pb = maxy16;
        int off = (pb >> 4) * out_w, fy = pb & 15;
        int top = (c0[off] << 4) + (c1[off] - c0[off]) * fxb;
        int off2 = off + out_w;
        int bot = (c0[off2] << 4) + (c1[off2] - c0[off2]) * fxb;
        *dst = (uint8_t)(((top << 4) + (bot - top) * fy + 128) >> 8);
      }
    }
  } else {
    for (int x = 0; x < out_w; x++) {
      int col = x << sub;
      int xa = ax[x] >> 2, xb = bx[x] >> 2;
      int ixa = xa >> 4, fxa = xa & 15;
      int ixb = xb >> 4, fxb = xb & 15;
      if (ixa >= maxx) { ixa = maxx; fxa = 0; }
      if (ixb >= maxx) { ixb = maxx; fxb = 0; }
      const uint8_t *a0 = a + ixa, *a1 = a0 + (ixa < maxx ? 1 : 0);
      const uint8_t *b0 = b + ixb, *b1 = b0 + (ixb < maxx ? 1 : 0);
      int32_t ca = (y0a[col] >> sub) + dya[col] * 3 - 12288, sa = dya[col] << 2;
      int32_t cb = (y0b[col] >> sub) + dyb[col] * 3 - 12288, sb = dyb[col] << 2;
      uint8_t *dst = out + x;
      for (int r = 0; r < out_h; r++, dst += out_w) {
        int pa = ca >> 10, pb = cb >> 10;
        ca += sa;
        cb += sb;
        if (pa < 0) pa = 0;
        else if (pa > maxy16) pa = maxy16;
        if (pb < 0) pb = 0;
        else if (pb > maxy16) pb = maxy16;
        int offa = (pa >> 4) * out_w, fya = pa & 15;
        int topa = (a0[offa] << 4) + (a1[offa] - a0[offa]) * fxa;
        int offa2 = offa + out_w;
        int bota = (a0[offa2] << 4) + (a1[offa2] - a0[offa2]) * fxa;
        int va = ((topa << 4) + (bota - topa) * fya + 128) >> 8;
        int offb = (pb >> 4) * out_w, fyb = pb & 15;
        int topb = (b0[offb] << 4) + (b1[offb] - b0[offb]) * fxb;
        int offb2 = offb + out_w;
        int botb = (b0[offb2] << 4) + (b1[offb2] - b0[offb2]) * fxb;
        int vb = ((topb << 4) + (botb - topb) * fyb + 128) >> 8;
        *dst = fold_mix12(va, vb, blend);
      }
    }
  }
}

/* True polar/sheared prism fan warp. For each output column x, y_src(y) is
 * linear: y_src_16 = (y0[x] + dy[x] * y) >> 8, keeping straight rays straight,
 * aligning Home's 5 spectrum bands 1-to-1 with Ambient's 5 spectrum bands at
 * every morph phase, and blending C1-smoothly with circular lens scaling across
 * the lens rim. Hardware runs at 160x90 (small=2, bottom-aligned rows 3,7,...). */
static void fold_plane(uint8_t *out, const uint8_t *a, const uint8_t *b,
                       int stride, const uint16_t *ax, const uint16_t *bx,
                       const int32_t *y0a, const int32_t *dya,
                       const int32_t *y0b, const int32_t *dyb,
                       int sub, int blend, int small) {
  uint8_t samples[PW / 2];
  int32_t cur_a[PW / 2], cur_b[PW / 2], step_a[PW / 2], step_b[PW / 2];
  const int height = PH >> sub, shift = small ? small : 1;
  const int step = 1 << shift, out_w = stride >> shift;
  const int maxx = stride - 1, maxy = height - 1, maxy16 = maxy * 16;
  const int bias = small ? (step - 1) : 0;

  for (int x = 0; x < out_w; x++) {
    int col = x << sub;
    int32_t ya0 = y0a[col] >> sub, yb0 = y0b[col] >> sub;
    int32_t da = dya[col], db = dyb[col];
    cur_a[x] = ya0 + da * bias;
    cur_b[x] = yb0 + db * bias;
    step_a[x] = da * step;
    step_b[x] = db * step;
  }

  for (int row = 0; row < height; row += step) {
    uint8_t *line = small ? out + (row >> shift) * out_w : samples;
    if (blend <= 0) {
      for (int x = 0; x < out_w; x++) {
        int pa = cur_a[x] >> 8;
        cur_a[x] += step_a[x];
        if (pa < 0) pa = 0;
        else if (pa > maxy16) pa = maxy16;
        int ia = pa >> 4;
        const uint8_t *ar0 = a + ia * stride;
        const uint8_t *ar1 = ar0 + (ia < maxy ? stride : 0);
        line[x] = (uint8_t)sample_bilin(ar0, ar1, ax[x], pa & 15, maxx);
      }
    } else if (blend >= 4096) {
      for (int x = 0; x < out_w; x++) {
        int pb = cur_b[x] >> 8;
        cur_b[x] += step_b[x];
        if (pb < 0) pb = 0;
        else if (pb > maxy16) pb = maxy16;
        int ib = pb >> 4;
        const uint8_t *br0 = b + ib * stride;
        const uint8_t *br1 = br0 + (ib < maxy ? stride : 0);
        line[x] = (uint8_t)sample_bilin(br0, br1, bx[x], pb & 15, maxx);
      }
    } else {
      for (int x = 0; x < out_w; x++) {
        int pa = cur_a[x] >> 8, pb = cur_b[x] >> 8;
        cur_a[x] += step_a[x];
        cur_b[x] += step_b[x];
        if (pa < 0) pa = 0;
        else if (pa > maxy16) pa = maxy16;
        if (pb < 0) pb = 0;
        else if (pb > maxy16) pb = maxy16;
        int ia = pa >> 4, ib = pb >> 4;
        const uint8_t *ar0 = a + ia * stride;
        const uint8_t *ar1 = ar0 + (ia < maxy ? stride : 0);
        const uint8_t *br0 = b + ib * stride;
        const uint8_t *br1 = br0 + (ib < maxy ? stride : 0);
        int va = sample_bilin(ar0, ar1, ax[x], pa & 15, maxx);
        int vb = sample_bilin(br0, br1, bx[x], pb & 15, maxx);
        line[x] = fold_mix12(va, vb, blend);
      }
    }
    if (small)
      continue;
    uint8_t *even = out + row * stride;
    int x;
    for (x = 0; x < stride / 2 - 1; x++) {
      even[2 * x] = samples[x];
      even[2 * x + 1] = (samples[x] + samples[x + 1] + 1) >> 1;
    }
    even[2 * x] = even[2 * x + 1] = samples[x];
    if (!row)
      continue;
    const uint32_t *top = (const uint32_t *)(even - 2 * stride);
    const uint32_t *bottom = (const uint32_t *)even;
    uint32_t *mid = (uint32_t *)(even - stride);
    for (x = 0; x < stride / 4; x++) {
#if defined(__mips_dspr2)
      typedef signed char bytes4 __attribute__((vector_size(4)));
      mid[x] = (uint32_t)__builtin_mips_adduh_r_qb((bytes4)top[x],
                                                   (bytes4)bottom[x]);
#else
      uint32_t u = top[x], v = bottom[x];
      mid[x] = (u | v) - (((u ^ v) & 0xfefefefeu) >> 1);
#endif
    }
  }
  if (!small)
    memcpy(out + (height - 1) * stride, out + (height - 2) * stride, stride);
}

int soft_fold(const char *home, struct soft_anchor start,
              struct soft_anchor end, int node_x, int phase) {
  int is_intro = end.x == 640;
  const struct still *a = still_get(home),
                     *b = still_get(is_intro ? "intro" : "ambient");
  const uint8_t *ay, *au, *av, *by, *bu, *bv;
  uint16_t ax[PW], bx[PW];
  int32_t y0a[PW / 2], dya[PW / 2], y0b[PW / 2], dyb[PW / 2];
  if (phase < 0)
    phase = 0;
  if (phase > 4096)
    phase = 4096;
  int hw_fold = disp_fold_supported();
  int small = hw_fold ? 2 : 0;
  if (phase == fold_phase && a == fold_home && small == fold_small && !forced) {
    if (plane_retry)
      plane_out();
    return 0;
  }
  if (!a || !b || still_planes(a, &ay, &au, &av) ||
      still_planes(b, &by, &bu, &bv))
    return -1;
  if (hw_fold) {
    if (fold_qa_still != a) {
      quarter_grid_fill(&fold_qa, ay, au, av);
      fold_qa_still = a;
    }
    if (fold_qb_still != b) {
      quarter_grid_fill(&fold_qb, by, bu, bv);
      fold_qb_still = b;
    }
  }
  if (phase == 0 || phase == 4096) {
    memcpy(sy, phase ? by : ay, YS);
    memcpy(su, phase ? bu : au, CS);
    memcpy(sv, phase ? bv : av, CS);
    shown_still = phase ? b : a;
    shown_nkp = 0;
    half_base_valid = 0;
    need_all(); /* no full-size page holds this picture */
    if (hw_fold) {
      /* Keep the final morph frame at 160x90 (~2 ms, reusing HELD_QUARTER
       * cache) so landing never spikes; settle_full promotes to 640x360 on next
       * idle frame. */
      const struct quarter_grid *g = phase ? &fold_qb : &fold_qa;
      memcpy(small_y, g->y, YS / 16);
      memcpy(small_u, g->u, CS / 16);
      memcpy(small_v, g->v, CS / 16);
      light_small_fold(2);
      settle_full = 1;
      fold_small = 2;
      fold_home = a;
      fold_phase = phase;
      forced = fading = inherited = 0;
      plane_out();
      return 0;
    }
    small = 0;
    settle_full = 0;
    goto present;
  }
  settle_full = 0;
  int k = 4096 - phase;
  /* Plane coordinates in 1/16 plane px (= screen px * 8). */
  int x16 =
      (int)(((int64_t)start.x * 8 * k + (int64_t)end.x * 8 * phase + 2048) >>
            12);
  int y16 =
      (int)(((int64_t)start.y * 8 * k + (int64_t)end.y * 8 * phase + 2048) >>
            12);
  int r16 = (int)(((int64_t)start.radius * 8 * k +
                   (int64_t)end.radius * 8 * phase + 2048) >>
                  12);
  int ax_c16 = start.x * 8, ay_c16 = start.y * 8, ar16 = start.radius * 8;
  int bx_c16 = end.x * 8, by_c16 = end.y * 8, br16 = end.radius * 8;
  int rim16 = x16 + r16;
  /* Project Home's 5-ray fan forward off the right edge early in the morph
   * (786 -> 1560 px by p = 0.50) so the 5 baked-in node dots sweep cleanly off
   * screen and the pure spectrum bands span the full width before melting into
   * Ambient's full-room rainbow. */
  int tip_t = phase >= 2048 ? 4096 : phase * 2;
  int tip_e = smooth4096_soft(tip_t);
  int tip16 = node_x * 8 + (int)(((int64_t)(1560 - node_x) * 8 * tip_e + 2048) >> 12);
  if (tip16 < rim16)
    tip16 = rim16;
  fold_axis_fp(ax, PW, x16, r16, ax_c16, ar16);
  int hi_rim = (rim16 + 15) >> 4, hi_tip = (tip16 + 15) >> 4;
  if (hi_rim < 0) hi_rim = 0;
  else if (hi_rim > PW) hi_rim = PW;
  if (hi_tip < hi_rim) hi_tip = hi_rim;
  else if (hi_tip > PW) hi_tip = PW;
  fold_span_fp(ax, hi_rim, hi_tip, rim16, tip16, ax_c16 + ar16, node_x * 8,
               (PW - 1) * 16);
  fold_span_fp(ax, hi_tip, PW, tip16, PW * 16, node_x * 8, PW * 16,
               (PW - 1) * 16);
  fold_axis_fp(bx, PW, x16, r16, bx_c16, br16);

  /* Optical prism parameters (1/4096 slope units):
   * Home fan: center slope 0, half-spread 1921 (196/418 = 0.469).
   * Ambient fan (drift=0): center slope -553 (-150/1112 = -0.135), true outer
   * half-spread 874 ((210 + 30*sin(2))/1112 = 0.2134), locking all 5 spectrum
   * colors 1-to-1 during crossfade. Quadratic Bezier spread compresses briskly
   * through a taut luminous prism waist (~0.197) then blooms softly to 0.213. */
  int m_b = is_intro ? 0 : -553;
  uint32_t s_b = is_intro ? 845u : 874u;
  int s_mid = is_intro ? 1280 : 520;
  int m_cur = (int)(((int64_t)m_b * phase + 2048) >> 12);
  int s_cur = (int)(((int64_t)k * k * 1921 + (int64_t)2 * k * phase * s_mid +
                     (int64_t)phase * phase * (int)s_b + (1LL << 23)) >>
                    24);
  if (s_cur < 256)
    s_cur = 256;

  /* Crossfade smoothly while both full-width prism fans share identical band
   * angles (p in 0.15..0.80), preserving full brightness throughout. */
  int b_raw = (phase - 614) * 4096 / (3277 - 614);
  int blend = smooth4096_soft(b_raw < 0 ? 0 : b_raw > 4096 ? 4096 : b_raw);

  /* Uniform circular vertical lens scaling around (cy, r). */
  int32_t dy_la = (int32_t)(((uint32_t)ar16 * 4096u + (uint32_t)(r16 / 2)) / (uint32_t)r16);
  int32_t y0_la = (ay_c16 << 8) - (int32_t)(((int64_t)dy_la * y16) >> 4);
  int32_t dy_lb = (int32_t)(((uint32_t)br16 * 4096u + (uint32_t)(r16 / 2)) / (uint32_t)r16);
  int32_t y0_lb = (by_c16 << 8) - (int32_t)(((int64_t)dy_lb * y16) >> 4);

  const int sample_shift = small ? small : 1;
  const int n_cols = PW >> sample_shift;
  const int blend_w16 = 32 * 16; /* 64 screen px C1 rim transition */
  for (int col = 0; col < n_cols; col++) {
    int px = col << sample_shift;
    int cx_col16 = px * 16;
    ax[col] = ax[px];
    bx[col] = bx[px];
    if (cx_col16 <= rim16) {
      y0a[col] = y0_la;
      dya[col] = dy_la;
      y0b[col] = y0_lb;
      dyb[col] = dy_lb;
      continue;
    }
    int dx = cx_col16 - x16;
    int dxa = (int)ax[col] - ax_c16;
    int dxb = (int)bx[col] - bx_c16;
    if (dxa < ar16) dxa = ar16;
    if (dxb < br16) dxb = br16;
    int y_axis = y16 + (int)(((int64_t)m_cur * dx) >> 12);
    uint32_t den = ((uint32_t)dx * (uint32_t)s_cur + 16u) >> 5;
    int32_t dy_fa = (int32_t)(((uint32_t)dxa * (1921u << 7)) / den);
    int32_t y0_fa = (ay_c16 << 8) - (int32_t)(((int64_t)dy_fa * y_axis) >> 4);
    int yb_axis = by_c16 + (int)(((int64_t)m_b * dxb) >> 12);
    int32_t dy_fb = (int32_t)(((uint32_t)dxb * (s_b << 7)) / den);
    int32_t y0_fb = (yb_axis << 8) - (int32_t)(((int64_t)dy_fb * y_axis) >> 4);
    int u16 = cx_col16 - rim16;
    if (u16 < blend_w16) {
      int w = smooth4096_soft((u16 * 4096) / blend_w16), iw = 4096 - w;
      y0a[col] = (int32_t)(((int64_t)y0_la * iw + (int64_t)y0_fa * w) >> 12);
      dya[col] = (int32_t)(((int64_t)dy_la * iw + (int64_t)dy_fa * w) >> 12);
      y0b[col] = (int32_t)(((int64_t)y0_lb * iw + (int64_t)y0_fb * w) >> 12);
      dyb[col] = (int32_t)(((int64_t)dy_lb * iw + (int64_t)dy_fb * w) >> 12);
    } else {
      y0a[col] = y0_fa;
      dya[col] = dy_fa;
      y0b[col] = y0_fb;
      dyb[col] = dy_fb;
    }
  }
  if (small == 2) {
    fold_plane_q(small_y, fold_qa.y, fold_qb.y, ax, bx, y0a, dya, y0b, dyb, 0,
                 blend);
    for (int col = 0; col < (PW / 2) >> sample_shift; col++) {
      int a_c = ax[2 * col] >> 1, b_c = bx[2 * col] >> 1;
      int maxc = (PW / 2 - 1) * 16;
      ax[col] = (uint16_t)(a_c > maxc ? maxc : a_c);
      bx[col] = (uint16_t)(b_c > maxc ? maxc : b_c);
    }
    fold_plane_q(small_u, fold_qa.u, fold_qb.u, ax, bx, y0a, dya, y0b, dyb, 1,
                 blend);
    fold_plane_q(small_v, fold_qa.v, fold_qb.v, ax, bx, y0a, dya, y0b, dyb, 1,
                 blend);
    light_small_fold(small);
  } else {
    fold_plane(small ? small_y : sy, ay, by, PW, ax, bx, y0a, dya, y0b, dyb, 0,
               blend, small);
    for (int col = 0; col < (PW / 2) >> sample_shift; col++) {
      int a_c = ax[2 * col] >> 1, b_c = bx[2 * col] >> 1;
      int maxc = (PW / 2 - 1) * 16;
      ax[col] = (uint16_t)(a_c > maxc ? maxc : a_c);
      bx[col] = (uint16_t)(b_c > maxc ? maxc : b_c);
    }
    fold_plane(small ? small_u : su, au, bu, PW / 2, ax, bx, y0a, dya, y0b, dyb,
               1, blend, small);
    fold_plane(small ? small_v : sv, av, bv, PW / 2, ax, bx, y0a, dya, y0b, dyb,
               1, blend, small);
    if (small)
      light_small_fold(small);
  }
present:
  fold_small = small;
  fold_home = a;
  fold_phase = phase;
  forced = fading = inherited = 0;
  if (!small) {
    half_base_valid = 0;
    need_all();
  }
  plane_out();
  return 0;
}

int soft_fading(void) { return fading; }

static int smooth256(int t) { return t * t * (768 - 2 * t) >> 16; }

/* one cross-fade frame (every frame, half the rows each); returns 1 while the
 * fade goes on */
int soft_step(void) {
  static int parity;
  int t;

	if (!fading) {
		if (plane_retry) plane_out();
		return plane_retry;
	}
	/* Long over (frames stopped in the middle of it): the tests below hold for 35 minutes
	 * only (us in 32 bits), the last one for 2.3 hours (ms * 256). */
	if ((int32_t)(now_ms() - fade_t0) > fade_ms) {
		t = 256;
	} else if (compact_weight >= 0 || fade_ms < 400) {
		int32_t e_us = (int32_t)(frame_us() - fade_t0_us);
		if (e_us < 0) {
			if (compact_weight >= 0) {
				compact_weight = 0;
				plane_out();
			}
			return 1;
		}
		t = (int)((int64_t)e_us * 256 / ((int64_t)fade_ms * 1000));
	} else {
		if ((int32_t)(now_ms() - fade_t0) < 0)
			return 1;				/* delayed start */
		t = (int)(now_ms() - fade_t0) * 256 / fade_ms;
	}
	if (t >= 256) {
		if (compact_weight >= 0) {
			memcpy(sy, ty, YS); memcpy(su, tu, CS); memcpy(sv, tv, CS);
			half_base_valid = 0;
			fading = 0;
			compact_weight = -1;
			need_all();			/* no full-size page holds this picture */
			if (disp_fold_supported()) {
				/* Finish on 320x180 (~2 ms) instead of a 14.4 ms full write;
				 * Settings stays 320x180, other screens promote on first idle frame. */
				drift_half_out(2);
				if (drift_want != DRIFT_SETTINGS)
					settle_full = 1;
				return 0;
			}
		} else {
			blend_into_shown(256, -1);
			half_base_valid = 0;
		}
		fading = 0;
		wiping = 0;
	} else if (compact_weight >= 0) {
		compact_weight = smooth256(t);
	} else if (wiping) {			/* every row each frame: a wipe's edge must not comb */
		blend_wipe(wipe_x0 + (wipe_x1 + WIPE_RAMP - wipe_x0) * smooth256(t) / 256, -1);
	} else if (fade_ms >= 400) {		/* long, big ones (the boot intro): rows in four sets */
		parity = (parity + 1) & 3;
		blend_into_shown4(smooth256(t), parity);
	} else {
		parity = (parity + 1) & 1;
		blend_into_shown(smooth256(t), parity);
	}
	plane_out();
	return fading;
}

/* ---------------------------------------------------------------- ember drift
 */
/* Slow warm light drifting behind everything: animated gradients. Three soft
 * blobs on slow Lissajous paths, each a
 * separable gaussian (gaussian = the only separable round falloff: one
 * multiply-add per pixel and blob), added to the shown soft frame with a 4x4
 * ordered dither. Integer only (no FPU). Plane mode only: in graphics-only mode
 * it would mean full-screen redraws. Enabled motion follows the display clock.
 * Held transitions reuse the field; saturating DSP byte operations apply the
 * light to four samples at a time. */
/* At rest the light moves DRIFT_REST_MS apart, not at every refresh: a full page costs 7.2 ms
 * on the projector (2.1 ms at 320x180 in Settings), which at 64 Hz was 46 of the menu's 51 %
 * of the CPU at rest. The field is quantized to an eighth of a level and its tables to 8 bits,
 * so an update at 64 Hz already steps single pixels by up to 3/8 level and changes the code of
 * 1.4 % of them (5.3 % in the busiest update); 62 ms apart the largest step is the same 3/8
 * level, 3.8 % change code (7.8 %), every one by a single code value as before. Above 100 ms
 * the steps grow (125 ms: 1/2 level, 333 ms: 7/8). drift_ms= in luxmenu.conf or LUXMENU_DRIFT_MS
 * (measurements) override it; below 17 = every refresh again. The period counts from the end
 * of an update: with the 7.2 ms page that is 14.4 updates a second. */
#define DRIFT_REST_MS 62
int opt_drift = 1;
static uint32_t drift_last;

static const uint16_t gauss[257] = {
    256, 256, 256, 256, 256, 255, 255, 254, 254, 253, 253, 252, 252, 251, 250,
    249, 248, 247, 246, 245, 244, 243, 241, 240, 239, 237, 236, 234, 233, 231,
    229, 228, 226, 224, 222, 220, 219, 217, 215, 213, 211, 209, 206, 204, 202,
    200, 198, 195, 193, 191, 189, 186, 184, 182, 179, 177, 175, 172, 170, 167,
    165, 163, 160, 158, 155, 153, 150, 148, 146, 143, 141, 138, 136, 134, 131,
    129, 126, 124, 122, 120, 117, 115, 113, 110, 108, 106, 104, 102, 99,  97,
    95,  93,  91,  89,  87,  85,  83,  81,  79,  77,  76,  74,  72,  70,  68,
    67,  65,  63,  62,  60,  58,  57,  55,  54,  52,  51,  50,  48,  47,  45,
    44,  43,  42,  40,  39,  38,  37,  36,  35,  34,  33,  32,  31,  30,  29,
    28,  27,  26,  25,  24,  23,  23,  22,  21,  20,  20,  19,  18,  18,  17,
    16,  16,  15,  15,  14,  14,  13,  13,  12,  12,  11,  11,  10,  10,  10,
    9,   9,   9,   8,   8,   8,   7,   7,   7,   6,   6,   6,   6,   5,   5,
    5,   5,   4,   4,   4,   4,   4,   4,   3,   3,   3,   3,   3,   3,   3,
    2,   2,   2,   2,   2,   2,   2,   2,   2,   2,   2,   1,   1,   1,   1,
    1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,   1,
    1,   1,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,
    0,   0};
/* 256 * exp(-(i/64)^2 / 2): i = distance * 64 / sigma */
static const int16_t sin1024[256] = {
    0,     25,    50,    75,    100,   125,   150,   175,   200,   224,   249,
    273,   297,   321,   345,   369,   392,   415,   438,   460,   483,   505,
    526,   548,   569,   590,   610,   630,   650,   669,   688,   706,   724,
    742,   759,   775,   792,   807,   822,   837,   851,   865,   878,   891,
    903,   915,   926,   936,   946,   955,   964,   972,   980,   987,   993,
    999,   1004,  1009,  1013,  1016,  1019,  1021,  1023,  1024,  1024,  1024,
    1023,  1021,  1019,  1016,  1013,  1009,  1004,  999,   993,   987,   980,
    972,   964,   955,   946,   936,   926,   915,   903,   891,   878,   865,
    851,   837,   822,   807,   792,   775,   759,   742,   724,   706,   688,
    669,   650,   630,   610,   590,   569,   548,   526,   505,   483,   460,
    438,   415,   392,   369,   345,   321,   297,   273,   249,   224,   200,
    175,   150,   125,   100,   75,    50,    25,    0,     -25,   -50,   -75,
    -100,  -125,  -150,  -175,  -200,  -224,  -249,  -273,  -297,  -321,  -345,
    -369,  -392,  -415,  -438,  -460,  -483,  -505,  -526,  -548,  -569,  -590,
    -610,  -630,  -650,  -669,  -688,  -706,  -724,  -742,  -759,  -775,  -792,
    -807,  -822,  -837,  -851,  -865,  -878,  -891,  -903,  -915,  -926,  -936,
    -946,  -955,  -964,  -972,  -980,  -987,  -993,  -999,  -1004, -1009, -1013,
    -1016, -1019, -1021, -1023, -1024, -1024, -1024, -1023, -1021, -1019, -1016,
    -1013, -1009, -1004, -999,  -993,  -987,  -980,  -972,  -964,  -955,  -946,
    -936,  -926,  -915,  -903,  -891,  -878,  -865,  -851,  -837,  -822,  -807,
    -792,  -775,  -759,  -742,  -724,  -706,  -688,  -669,  -650,  -630,  -610,
    -590,  -569,  -548,  -526,  -505,  -483,  -460,  -438,  -415,  -392,  -369,
    -345,  -321,  -297,  -273,  -249,  -224,  -200,  -175,  -150,  -125,  -100,
    -75,   -50,   -25};

static const struct blob {
  int16_t sx, sy;         /* sigma, plane px */
  int16_t y, cb, cr;      /* peak, 1/16 levels (BT.601 video range) */
  int16_t ax, ay, ox, oy; /* path: centre + amplitude * sin */
  uint16_t px, py, pb;    /* periods, 0.1 s: x, y, breathing */
  uint8_t phx, phy, phb;  /* phase offsets, 1/256 turn */
} menu_light[3] = {
    {150, 108, 10 * 16, -6 * 16, 8 * 16, 217, 89, 292, 185, 470, 380, 190, 0,
     64, 0}, /* ember */
    {175, 115, 5 * 16, -2 * 16, 5 * 16, 214, 90, 324, 195, 620, 480, 230, 80,
     20, 100}, /* deep red */
    {146, 105, 7 * 16, 8 * 16, 4 * 16, 172, 98, 450, 211, 510, 420, 170, 160,
     120, 190}, /* ash violet */
};
/* Keep the light at the edges of Settings so focus, values and help retain
 * contrast. The two broad pools exchange prominence on independent paths. */
static const struct blob settings_light[3] = {
    {145, 93, 14 * 16, -8 * 16, 11 * 16, 130, 76, 82, 111, 460, 370, 190, 5, 64,
     0},
    {156, 112, 11 * 16, 11 * 16, 7 * 16, 118, 69, 551, 262, 530, 420, 240, 117,
     10, 88},
    {115, 84, 5 * 16, 4 * 16, -2 * 16, 144, 62, 365, 347, 640, 410, 210, 40, 96,
     180},
};
static int style_start, style_end;
static uint32_t style_t0;

static int style_at(uint32_t t) {
  int32_t age = (int32_t)(t - style_t0);
  if (age <= 0)
    return style_start;
  if (age >= 400)
    return style_end;
  return style_start +
         (style_end - style_start) * smooth256(age * 256 / 400) / 256;
}
static const uint8_t dith16[16] = {0, 8,  2, 10, 12, 4, 14, 6,
                                   3, 11, 1, 9,  15, 7, 13, 5};

static int wave(uint32_t t, unsigned period, unsigned phase) /* -1024..1024 */
{
  unsigned ms = period * 100u, angle = (t % ms) * 256;
  unsigned i = (angle / ms + phase) & 255;
  int v = sin1024[i], delta = sin1024[(i + 1) & 255] - v;
  return v + delta * (int)(angle % ms) / (int)ms;
}

/* g[i] for position i * step, distance scaled by 64/sigma (reciprocal: no
 * division per entry) */
static void falloff(uint8_t *g, int n, int step, int c, int sigma) {
  int i, inv = (64 << 16) / sigma;

  for (i = 0; i < n; i++) {
    int d = i * step - c, k;

    k = (int)((uint32_t)((d < 0 ? -d : d) * inv) >> 16);
    g[i] = (uint8_t)(k > 256 ? 0 : gauss[k] > 255 ? 255 : gauss[k]);
  }
}

/* The field, in 1/8 level per pixel (8 bits: up to ~32 levels where blobs
 * overlap), computed per row pair as the rows are written (no frame-sized
 * intermediate: on this SoC the time goes into memory traffic, not arithmetic);
 * chroma split into a positive and a negative part so that both can be added
 * with unsigned saturation. Tables per drift time (drift_tables). */
static uint8_t gx[3][PW], gy[3][PH], hx[3][PW / 2], hy[3][PH / 2];
struct light_sample {
  int x, y, sx, sy, luma, cb, cr;
};
static struct light_sample lights[3];

static struct light_sample sample_light(const struct blob *p, uint32_t t) {
  int amp = 768 + wave(t, p->pb, p->phb) / 4;
  return (struct light_sample){p->ox * 8 + p->ax * wave(t, p->px, p->phx) / 128,
                               p->oy * 8 + p->ay * wave(t, p->py, p->phy) / 128,
                               8 * p->sx,
                               8 * p->sy,
                               p->y * amp / 1024,
                               p->cb * amp / 1024,
                               p->cr * amp / 1024};
}

static int blend_light(int a, int b, int p) { return a + (b - a) * p / 256; }
static uint32_t tab_t = 0xffffffffu;

static inline uint8_t sat8(int v) {
  return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/* Field sums (1/16 level * 2^16) to four bytes of 1/8 level clipped to 0..255,
 * s0 in the lowest byte: sat8(s >> 17). With the DSP ASE rev 2 it is five
 * instructions, no branches: precr_sra.ph.w shifts and packs two sums (|s >> 17|
 * < 2^14 fits a halfword), shll_s.ph saturates v << 7 at 16 bits and
 * precrqu_s.qb.ph clips that to 0..0x7f80 and keeps bits 14..7. field4pm also
 * gives sat8(-(s >> 17)) (negated after the shift, as the chroma needs it). */
#if defined(__mips_dspr2)
typedef short v2q15 __attribute__((vector_size(4)));
static inline uint32_t qb_word(const void *v) {
  uint32_t w;
  memcpy(&w, v, 4);
  return w;
}
static inline v2q15 field_ph(int hi, int lo) {
  return __builtin_mips_shll_s_ph(__builtin_mips_precr_sra_ph_w(hi, lo, 17), 7);
}
static inline uint32_t field4(int s3, int s2, int s1, int s0) {
  __auto_type r = __builtin_mips_precrqu_s_qb_ph(field_ph(s3, s2), field_ph(s1, s0));
  return qb_word(&r);
}
static inline void field4pm(int s3, int s2, int s1, int s0, uint32_t *p,
                            uint32_t *n) {
  v2q15 hi = field_ph(s3, s2), lo = field_ph(s1, s0), z = {0, 0};
  __auto_type a = __builtin_mips_precrqu_s_qb_ph(hi, lo);
  __auto_type b = __builtin_mips_precrqu_s_qb_ph(__builtin_mips_subq_s_ph(z, hi),
                                                 __builtin_mips_subq_s_ph(z, lo));
  *p = qb_word(&a);
  *n = qb_word(&b);
}
#else
static inline uint32_t field4(int s3, int s2, int s1, int s0) {
  return sat8(s0 >> 17) | (uint32_t)sat8(s1 >> 17) << 8 |
         (uint32_t)sat8(s2 >> 17) << 16 | (uint32_t)sat8(s3 >> 17) << 24;
}
static inline void field4pm(int s3, int s2, int s1, int s0, uint32_t *p,
                            uint32_t *n) {
  *p = field4(s3, s2, s1, s0);
  *n = sat8(-(s0 >> 17)) | (uint32_t)sat8(-(s1 >> 17)) << 8 |
       (uint32_t)sat8(-(s2 >> 17)) << 16 | (uint32_t)sat8(-(s3 >> 17)) << 24;
}
#endif

static void drift_tables(uint32_t t) {
  int b;

  if (t == tab_t)
    return;
  int p = style_at(t);
  for (b = 0; b < 3; b++) {
    struct light_sample a =
        sample_light(p == 256 ? &settings_light[b] : &menu_light[b], t);
    if (p > 0 && p < 256) {
      struct light_sample z = sample_light(&settings_light[b], t);
      a = (struct light_sample){
          blend_light(a.x, z.x, p),       blend_light(a.y, z.y, p),
          blend_light(a.sx, z.sx, p),     blend_light(a.sy, z.sy, p),
          blend_light(a.luma, z.luma, p), blend_light(a.cb, z.cb, p),
          blend_light(a.cr, z.cr, p)};
    }
    lights[b] = a;
    falloff(gx[b], PW, 8, a.x, a.sx);
    falloff(gy[b], PH, 8, a.y, a.sy);
    falloff(hx[b], PW / 2, 16, a.x, a.sx);
    falloff(hy[b], PH / 2, 16, a.y, a.sy);
  }
  tab_t = t;
}

/* luma field for picture rows 2p and 2p+1, macroblocks [m0, m1); 0 = nothing
 * there. o is word-aligned (whole macroblocks: one word = two pairs). */
static int field_y(int p, int m0, int m1, uint8_t *o) {
  int Y = 2 * p, x;
  int r0 = lights[0].luma * gy[0][Y], r1 = lights[1].luma * gy[1][Y];
  int r2 = lights[2].luma * gy[2][Y];
  const uint8_t *g0 = gx[0], *g1 = gx[1], *g2 = gx[2];
  uint32_t *w = (uint32_t *)o;

  if (!(r0 | r1 | r2))
    return 0;
  w += m0 * 4;
  for (x = m0 * 16; x < m1 * 16;
       x += 4) { /* 1/16 level * 2^16 -> 1/8 level, pairs */
    int a = r0 * g0[x] + r1 * g1[x] + r2 * g2[x];
    int b = r0 * g0[x + 2] + r1 * g1[x + 2] + r2 * g2[x + 2];

    *w++ = field4(b, b, a, a);
  }
  return 1;
}

/* chroma field for chroma rows 2p and 2p+1, chroma bytes of macroblocks [m0,
 * m1) */
static int field_c(int p, int m0, int m1, uint8_t *up, uint8_t *un, uint8_t *vp,
                   uint8_t *vn) {
  int Y = 2 * p, x;
  int b0 = lights[0].cb * hy[0][Y], b1 = lights[1].cb * hy[1][Y];
  int b2 = lights[2].cb * hy[2][Y];
  int c0 = lights[0].cr * hy[0][Y], c1 = lights[1].cr * hy[1][Y];
  int c2 = lights[2].cr * hy[2][Y];

  if (!(b0 | b1 | b2 | c0 | c1 | c2))
    return 0;
  uint32_t *wup = (uint32_t *)up + m0 * 2, *wun = (uint32_t *)un + m0 * 2;
  uint32_t *wvp = (uint32_t *)vp + m0 * 2, *wvn = (uint32_t *)vn + m0 * 2;
  for (x = m0 * 8; x < m1 * 8; x += 4) { /* (word-aligned: two pairs a word) */
    int g0 = hx[0][x], g1 = hx[1][x], g2 = hx[2][x];
    int h0 = hx[0][x + 2], h1 = hx[1][x + 2], h2 = hx[2][x + 2];
    int u = b0 * g0 + b1 * g1 + b2 * g2, v = c0 * g0 + c1 * g1 + c2 * g2;
    int u2 = b0 * h0 + b1 * h1 + b2 * h2, v2 = c0 * h0 + c1 * h1 + c2 * h2;

    field4pm(u2, u2, u, u, wup++, wun++);
    field4pm(v2, v2, v, v, wvp++, wvn++);
  }
  return 1;
}

static inline uint32_t
dither_word(int row) /* the 4x4 pattern in 1/8 level, 4 pixels */
{
  const uint8_t *dd = dith16 + (row & 3) * 4;

  return (uint32_t)(dd[0] >> 1) | (uint32_t)(dd[1] >> 1) << 8 |
         (uint32_t)(dd[2] >> 1) << 16 | (uint32_t)(dd[3] >> 1) << 24;
}

/* During a morph only the plate underneath moves. Cache the exact dithered
 * additive offsets for the held light once, so subsequent full and partial
 * writes can use one packed addition for luma. Chroma stores both signs to
 * preserve saturation even with an inherited loader frame as the base. */
static uint32_t held_y[PH][PW / 4], held_c[PH / 2][4][PW / 8];
enum { HELD_EMPTY, HELD_FULL, HELD_HALF, HELD_QUARTER };
static int held_valid;

static void prepare_held_field(void) {
  uint32_t f[4][PW / 4];
  for (int r = 0; r < PH; r += 2) {
    int have = field_y(r / 2, 0, NMB, (uint8_t *)f[0]);
    for (int j = 0; j < 2; j++) {
      uint32_t d = dither_word(r + j);
      for (int x = 0; x < PW / 4; x++)
        held_y[r + j][x] = have ? add_field(0, f[0][x], d) : 0;
    }
  }
  for (int r = 0; r < PH / 2; r += 2) {
    int have = field_c(r / 2, 0, NMB, (uint8_t *)f[0], (uint8_t *)f[1],
                       (uint8_t *)f[2], (uint8_t *)f[3]);
    for (int j = 0; j < 2; j++) {
      uint32_t d = dither_word(r + j);
      for (int c = 0; c < 4; c++)
        for (int x = 0; x < PW / 8; x++)
          held_c[r + j][c][x] = have ? add_field(0, f[c][x], d) : 0;
    }
  }
  held_valid = HELD_FULL;
}

static inline uint32_t apply_held(uint32_t s, uint32_t plus, uint32_t minus) {
#if defined(__mips_dsp)
  return qb(__builtin_mips_subu_s_qb(__builtin_mips_addu_s_qb(vq(s), vq(plus)),
                                     vq(minus)));
#else
  uint32_t out = 0;
  for (int i = 0; i < 32; i += 8) {
    int v = ((s >> i) & 255) + ((plus >> i) & 255) - ((minus >> i) & 255);
    out |= (uint32_t)sat8(v) << i;
  }
  return out;
#endif
}

static void write_held_field(int k, uint32_t *rowbuf) {
  if (held_valid != HELD_FULL)
    prepare_held_field();
  for (int r = 0; r < PH; r++) {
    int m0 = need_y[k][r][0], m1 = need_y[k][r][1];
    const uint32_t *s = (const uint32_t *)(sy + r * PW);
    if (m1 <= m0)
      continue;
    for (int x = m0 * 4; x < m1 * 4; x++)
      rowbuf[x] = apply_held(s[x], held_y[r][x], 0);
    disp_plane_y(k, r, m0, m1, (uint8_t *)(rowbuf + m0 * 4));
    need_y[k][r][1] = need_y[k][r][0] = 0;
  }
  for (int r = 0; r < PH / 2; r++) {
    int m0 = need_c[k][r][0], m1 = need_c[k][r][1];
    const uint32_t *u = (const uint32_t *)(su + r * (PW / 2));
    const uint32_t *v = (const uint32_t *)(sv + r * (PW / 2));
    if (m1 <= m0)
      continue;
    for (int x = m0 * 2; x < m1 * 2; x++) {
      rowbuf[x] = apply_held(u[x], held_c[r][0][x], held_c[r][1][x]);
      rowbuf[PW / 8 + x] = apply_held(v[x], held_c[r][2][x], held_c[r][3][x]);
    }
    disp_plane_c(k, r, m0, m1, (uint8_t *)(rowbuf + m0 * 2),
                 (uint8_t *)(rowbuf + PW / 8 + m0 * 2));
    need_c[k][r][1] = need_c[k][r][0] = 0;
  }
}

static int drift_active(void) { return gfx_plane && opt_drift && drift_want; }

/* The scaler receives a regular grid of original samples in both directions.
 * This is the same additive offset (including dither phase and clipping) at
 * that source pixel. Reuse the full-cache storage as only one format is live. */
static void pack_small_offsets(uint32_t *dst, const uint8_t *f, int count, int row, int shift, int have)
{
	uint8_t *o = (uint8_t *)dst;
	int src_y = (row << shift) + (1 << shift) - 1;
	const uint8_t *d = dith16 + (src_y & 3) * 4;
	if (!have) {
		memset(o, 0, count);
		return;
	}
	for (int x = 0; x < count; x++)
		o[x] = sat8(f[x << shift] + (d[(x << shift) & 3] >> 1)) >> 3;
}

static void light_small_fold(int shift)
{
	const int width = PW >> shift, height = PH >> shift;
	const int format = shift == 2 ? HELD_QUARTER : HELD_HALF;
	if (!drift_active()) return;
	if (!drift_last) drift_last = now_ms() ? now_ms() : 1;
	if (tab_t != drift_last) held_valid = HELD_EMPTY;
	drift_tables(drift_last);
	if (held_valid != format) {
		uint32_t f[4][PW / 4];		/* (field_y/field_c store words) */
		for (int r = 0; r < height; r++) {
			int src_y = (r << shift) + (1 << shift) - 1;
			int have = field_y(src_y / 2, 0, NMB, (uint8_t *)f[0]);
			pack_small_offsets(held_y[r], (const uint8_t *)f[0], width, r, shift, have);
		}
		for (int r = 0; r < height / 2; r++) {
			int src_y = (r << shift) + (1 << shift) - 1;
			int have = field_c(src_y / 2, 0, NMB, (uint8_t *)f[0], (uint8_t *)f[1],
					   (uint8_t *)f[2], (uint8_t *)f[3]);
			for (int c = 0; c < 4; c++)
				pack_small_offsets(held_c[r][c], (const uint8_t *)f[c], width / 2, r, shift, have);
		}
		held_valid = format;
	}
	for (int r = 0; r < height; r++) {
		uint32_t *y = (uint32_t *)(small_y + r * width);
		for (int x = 0; x < width / 4; x++)
			y[x] = apply_held(y[x], held_y[r][x], 0);
	}
	for (int r = 0; r < height / 2; r++) {
		uint32_t *u = (uint32_t *)(small_u + r * (width / 2));
		uint32_t *v = (uint32_t *)(small_v + r * (width / 2));
		for (int x = 0; x < width / 8; x++) {
			u[x] = apply_held(u[x], held_c[r][0][x], held_c[r][1][x]);
			v[x] = apply_held(v[x], held_c[r][2][x], held_c[r][3][x]);
		}
	}
}

/* Average each vertical pair (2*row, 2*row+1) so 320x180 is anti-aliased and
 * stays centered between even/odd 640x360 rows with hardware vertical phase 0. */
static void half_sample(uint8_t *out, const uint8_t *src, int w, int h)
{
	for (int y = 0; y < h; y += 2) {
		const uint8_t *r0 = src + y * w, *r1 = r0 + w;
		for (int x = 0; x < w; x += 2)
			*out++ = (uint8_t)((r0[x] + r1[x] + 1) >> 1);
	}
}

/* Sample bottom-aligned rows (3, 7, ..., h-1) to match fold_plane(small=2) and 640x360 to 0.00 px. */
static void quarter_sample(uint8_t *out, const uint8_t *src, int w, int h)
{
	for (int y = 3; y < h; y += 4) {
		const uint8_t *row = src + y * w;
		for (int x = 0; x < w; x += 4)
			*out++ = row[x];
	}
}

/* Apply live 320x180 ember drift field (~0.9 ms) onto src -> dst (may alias).
 */
static void drift_half_apply(uint8_t *dst_y, uint8_t *dst_u, uint8_t *dst_v,
                             const uint8_t *src_y, const uint8_t *src_u, const uint8_t *src_v)
{
	const int w = PW / 2, h = PH / 2;
	if (!drift_last) drift_last = now_ms() ? now_ms() : 1;
	if (tab_t != drift_last) held_valid = HELD_EMPTY;
	drift_tables(drift_last);
	for (int r = 0; r < h; r++) {
		int Y = 2 * r;
		int r0 = lights[0].luma * gy[0][Y], r1 = lights[1].luma * gy[1][Y], r2 = lights[2].luma * gy[2][Y];
		const uint32_t *s = (const uint32_t *)(src_y + r * w);
		uint32_t *dst = (uint32_t *)(dst_y + r * w);
		if (!(r0 | r1 | r2)) {
			if (dst != s) memcpy(dst, s, w);
			continue;
		}
		const uint8_t *dd = dith16 + (Y & 3) * 4;
		uint32_t d = (uint32_t)(dd[0] >> 1) | (uint32_t)(dd[2] >> 1) << 8 |
		             (uint32_t)(dd[0] >> 1) << 16 | (uint32_t)(dd[2] >> 1) << 24;
		/* the field at every second source pixel, added as it is made (dst may be src) */
		const uint8_t *g0 = gx[0], *g1 = gx[1], *g2 = gx[2];
		for (int x = 0; x < w / 4; x++, g0 += 8, g1 += 8, g2 += 8)
			dst[x] = add_field(s[x], field4(r0 * g0[6] + r1 * g1[6] + r2 * g2[6], r0 * g0[4] + r1 * g1[4] + r2 * g2[4],
							r0 * g0[2] + r1 * g1[2] + r2 * g2[2], r0 * g0[0] + r1 * g1[0] + r2 * g2[0]), d);
	}
	for (int r = 0; r < h / 2; r++) {
		int Y = 2 * r;
		int b0 = lights[0].cb * hy[0][Y], b1 = lights[1].cb * hy[1][Y], b2 = lights[2].cb * hy[2][Y];
		int c0 = lights[0].cr * hy[0][Y], c1 = lights[1].cr * hy[1][Y], c2 = lights[2].cr * hy[2][Y];
		const uint32_t *su_p = (const uint32_t *)(src_u + r * (w / 2));
		const uint32_t *sv_p = (const uint32_t *)(src_v + r * (w / 2));
		uint32_t *du = (uint32_t *)(dst_u + r * (w / 2));
		uint32_t *dv = (uint32_t *)(dst_v + r * (w / 2));
		if (!(b0 | b1 | b2 | c0 | c1 | c2)) {
			if (du != su_p) memcpy(du, su_p, w / 2);
			if (dv != sv_p) memcpy(dv, sv_p, w / 2);
			continue;
		}
		const uint8_t *dd = dith16 + (Y & 3) * 4;
		uint32_t d = (uint32_t)(dd[0] >> 1) | (uint32_t)(dd[2] >> 1) << 8 |
		             (uint32_t)(dd[0] >> 1) << 16 | (uint32_t)(dd[2] >> 1) << 24;
		const uint8_t *h0 = hx[0], *h1 = hx[1], *h2 = hx[2];
		for (int x = 0; x < w / 8; x++, h0 += 8, h1 += 8, h2 += 8) {
			uint32_t up, un, vp, vn;

			field4pm(b0 * h0[6] + b1 * h1[6] + b2 * h2[6], b0 * h0[4] + b1 * h1[4] + b2 * h2[4],
				 b0 * h0[2] + b1 * h1[2] + b2 * h2[2], b0 * h0[0] + b1 * h1[0] + b2 * h2[0], &up, &un);
			field4pm(c0 * h0[6] + c1 * h1[6] + c2 * h2[6], c0 * h0[4] + c1 * h1[4] + c2 * h2[4],
				 c0 * h0[2] + c1 * h1[2] + c2 * h2[2], c0 * h0[0] + c1 * h1[0] + c2 * h2[0], &vp, &vn);
			du[x] = sub_field(add_field(su_p[x], up, d), un, d);
			dv[x] = sub_field(add_field(sv_p[x], vp, d), vn, d);
		}
	}
}

/* Fast 320x180 drift path (~2.1 ms total) for Settings so ember motion and UI
 * focus animations both run at locked 64 Hz simultaneously. */
static void drift_half_out(int use_drift) {
  if (!half_base_valid) {
    half_sample(half_base.y, sy, PW, PH);
    half_sample(half_base.u, su, PW / 2, PH / 2);
    half_sample(half_base.v, sv, PW / 2, PH / 2);
    half_base_valid = 1;
  }
  int drift = use_drift && drift_active();
  if (!drift) {
    plane_retry = !disp_fold_page(half_base.y, half_base.u, half_base.v, 1);
  } else {
    if (use_drift > 1) {
      drift_last = now_ms() ? now_ms() : 1;
    }
    drift_half_apply(small_y, small_u, small_v, half_base.y, half_base.u,
                     half_base.v);
    plane_retry = !disp_fold_page(small_y, small_u, small_v, 1);
  }
  /* A reduced page reuses a full-size page's memory in another tile layout:
   * every time, not only the first (a full-size write may have come between). */
  if (!plane_retry)
    need_all();
}

/* disp_dev.c and disp_sim.c add the drift while they store a row (disp.h); a
 * display without these (sim/test_soft_pages.c) is handed finished rows */
#pragma weak disp_plane_y_drift
#pragma weak disp_plane_c_drift

/* Every plane write goes through here: the needed spans of the next buffer,
 * with the drift added on the way (as of the last drift update: a cross-fade
 * frame in between reuses it). */
static void plane_out(void) {
  static uint32_t rowbuf[PW / 4], fy_[PW / 4], fu[4][PW / 8];
  static uint32_t n, tsum;
  int k, r, drift = drift_active(), fp = -1, have = 0, fa = 0, fb = 0;
  uint32_t dt, t0 = now_us();

  scpu_settle(0); /* (a page the second CPU has finished is free again) */
  int small_fade = fading && compact_weight >= 0;
  if (small_fade) {
    fade_words(small_y, fade_start.y, fade_end.y, YS / 4, compact_weight);
    fade_words(small_u, fade_start.u, fade_end.u, CS / 4, compact_weight);
    fade_words(small_v, fade_start.v, fade_end.v, CS / 4, compact_weight);
    if (drift) {
      drift_last = now_ms() ? now_ms() : 1;
      drift_half_apply(small_y, small_u, small_v, small_y, small_u, small_v);
    }
  }
  if ((fold_phase >= 0 && fold_small) || small_fade) {
    plane_retry =
        !disp_fold_page(small_y, small_u, small_v, small_fade ? 1 : fold_small);
    if (!plane_retry && !small_pages) {
      need_all(); /* the first reduced write invalidates all full-size pages */
      small_pages = 1;
    }
    return;
  }
  if (drift_want == DRIFT_SETTINGS && !fading && fold_phase < 0 &&
      disp_fold_supported()) {
    drift_half_out(1);
    if (!plane_retry)
      small_pages = 1;
    return;
  }
  k = disp_plane_begin();
  if (k < 0) {
    plane_retry = gfx_plane;
    return;
  }
  plane_retry = 0;
  small_pages = 0;
  if (drift && !drift_last)
    drift_last = now_ms() ? now_ms() : 1;
  dt = drift ? drift_last : 0;
  if (buf_drift[k] != dt) { /* the light moved since this buffer was written */
    need_buf_all(k);
    buf_drift[k] = dt;
  }
  if (drift) {
    if (tab_t != dt)
      held_valid = HELD_EMPTY;
    drift_tables(dt);
    if (drift_hold) {
      write_held_field(k, rowbuf);
      goto present;
    }
  }
  for (r = 0; r < PH; r++) {
    int m0 = need_y[k][r][0], m1 = need_y[k][r][1], x;
    const uint8_t *src = sy + r * PW;

    if (m1 <= m0)
      continue;
    if (drift) {
      uint32_t d = dither_word(r);
      const uint32_t *s = (const uint32_t *)src;

      /* rows of a pair share one field row, computed only where they are
       * written (a dissolve step writes narrow spans: the full width cost twice
       * as much) */
      if (fp != (r >> 1) || m0 < fa || m1 > fb) {
        if (fp == (r >> 1)) {
          m0 = m0 < fa ? m0 : fa;
          m1 = m1 > fb ? m1 : fb;
        }
        fp = r >> 1;
        fa = m0;
        fb = m1;
        have = field_y(fp, fa, fb, (uint8_t *)fy_);
        m0 = need_y[k][r][0];
        m1 = need_y[k][r][1];
      }
      if (have && disp_plane_y_drift) { /* (added while it is stored) */
        disp_plane_y_drift(k, r, m0, m1, src, fy_, d);
        need_y[k][r][0] = need_y[k][r][1] = 0;
        continue;
      }
      if (have) {
        for (x = m0 * 4; x < m1 * 4; x++)
          rowbuf[x] = add_field(s[x], fy_[x], d);
        src = (const uint8_t *)rowbuf;
      }
    }
    disp_plane_y(k, r, m0, m1, src + m0 * 16);
    need_y[k][r][0] = need_y[k][r][1] = 0;
  }
  fp = -1;
  fa = fb = 0;
  for (r = 0; r < PH / 2; r++) {
    int m0 = need_c[k][r][0], m1 = need_c[k][r][1], x;
    const uint8_t *u = su + r * (PW / 2), *v = sv + r * (PW / 2);

    if (m1 <= m0)
      continue;
    if (drift) {
      uint32_t d = dither_word(r);
      const uint32_t *a = (const uint32_t *)u, *b = (const uint32_t *)v;

      if (fp != (r >> 1) || m0 < fa || m1 > fb) {
        if (fp == (r >> 1)) {
          m0 = m0 < fa ? m0 : fa;
          m1 = m1 > fb ? m1 : fb;
        }
        fp = r >> 1;
        fa = m0;
        fb = m1;
        have = field_c(fp, fa, fb, (uint8_t *)fu[0], (uint8_t *)fu[1],
                       (uint8_t *)fu[2], (uint8_t *)fu[3]);
        m0 = need_c[k][r][0];
        m1 = need_c[k][r][1];
      }
      if (have && disp_plane_c_drift) {
        const uint32_t *const f[4] = {fu[0], fu[1], fu[2], fu[3]};

        disp_plane_c_drift(k, r, m0, m1, u, v, f, d);
        need_c[k][r][0] = need_c[k][r][1] = 0;
        continue;
      }
      if (have) {
        uint32_t *ou_ = rowbuf, *ov_ = rowbuf + PW / 8;

        for (x = m0 * 2; x < m1 * 2; x++) {
          ou_[x] = sub_field(add_field(a[x], fu[0][x], d), fu[1][x], d);
          ov_[x] = sub_field(add_field(b[x], fu[2][x], d), fu[3][x], d);
        }
        u = (const uint8_t *)ou_;
        v = (const uint8_t *)ov_;
      }
    }
    disp_plane_c(k, r, m0, m1, u + m0 * 8, v + m0 * 8);
    need_c[k][r][0] = need_c[k][r][1] = 0;
  }
present:
  disp_plane_end(k);
  tsum += now_us() - t0;
  if (opt_verbose && ++n == 50) {
    fprintf(stderr, "luxmenu: plane update %u us (avg of 50)\n", tsum / 50);
    n = tsum = 0;
  }
}

/* ---------------------------------------------------------------- the drift
 * on the second CPU. At rest a drift update is one whole page: 7.2 ms of the
 * 74Kc each time. The second CPU (594 MHz, idle while the menu is in front) can
 * write that page instead (clean_dev/linux_modern/vfrt/kernels_menu.c, the same
 * arithmetic bit for bit): it keeps a copy of the picture without the lights,
 * renewed here when the picture changes (7 ms), and gets the tables of the
 * instant with every update (0.1 ms). Its page is flipped to at the next
 * update, one period later: the lights are slow, the delay is not seen.
 * Everything else stays on the 74Kc: fades, the transitions' held light,
 * Settings' 320x180 plate. Whenever the second CPU is missing, busy for another
 * program, late or its firmware older than the kernel, disp_scpu_*() say no
 * and the page is written here as before. A page it is writing is out of the
 * rotation until it is done (the fourth plane page exists for that). */
static struct {
  int page;         /* the page it was given; -1: none */
  uint32_t dt, gen; /* that page's drift time, and the shown frame it is for */
  uint32_t base_gen; /* the shown frame its copy of the picture holds */
  uint32_t pages;
} scpu = {.page = -1};
_Static_assert(sizeof(gx) == sizeof(((struct vfrt_menu_light *)0)->gx) &&
                   sizeof(gy) == sizeof(((struct vfrt_menu_light *)0)->gy) &&
                   sizeof(hx) == sizeof(((struct vfrt_menu_light *)0)->hx) &&
                   sizeof(hy) == sizeof(((struct vfrt_menu_light *)0)->hy) &&
                   VFRT_MENU_FRAME == YS + 2 * CS &&
                   VFRT_MENU_PAGESZ == PLANE_YSZ + PLANE_CSZ &&
                   VFRT_MENU_PAGE0 == PLANE_PHYS + PLANE_Y(0) &&
                   VFRT_MENU_PAGES == PLANE_PAGES,
               "the kernel's layout is this file's");

/* Has the second CPU finished its page? flip: show it if it is still the page
 * of this moment (a drift update asks); otherwise it is only taken back. */
static void scpu_settle(int flip) {
  int k = scpu.page, r;

  if (k < 0 || !(r = disp_scpu_poll()))
    return;
  scpu.page = -1;
  if (r > 0 && flip && scpu.gen == shown_gen && scpu.dt == drift_last &&
      drift_active()) {
    memset(need_y[k], 0, sizeof(need_y[k]));
    memset(need_c[k], 0, sizeof(need_c[k]));
    buf_drift[k] = scpu.dt;
    plane_retry = 0;
    small_pages = 0;
    disp_plane_end(k);
    if (opt_verbose && ++scpu.pages % 50 == 0)
      fprintf(stderr, "luxmenu: second CPU: %u drift pages\n", scpu.pages);
  } else {
    need_buf_all(k); /* stale, late or failed: whatever is in it is not wanted */
    buf_drift[k] = UINT32_MAX;
    if (r < 0)
      scpu_base_ok = 0;
  }
}

/* The drift update of time dt: 1 = the second CPU writes its page, 0 = it has
 * to be written here. Only the plain full-size page at rest is handed over. */
static int scpu_start(uint32_t dt) {
  struct vfrt_menu_light *light;
  uint8_t *base;
  int k, b;

  if (fading || fold_phase >= 0 || settle_full ||
      (drift_want == DRIFT_SETTINGS && disp_fold_supported()) ||
      disp_scpu_open(&base, &light) || (k = disp_plane_begin()) < 0)
    return 0;
  if (!scpu_base_ok || scpu.base_gen != shown_gen) {
    memcpy(base, sy, YS);
    memcpy(base + YS, su, CS);
    memcpy(base + YS + CS, sv, CS);
    scpu.base_gen = shown_gen;
    scpu_base_ok = 1;
  }
  if (tab_t != dt)
    held_valid = HELD_EMPTY;
  drift_tables(dt);
  for (b = 0; b < 3; b++) {
    light->luma[b] = lights[b].luma;
    light->cb[b] = lights[b].cb;
    light->cr[b] = lights[b].cr;
  }
  memcpy(light->gx, gx, sizeof(gx));
  memcpy(light->gy, gy, sizeof(gy));
  memcpy(light->hx, hx, sizeof(hx));
  memcpy(light->hy, hy, sizeof(hy));
  if (disp_scpu_start(k))
    return 0;
  scpu.page = k;
  scpu.dt = dt;
  scpu.gen = shown_gen;
  return 1;
}

void soft_drift(int style) {
  if (style == drift_want)
    return;
  uint32_t now = now_ms() ? now_ms() : 1;
  uint32_t prev = drift_last ? drift_last : now;
  int dest = style == DRIFT_SETTINGS ? 256 : 0;
  style_start = drift_want && style ? style_at(prev) : dest;
  style_end = dest;
  style_t0 = now;
  drift_want = style;
  tab_t = 0xffffffffu;
  shown_gen++;
  for (int k = 0; k < PLANE_PAGES; k++)
    buf_drift[k] = UINT32_MAX;
}

/* host check: write the whole current frame again (both buffers end up
 * complete) */
void soft_rewrite(void) {
  need_all();
  plane_out();
}

/* ms from now to the frame after the coming one, as far as the soft layer is concerned
 * (ui_tick() asks right before a frame): a pending page flip or settle = the next refresh; the
 * drift = its period, counted from the update the coming frame makes when one is due; -1: none.
 * Never 1..16 for the drift alone: that would make the main loop wait for a display edge, and
 * a page written at rest needs none (it is flipped to, not written in place). */
int opt_drift_ms; /* drift_ms= in luxmenu.conf; 0: DRIFT_REST_MS */

static int drift_period(void) {
  static int ms;

  if (!ms) {
    const char *e = getenv("LUXMENU_DRIFT_MS");

    ms = e && atoi(e) > 0 ? atoi(e) : opt_drift_ms > 0 ? opt_drift_ms : DRIFT_REST_MS;
  }
  return ms;
}

static int drift_wait(void) /* ms to the next update; 0: due */
{
  uint32_t age = now_ms() - drift_last;
  int period = drift_period();

  /* (within half a refresh of it counts as due: no second wake-up for the rest) */
  return !drift_last || age + 8 >= (uint32_t)period ? 0 : period - (int)age;
}

int soft_drift_due(void) {
  int wait;

  if (plane_retry)
    return 16;
  if (settle_full && !drift_hold && !fading)
    return 16;
  if (!drift_active() || drift_hold || fading)
    return -1;
  if (drift_period() < 17)
    return 16; /* every refresh, paced by the display */
  wait = drift_wait();
  if (!wait)
    wait = drift_period();
  return wait < 17 ? 17 : wait;
}

/* one drift update when due (not while a fade or an animation runs: it can
 * wait) */
void soft_drift_hold(int busy) { drift_hold = busy; }

void soft_drift_tick(void) {
  if (settle_full && !drift_hold && !fading) {
    settle_full = 0;
    fold_phase = -1;
    fold_small = 0;
    need_all();
    if (drift_active())
      drift_last = now_ms() ? now_ms() : 1;
    plane_out();
    return;
  }
  if (!plane_retry && soft_drift_due() >= 0 && !drift_wait()) {
    scpu_settle(1);
    if (scpu.page >= 0)
      return; /* the second CPU is still at the last page: one update later */
    drift_last = now_ms() ? now_ms() : 1;
    if (!scpu_start(drift_last))
      plane_out();
  }
}

/* ---------------------------------------------------------------- 2x scale +
 * colour conversion */
static const uint8_t bayer[16] = {0, 8,  2, 10, 12, 4, 14, 6,
                                  3, 11, 1, 9,  15, 7, 13, 5};

/* One screen row sy0, columns x0..x1-1: bilinear 2x (luma) and 4x (chroma) from
 * the 4:2:0 frame, BT.601 video range to RGB, ordered dither. out[x - x0] =
 * 0xffRRGGBB. */
void yuv_to_rgb_row(const uint8_t *Yp, const uint8_t *Up, const uint8_t *Vp,
                    int x0, int x1, int row, uint32_t *out) {
  int k = row >> 1, ya, yb, wa, wb, q = row >> 2, j = row & 3, ca, cb, cwa, cwb,
      x;
  static const int cw[4][2] = {{3, 5}, {1, 7}, {7, 1}, {5, 3}};
  const uint8_t *ra, *rb, *ua, *ub, *va, *vb;
  const uint8_t *dith = bayer + (row & 3) * 4;

  if (row & 1) {
    ya = k;
    yb = k + 1;
    wa = 3;
    wb = 1;
  } else {
    ya = k - 1;
    yb = k;
    wa = 1;
    wb = 3;
  }
  if (ya < 0)
    ya = 0;
  if (yb > PH - 1)
    yb = PH - 1;
  if (j < 2) {
    ca = q - 1;
    cb = q;
  } else {
    ca = q;
    cb = q + 1;
  }
  cwa = cw[j][0];
  cwb = cw[j][1];
  if (ca < 0)
    ca = 0;
  if (cb > PH / 2 - 1)
    cb = PH / 2 - 1;
  ra = Yp + ya * PW;
  rb = Yp + yb * PW;
  ua = Up + ca * (PW / 2);
  ub = Up + cb * (PW / 2);
  va = Vp + ca * (PW / 2);
  vb = Vp + cb * (PW / 2);
  for (x = x0; x < x1; x++) {
    int kx = x >> 1, xa, xb, hwa, hwb, Y16, qx = x >> 2, jx = x & 3, cxa, cxb,
        U64, V64, r, g, b, d;

    if (x & 1) {
      xa = kx;
      xb = kx + 1;
      hwa = 3;
      hwb = 1;
    } else {
      xa = kx - 1;
      xb = kx;
      hwa = 1;
      hwb = 3;
    }
    if (xa < 0)
      xa = 0;
    if (xb > PW - 1)
      xb = PW - 1;
    Y16 = hwa * (wa * ra[xa] + wb * rb[xa]) + hwb * (wa * ra[xb] + wb * rb[xb]);
    if (jx < 2) {
      cxa = qx - 1;
      cxb = qx;
    } else {
      cxa = qx;
      cxb = qx + 1;
    }
    if (cxa < 0)
      cxa = 0;
    if (cxb > PW / 2 - 1)
      cxb = PW / 2 - 1;
    U64 = cw[jx][0] * (cwa * ua[cxa] + cwb * ub[cxa]) +
          cw[jx][1] * (cwa * ua[cxb] + cwb * ub[cxb]);
    V64 = cw[jx][0] * (cwa * va[cxa] + cwb * vb[cxa]) +
          cw[jx][1] * (cwa * va[cxb] + cwb * vb[cxb]);
    Y16 = 1192 * (Y16 - 256);
    U64 -= 8192;
    V64 -= 8192;
    d = dith[x & 3] * 1024 + 512;
    r = (Y16 + 409 * V64 + d) >> 14;
    g = (Y16 - 100 * U64 - 208 * V64 + d) >> 14;
    b = (Y16 + 516 * U64 + d) >> 14;
    r = r < 0 ? 0 : r > 255 ? 255 : r;
    g = g < 0 ? 0 : g > 255 ? 255 : g;
    b = b < 0 ? 0 : b > 255 ? 255 : b;
    out[x - x0] = 0xff000000u | (uint32_t)(r << 16 | g << 8 | b);
  }
}

void soft_rgb(rect r) {
  int y;

  for (y = r.y0; y < r.y1; y++)
    yuv_to_rgb_row(sy, su, sv, r.x0, r.x1, y, cv + (size_t)y * SW + r.x0);
}
