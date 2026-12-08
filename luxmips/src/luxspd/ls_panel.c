/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxspd: the LuxMIPS system panel and the key legend, drawn straight into the framebuffer.
 *
 * System panel (rule for every LuxMIPS game; opened in ls_input.c): VOLUME (left/right on that
 * row or VOL-/VOL+ anywhere, OK/MUTE toggle mute; 30 cells, tick at 25 = unity, 26-30 boost),
 * RESUME, EXIT GAME (the game saves and ends). BACK, MENU or INPUT close it. Drawn over the
 * frozen picture, only when it changes.
 *
 * Legend: a dimmed box in the top corners naming the keys of the current situation (WALK or
 * POINTER in the dungeon, menus/windows; remote or controller, whichever was used last). It
 * shows for 4 s after the situation changes, and while INPUT (0.5 s) or the controller's
 * touchpad is held. */
#include "luxspd.h"
#include "../luxmenu/gamepad_focus.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"	/* only the level constants are used here */
#include "../luxvol/luxvol.h"
#pragma GCC diagnostic pop

#include <stdio.h>
#include <string.h>

#define C_KEY	RGB565(255, 196, 0)	/* amber: key names */
#define C_DOES	RGB565(222, 222, 222)	/* grey: what the key does */
#define C_DIM	RGB565(64, 64, 64)
#define C_PANEL	RGB565(8, 8, 8)
#define C_BOOST	RGB565(255, 70, 0)	/* red-orange: volume above unity */
#define C_HINT	RGB565(128, 128, 128)
#define LEGEND_MS	4000

int ls_ctx = -1, ls_ctx_pad;
static unsigned legend_key = ~0u;
static uint32_t legend_until;

void ls_context(int32_t what, int32_t pad)
{
	ls_ctx = what;
	ls_ctx_pad = pad;
}

void ls_status(void *text) { (void)text; }

void ls_legend_reset(void) { legend_key = ~0u; }

struct lline { const char *key, *does; };

static int line_h(void) { return ls_fb_h >= 300 ? 18 : 9; }

static void overlay_box(int right, int y0, const struct lline *l, int n)
{
	int i, w = 0, x0, gap = ls_fb_text_w(" ") + 2, lh = line_h(), pad = lh / 3;

	for (i = 0; i < n; i++) {
		int lw = ls_fb_text_w(l[i].key) + (l[i].does[0] ? gap + ls_fb_text_w(l[i].does) : 0);

		w = lw > w ? lw : w;
	}
	w += 2 * pad;
	x0 = right ? ls_fb_w - w - 4 : 4;
	ls_fb_dim(x0, y0, w, n * lh + 2 * pad);
	for (i = 0; i < n; i++) {
		ls_fb_text(x0 + pad, y0 + pad + i * lh, l[i].key, C_KEY);
		ls_fb_text(x0 + pad + ls_fb_text_w(l[i].key) + gap, y0 + pad + i * lh, l[i].does, C_DOES);
	}
}

/* \1\2\3\4 = D-pad arrows, \5\6\7\10 = cross circle square triangle (lc_font.h) */
static void draw_legend(int ctx, int pad)
{
	static const struct lline walk_l[] = { { "\1\2\3\4", "WALK" }, { "OK", "WAIT / PICK UP" }, { "PLAY", "QUICKSLOT 1" },
					       { "INPUT", "POINTER" } };
	static const struct lline walk_r[] = { { "MUTE", "BAG" }, { "VOL-+", "SLOT 2 / 1" }, { "BACK", "GAME MENU" },
					       { "HOLD MENU", "SYSTEM" } };
	static const struct lline ptr_l[] = { { "\1\2\3\4", "POINTER" }, { "OK", "CLICK / GO" }, { "PLAY", "EXAMINE" },
					      { "INPUT", "WALK" } };
	static const struct lline menu_l[] = { { "\1\2\3\4", "SELECT" }, { "OK", "CHOOSE" }, { "PLAY", "EXAMINE" } };
	static const struct lline menu_r[] = { { "BACK", "CLOSE" }, { "VOL-+", "SCROLL" }, { "MUTE", "BAG" },
					       { "HOLD MENU", "SYSTEM" } };
	static const struct lline system_r[] = { { "MENU", "SETTINGS" }, { "INPUT", "SOURCE" }, { "VOL-+", "VOLUME" },
	                                        { "MUTE", "MUTE" } };
	/* SPD's own controller bindings + instant L1/R1/L2/R2 quickslots 1..4 in dungeon */
	static const struct lline pad_l[] = { { "L STICK", "WALK" }, { "L3", "WAIT / PICK UP" }, { "R STICK", "POINTER" },
					      { "L1 R1", "SLOT 1 / 2" }, { "L2 R2", "SLOT 3 / 4" }, { "\5", "ATTACK" }, { "\6", "EXAMINE" } };
	static const struct lline pad_r[] = { { "\10", "BAG" }, { "\7", "ALL SLOTS" }, { "R2 (PTR)", "CLICK" },
					      { "OPTIONS", "MENU / CLOSE" }, { "CREATE", "JOURNAL" }, { "PS", "SYSTEM" },
					      { "TOUCHPAD", "HELP" } };
	int y0 = ls_fb_h / 4;

	if (pad) {
		overlay_box(0, y0, pad_l, 7);
		overlay_box(1, y0, pad_r, 7);
	} else if (luxmenu_game_managed()) {
		const struct lline *actions = ctx == LS_CTX_WALK ? walk_l : ctx == LS_CTX_POINTER ? ptr_l : menu_l;
		overlay_box(0, y0, actions, 3);
		overlay_box(1, y0, system_r, 4);
	} else if (ctx == LS_CTX_WALK) {
		overlay_box(0, y0, walk_l, 4);
		overlay_box(1, y0, walk_r, 4);
	} else if (ctx == LS_CTX_POINTER) {
		overlay_box(0, y0, ptr_l, 4);
		overlay_box(1, y0, walk_r, 4);
	} else {
		overlay_box(0, y0, menu_l, 3);
		overlay_box(1, y0, menu_r, 4);
	}
}

