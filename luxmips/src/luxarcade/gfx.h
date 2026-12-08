/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxarcade drawing (from luxchess/gfx.h): a 1280x720 ARGB back buffer with a clip rectangle,
 * antialiased rounded rectangles, rings and glows, text from the generated glyph atlases (font.c,
 * made by mkfont.py), and tiles: small opaque images painted once at start and copied (copy_px),
 * which is all a moving piece costs on the 74Kc. Integer only. */
#ifndef LUXARCADE_GFX_H
#define LUXARCADE_GFX_H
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

/* glyph atlases (font.c) */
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
extern struct lc_font f16, f20, f24, f28, f44, f72;

extern uint32_t *buf;        /* the back buffer, SW x SH, top row first */
extern uint32_t bg_row[SH];  /* the background gradient, one colour per row */

int sin_k(int k);
int cos_k(int k);
void set_clip(int x, int y, int w, int h);
void no_clip(void);
void fill(int x, int y, int w, int h, uint32_t c);
void blend(int x, int y, int w, int h, uint32_t c, unsigned a);
void clip_save(int *s);
void clip_restore(const int *s);
void clip_and(int x, int y, int w, int h);
void background(void);
void round_rect(int x, int y, int w, int h, int r, uint32_t c, unsigned a);
void round_rect_under(int x, int y, int w, int h, int r, uint32_t c, unsigned a, int ix, int iy, int iw, int ih, int ir);
void round_rect_ring(int x, int y, int w, int h, int r, uint32_t c, unsigned a, int ix, int iy, int iw, int ih);
void bg_box(int x, int y, int w, int h, int r, uint32_t c, unsigned a);
void round_frame(int x, int y, int w, int h, int r, int t, uint32_t c, unsigned a);
void ring(int cx, int cy, int ro, int ri, uint32_t c, unsigned a);
void glow(int cx, int cy, int r, uint32_t c, unsigned amax);
void shadow_ellipse(int cx, int cy, int rx, int ry, unsigned amax);
void fit_note(const char *what, const char *s);
int text_w(const struct lc_font *f, const char *s);
int text(const struct lc_font *f, int x, int y, const char *s, uint32_t c, unsigned a);
void text_ext(const struct lc_font *f, int x, int y, const char *s, int *bb); /* what text() would touch */
void text_c(const struct lc_font *f, int cx, int y, const char *s, uint32_t c);
void text_r(const struct lc_font *f, int rx, int y, const char *s, uint32_t c);
const struct lc_font *fit_font(const struct lc_font *const *fonts, int n, const char *s, int maxw);
const char *fit_text(const struct lc_font *f, const char *s, int maxw, int keep_end, char *out, int cap);
int wrap_text(const struct lc_font *f, const char *s, int maxw, int keep_end, char *first, char *rest, int cap);
int chip(int x, int y, const char *key, const char *label);
void copy_px(uint32_t *d, const uint32_t *s, int n); /* a span, destination lines claimed (pref 30) */

/* colours */
uint32_t shade(uint32_t c, unsigned k);          /* RGB times k/256 (k > 256 brightens, clamped) */
uint32_t lerp_c(uint32_t a, uint32_t b, unsigned t); /* a..b, t 0..256 */
uint32_t mix_c(uint32_t d, uint32_t c, unsigned a);  /* c over d, a 0..255 */

/* a rounded rectangle filled with a vertical gradient (painting tiles: not for every frame) */
void rr_vgrad(int x, int y, int w, int h, int r, uint32_t top, uint32_t bottom);

/* tiles: opaque w x h images; tile_begin() points the drawing at a scratch canvas (clip 0,0,w,h),
 * tile_end() copies it out and points the drawing back at the screen */
struct tile {
	int w, h;
	uint32_t *px;
};
void tile_begin(int w, int h);
struct tile tile_end(void);
void tile_draw(const struct tile *t, int x, int y);
void canvas_free(void);
#endif
