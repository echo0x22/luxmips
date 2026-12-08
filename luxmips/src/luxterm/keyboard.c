/* SPDX-License-Identifier: GPL-2.0-only */
/* The on-screen keyboard editor of the local shell: LuxMenu's keyboard.c built with
 * LUXTERM_KEYBOARD, so it draws through LuxTerm's primitives and fonts (keyboard_graphics.h). */
#define LUXTERM_KEYBOARD
#include "../luxmenu/keyboard.c"
#include <stdlib.h>

/* The docked keys, drawn by key (2026-12-07: typing felt delayed): drawing
 * the whole band took ~25M instructions per focus move (~40 ms on the 74Kc), mostly the 50 rounded
 * keys. kb_draw() is recorded instead (kb_rec, keyboard_graphics.h) as a list of calls with the
 * pixels each may write; the band is kept drawn in a buffer of its own (1.2 MB while docked).
 * Calls that differ from the last list, and the pixels they wrote then and write now, are the
 * damage: every call of the new list is drawn again clipped to each damaged rectangle, in order,
 * into the buffer, and only those rectangles are copied to the screen. A pixel no differing call
 * touches sees the same calls as before, and each primitive's pixels do not depend on the clip,
 * so the band stays byte for byte what kb_draw() draws whole. touch_guard_hit says the screen's
 * band was written by anything else since: then the whole band is copied. */
#define KB_OPS 192
#define KB_POOL 4096
#define KB_DMG 64			/* damaged rectangles; more: the whole band */
#define BAND_H (SH - KB_DOCK_Y)
struct kb_op {
	int kind, x0, y0, x1, y1, r, w, a;
	uint32_t c;
	const struct uifont *f;
	int s;				/* text: offset in the list's pool */
	struct rect box;		/* the pixels it may write */
};
static struct kb_ops {
	int n, used, bad;
	struct kb_op op[KB_OPS];
	char pool[KB_POOL];
} kb_list[2];
static int kb_cur;			/* kb_list[kb_cur]: what the band buffer holds */
static uint32_t *band;			/* screen rows KB_DOCK_Y..SH, top down */
static int band_ok;

static void kb_rec_op(int kind, int x0, int y0, int x1, int y1, int r, int w, uint32_t c, int a,
		      const struct uifont *f, const char *s)
{
	struct kb_ops *l = &kb_list[kb_cur ^ 1];
	struct kb_op *o;

	if (l->n >= KB_OPS) {
		l->bad = 1;
		return;
	}
	o = &l->op[l->n++];
	*o = (struct kb_op){ kind, x0, y0, x1, y1, r, w, a, c, f, 0, { 0, 0, 0, 0 } };
	switch (kind) {
	case KO_FILL: o->box = (struct rect){ x0, y0, x1, y1 }; break;
	case KO_RRECT: o->box = rrect_box(x0 * 16, y0 * 16, x1 * 16, y1 * 16); break;
	case KO_DISC: o->box = disc_box(x0, y0, r); break;
	case KO_TEXT: {
		size_t n = strlen(s) + 1;

		if (l->used + n > KB_POOL) {
			l->bad = 1;
			return;
		}
		memcpy(l->pool + l->used, s, n);
		o->s = l->used;
		l->used += (int)n;
		o->box = text_box(f, x0, y0, s);
		break;
	}
	}
}

static void kb_op_draw(const struct kb_ops *l, const struct kb_op *o)
{
	switch (o->kind) {
	case KO_FILL: p_fill(o->x0, o->y0, o->x1, o->y1, o->c); break;
	case KO_RRECT: p_rrect(o->x0 * 16, o->y0 * 16, o->x1 * 16, o->y1 * 16, o->r * 16, o->w, o->c, o->a); break;
	case KO_DISC: p_disc(o->x0, o->y0, o->r, o->c, o->a); break;
	case KO_TEXT: text(o->f, o->x0, o->y0, l->pool + o->s, o->c, o->a, 0); break;
	}
}

static int kb_op_same(const struct kb_ops *la, const struct kb_op *a, const struct kb_ops *lb, const struct kb_op *b)
{
	return a->kind == b->kind && a->x0 == b->x0 && a->y0 == b->y0 && a->x1 == b->x1 && a->y1 == b->y1 &&
	       a->r == b->r && a->w == b->w && a->a == b->a && a->c == b->c && a->f == b->f &&
	       (a->kind != KO_TEXT || !strcmp(la->pool + a->s, lb->pool + b->s));
}

static int hits(const struct rect *a, const struct rect *b)
{
	return a->x0 < b->x1 && a->x1 > b->x0 && a->y0 < b->y1 && a->y1 > b->y0;
}