/* over every presented frame: due after a change of situation, or while help is held */
int ls_legend_visible(void)
{
	unsigned key = (unsigned)(ls_ctx & 7) | (unsigned)ls_ctx_pad << 3;
	uint32_t now = ls_now_ms();

	if (ls_ctx < 0)
		return 0;
	if (key != legend_key) {
		legend_key = key;
		legend_until = now + LEGEND_MS;
	}
	return ls_input_help() || (int32_t)(legend_until - now) > 0;
}

void ls_legend_draw(void)
{
	draw_legend(ls_ctx, ls_ctx_pad);
}

/* Drawn over the frozen game picture when something changed (never every frame). */
void ls_panel_draw(int sel, int level, int muted)
{
	static const char *const items[LS_PANEL_ITEMS] = { "VOLUME", "RESUME", "EXIT GAME" };
	int s = ls_fb_h >= 300 ? 2 : 1, cw = 6 * s;		/* volume cell pitch */
	int w = LUXVOL_MAX * cw + 40 * s, h = 96 * s;
	int x0 = (ls_fb_w - w) / 2, y0 = (ls_fb_h - h) / 2, bx = x0 + (w - LUXVOL_MAX * cw) / 2;
	int i, cell;
	char num[24];

	ls_fb_fill(x0, y0, w, h, C_PANEL);
	ls_fb_fill(x0, y0, w, s, C_KEY); ls_fb_fill(x0, y0 + h - s, w, s, C_KEY);
	ls_fb_fill(x0, y0, s, h, C_KEY); ls_fb_fill(x0 + w - s, y0, s, h, C_KEY);
	ls_fb_text(x0 + (w - ls_fb_text_w("SYSTEM")) / 2, y0 + 7 * s, "SYSTEM", C_KEY);
	for (i = 0; i < LS_PANEL_ITEMS; i++) {
		int y = y0 + 24 * s + (i ? 14 * s + i * 14 * s : 0);

		if (i == sel)
			ls_fb_text(bx - 10 * s, y, ">", C_KEY);
		ls_fb_text(bx, y, items[i], i == sel ? C_KEY : C_DOES);
	}
	/* 30 cells, a white tick at unity (25), the boost cells 26-30 in red-orange */
	for (cell = 1; cell <= LUXVOL_MAX; cell++) {
		int on = !muted && cell <= level;

		ls_fb_fill(bx + (cell - 1) * cw, y0 + 36 * s, cw - s, 6 * s, on ? (cell > LUXVOL_UNITY ? C_BOOST : C_KEY) : C_DIM);
	}
	ls_fb_fill(bx + LUXVOL_UNITY * cw - s, y0 + 34 * s, s, 10 * s, RGB565(255, 255, 255));
	if (muted)
		snprintf(num, sizeof(num), "MUTED");
	else
		snprintf(num, sizeof(num), "%d", level);
	ls_fb_text(bx + LUXVOL_MAX * cw - s - ls_fb_text_w(num), y0 + 24 * s, num, sel == 0 ? C_KEY : C_DOES);
	ls_fb_text(x0 + (w - ls_fb_text_w("ALSO: MENU THEN INPUT")) / 2, y0 + h - 12 * s, "ALSO: MENU THEN INPUT", C_HINT);
}
