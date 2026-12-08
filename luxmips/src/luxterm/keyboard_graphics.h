/* SPDX-License-Identifier: GPL-2.0-only */
/* Draw the common keyboard with LuxTerm's existing framebuffer primitives and fonts. Included by
 * keyboard.c alone: while kb_rec is set (kb_draw_docked()) the calls are recorded by kb_rec_op()
 * there instead of drawn. */
#include "lt.h"
typedef struct rect rect;
#define FN_L24 (&FONT_24)
#define FN_L24B (&FONT_22B)
#define FN_H52 (&FONT_HERO)
#define FN_R28 (&FONT_24)
#define FN_R28B (&FONT_22B)
#define FN_S22 (&FONT_22)
#define T_RIGHT 1
#define T_MID 2
#define T_TNUM 4
enum { KO_FILL, KO_RRECT, KO_DISC, KO_TEXT };
static int kb_rec;
static void kb_rec_op(int kind, int x0, int y0, int x1, int y1, int r, int w, uint32_t c, int a,
		      const struct uifont *f, const char *s);
static inline void g_disc(int cx, int cy, int r, uint32_t c, int a)
{
	if (kb_rec)
		kb_rec_op(KO_DISC, cx, cy, 0, 0, r, 0, c, a, NULL, NULL);
	else
		p_disc(cx, cy, r, c, a);
}
static inline void g_rect(int x, int y, int r, int b, uint32_t c, int a)
{
	if (kb_rec)
		kb_rec_op(KO_FILL, x, y, r, b, 0, 0, c | 0xff000000u, 255, NULL, NULL);
	else
		p_fill(x, y, r, b, c | 0xff000000u);
}
static inline void g_rrect(int x, int y, int r, int b, int radius, int w, uint32_t c, int a)
{
	if (kb_rec)
		kb_rec_op(KO_RRECT, x, y, r, b, radius, w, c | 0xff000000u, a, NULL, NULL);
	else
		p_rrect(x * 16, y * 16, r * 16, b * 16, radius * 16, w, c | 0xff000000u, a);
}
static inline void t_fit(const struct uifont *font, const char *s, int flags, int width, char *out, size_t cap)
{
	text_fit(font, s, width, out, cap);
}
static inline int t_width(const struct uifont *font, const char *s, int flags)
{
	return text_w(font, s, 0);
}
static inline int g_text(const struct uifont *font, int x, int y, const char *s, uint32_t c, int a, int flags)
{
	if (kb_rec) {
		int w = text_w(font, s, 0);

		if (flags & T_RIGHT) x -= w;
		else if (flags & T_MID) x -= w / 2;
		kb_rec_op(KO_TEXT, x, y, 0, 0, 0, 0, c | 0xff000000u, a, font, s);
		return w;
	}
	if (flags & T_RIGHT) x -= text_w(font, s, 0);
	else if (flags & T_MID) x -= text_w(font, s, 0) / 2;
	return text(font, x, y, s, c | 0xff000000u, a, 0);
}
void g_hints(const char *const *items, int n, int x, int y);