/* r (clipped to the band) into the damage list, merged with the rectangles it overlaps */
static int damage_add(struct rect *d, int n, int cap, struct rect r)
{
	if (r.x0 < 0) r.x0 = 0;
	if (r.x1 > SW) r.x1 = SW;
	if (r.y0 < KB_DOCK_Y) r.y0 = KB_DOCK_Y;
	if (r.y1 > SH) r.y1 = SH;
	if (r.x0 >= r.x1 || r.y0 >= r.y1)
		return n;
	for (int i = 0; i < n; i++)
		if (hits(&d[i], &r)) {	/* grown: it may now overlap others, so add it again */
			if (d[i].x0 < r.x0) r.x0 = d[i].x0;
			if (d[i].y0 < r.y0) r.y0 = d[i].y0;
			if (d[i].x1 > r.x1) r.x1 = d[i].x1;
			if (d[i].y1 > r.y1) r.y1 = d[i].y1;
			d[i] = d[--n];
			return damage_add(d, n, cap, r);
		}
	if (n < cap) {
		d[n++] = r;
		return n;
	}
	d[0] = (struct rect){ 0, KB_DOCK_Y, SW, SH };	/* too many: the whole band */
	return 1;
}

void kb_docked_free(void)
{
	free(band);
	band = NULL;
	band_ok = 0;
	touch_guard_y = SH;
}

void kb_draw_docked(const struct keyboard *kb, const char *submit, const char *message, int how)
{
	struct kb_ops *was = &kb_list[kb_cur], *now = &kb_list[kb_cur ^ 1];
	struct rect dmg[KB_DMG], full = { 0, KB_DOCK_Y, SW, SH };
	uint32_t *rows[BAND_H];
	int nd = 0, ty0 = touch_y0, ty1 = touch_y1, foreign = touch_guard_hit, y;

	now->n = now->used = now->bad = 0;
	kb_rec = 1;
	kb_draw(kb, "", "", submit, message, 0);
	kb_rec = 0;
	if (now->bad || (!band && !(band = malloc((size_t)SW * BAND_H * 4)))) {
		kb_docked_free();	/* as before: the whole keyboard drawn */
		if (how != KBD_FRAME)
			disp_area_begin();
		kb_draw(kb, "", "", submit, message, 0);
		if (how != KBD_FRAME)
			disp_area_end(KB_DOCK_Y, SH);
		return;
	}
	if (!band_ok)
		dmg[nd++] = full;
	else
		for (int i = 0; i < was->n || i < now->n; i++) {
			const struct kb_op *a = i < was->n ? &was->op[i] : NULL, *b = i < now->n ? &now->op[i] : NULL;

			if (a && b && kb_op_same(was, a, now, b))
				continue;
			if (a)
				nd = damage_add(dmg, nd, KB_DMG, a->box);
			if (b)
				nd = damage_add(dmg, nd, KB_DMG, b->box);
		}
	for (y = 0; y < BAND_H; y++) {		/* draw into the band buffer */
		rows[y] = fbrow[KB_DOCK_Y + y];
		fbrow[KB_DOCK_Y + y] = band + (size_t)y * SW;
	}
	for (int k = 0; k < nd; k++) {
		clip_set(dmg[k].x0, dmg[k].y0, dmg[k].x1, dmg[k].y1);
		for (int i = 0; i < now->n; i++)
			if (hits(&now->op[i].box, &clip))
				kb_op_draw(now, &now->op[i]);
	}
	for (y = 0; y < BAND_H; y++)
		fbrow[KB_DOCK_Y + y] = rows[y];
	clip_all();
	touch_y0 = ty0;
	touch_y1 = ty1;
	band_ok = 1;
	kb_cur ^= 1;
	if (how != KBD_KEYS || foreign) {	/* the screen's band is not the last one drawn: all of it */
		nd = 1;
		dmg[0] = full;
	}
	for (int k = 0; k < nd; k++) {		/* onto the screen (or the frame drawn off screen) */
		size_t n = sizeof(uint32_t) * (size_t)(dmg[k].x1 - dmg[k].x0);

		for (y = dmg[k].y0; y < dmg[k].y1; y++)
			memcpy(fbrow[y] + dmg[k].x0, band + (size_t)(y - KB_DOCK_Y) * SW + dmg[k].x0, n);
		touch(dmg[k].y0, dmg[k].y1);
	}
	if (how == KBD_FRAME) {		/* a full frame also shows what the keys draw above the band */
		clip_set(0, 0, SW, KB_DOCK_Y);
		for (int i = 0; i < now->n; i++)
			if (hits(&now->op[i].box, &clip))
				kb_op_draw(now, &now->op[i]);
		clip_all();
	}
	touch_guard_y = KB_DOCK_Y;
	touch_guard_hit = 0;
}

/* kb_text(): the editor's words are kb.* keys of LuxMenu's own catalog (domain ""), read by a
 * private copy of luxi18n.h. Its functions are renamed here, so luxterm's own catalog (opened with
 * lx_i18n_open() elsewhere) stays separate from this one. */
#undef LUXI18N_H
#define lx_i18n_open kb_i18n_open
#define LX kb_lx
#define lx_raw kb_lx_raw
#define lx_lang kb_lx_lang
#define lx_rtl kb_lx_rtl
#define lx_i18n_close kb_i18n_close
#define LUXI18N_IMPLEMENTATION
#include "../luxi18n.h"

const char *kb_text(const char *key)
{
	static int loaded;

	if (!key) {		/* a new editor: read the language again on the next word */
		loaded = 0;
		return "";
	}
	if (!loaded) {
		kb_i18n_open("");
		loaded = 1;
	}
	return kb_lx(key);
}
