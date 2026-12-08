/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxchess drawing: a 1280x720 ARGB back buffer with a clip rectangle, antialiased rounded
 * rectangles, rings and glows, premultiplied sprites, text from the generated glyph atlases
 * (assets.c and the language's glyph pack, both made by mkassets.py). Integer only; on the 74Kc
 * the per-pixel cost decides how the screen is drawn (README, "Screen and controls"). */
#ifndef LUXCHESS_GFX_H
#define LUXCHESS_GFX_H
#include <stdint.h>

#define SW 1280
#define SH 720

#define RGB(r, g, b) (0xff000000u | ((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(b))
/* the LuxMIPS palette (warm near-black, as LuxMenu) */
#define C_INK RGB(250, 244, 234)
#define C_TEXT RGB(232, 222, 208)
#define C_MUTE RGB(172, 162, 150)
#define C_AMBER RGB(255, 180, 40)
#define C_CARD RGB(34, 31, 28)
#define C_LINE RGB(86, 78, 70)
#define C_RED RGB(240, 56, 44)
#define C_BLACK RGB(0, 0, 0)
#define C_WHITE RGB(255, 255, 255)

/* glyph atlases, pieces and the English texts (assets.c) */
struct lc_glyph {
	uint32_t cp;
	int16_t bx, by;
	uint16_t w, h;
	int32_t adv64;
	uint32_t off;
};
struct lc_font {
	int16_t size, ascent, descent;
	uint16_t n;
	const struct lc_glyph *g;
	const uint8_t *bits;
	uint16_t xn;                 /* the glyph pack's glyphs at this size (glyphs_load), 0: none */
	const struct lc_glyph *xg;
	const uint8_t *xbits;
};
extern struct lc_font f14, f16, f20, f24, f28, f44;
extern const uint32_t piece80[12][80 * 80], piece30[12][30 * 30]; /* premultiplied ARGB: P N B R Q K, white then black */
extern const char *const lc_en[][2]; /* lang/en.lang as {key, text} */
extern const int lc_en_n;

extern uint32_t *buf;        /* the back buffer, SW x SH, top row first */
extern uint32_t bg_row[SH];  /* the background gradient, one colour per row */

int sin_k(int k);
int cos_k(int k);
void set_clip(int x, int y, int w, int h);
void no_clip(void);
void fill(int x, int y, int w, int h, uint32_t c);
void fill_board(int x, int y, int s, int n, uint32_t c0, uint32_t c1);
void copy_px(uint32_t *d, const uint32_t *s, int n); /* a span, destination lines claimed (pref 30) */
void blend(int x, int y, int w, int h, uint32_t c, unsigned a);
void clip_save(int *s);
void clip_restore(const int *s);
void clip_and(int x, int y, int w, int h);
void background(void);
void round_rect(int x, int y, int w, int h, int r, uint32_t c, unsigned a);
void round_rect_ring(int x, int y, int w, int h, int r, uint32_t c, unsigned a, int ix, int iy, int iw, int ih);
void bg_box(int x, int y, int w, int h, int r, uint32_t c, unsigned a);
void round_frame(int x, int y, int w, int h, int r, int t, uint32_t c, unsigned a);
void ring(int cx, int cy, int ro, int ri, uint32_t c, unsigned a);
void glow(int cx, int cy, int r, uint32_t c, unsigned amax);
void shadow_ellipse(int cx, int cy, int rx, int ry, unsigned amax);
void blit(const uint32_t *src, int size, int x, int y);
void blit_faded(const uint32_t *src, int size, int x, int y, unsigned alpha);
int glyphs_load(const char *path);
void fit_note(const char *what, const char *s);
int text_w(const struct lc_font *f, const char *s);
int text(const struct lc_font *f, int x, int y, const char *s, uint32_t c, unsigned a);
void text_c(const struct lc_font *f, int cx, int y, const char *s, uint32_t c);
void text_r(const struct lc_font *f, int rx, int y, const char *s, uint32_t c);
const struct lc_font *fit_font(const struct lc_font *const *fonts, int n, const char *s, int maxw);
const char *fit_text(const struct lc_font *f, const char *s, int maxw, int keep_end, char *out, int cap);
int wrap_text(const struct lc_font *f, const char *s, int maxw, int keep_end, char *first, char *rest, int cap);
int chip(int x, int y, const char *key, const char *label);
int chip_r(int rx, int y, const char *key, const char *label, const struct lc_font *lf);
int chips(int x, int y, int maxw, const char *const *kl, int n, int rtl);
int chips_w(const char *const *kl, int n, const struct lc_font *lf);
#endif
