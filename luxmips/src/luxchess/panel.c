/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxchess panel: title, the two players' cards (they follow the board: the side at the bottom of
 * the board is the bottom card), the moves with figurines, key hints; the game menu over it and
 * the new-game card over everything. */
#include "ui.h"
#include <stdio.h>
#include <string.h>

/* SAN with figurines: N B R Q K become small (white) pieces */
static int san_w(const char *s)
{
	int w = 0;
	char one[2] = { 0, 0 };
	for (; *s; s++) {
		if (strchr("NBRQK", *s)) {
			w += 26;
			continue;
		}
		one[0] = *s;
		w += text_w(&f24, one);
	}
	return w;
}

static int san_draw(int x, int y, const char *s, uint32_t c)
{
	static const char kinds[] = " PNBRQK";
	char one[2] = { 0, 0 };
	for (; *s; s++) {
		const char *k = strchr("NBRQK", *s);
		if (k) {
			blit(piece30[(int)(strchr(kinds, *s) - kinds) - 1], 30, x - 2, y - 24);
			x += 26;
			continue;
		}
		one[0] = *s;
		x = text(&f24, x, y, one, c, 255);
	}
	return x;
}

void build_menu(void)
{
	V.n_menu_rows = 0;
	V.menu_rows[V.n_menu_rows++] = MR_RESUME;
	V.menu_rows[V.n_menu_rows++] = MR_NEW;
	if (G.pos.nhist)
		V.menu_rows[V.n_menu_rows++] = MR_UNDO;
	if (human_turn())
		V.menu_rows[V.n_menu_rows++] = MR_HINT;
	V.menu_rows[V.n_menu_rows++] = G.vs_ai ? MR_LEVEL : MR_ROTATE;
	V.menu_rows[V.n_menu_rows++] = MR_FLIP;
	V.menu_rows[V.n_menu_rows++] = MR_THEME;
	V.menu_rows[V.n_menu_rows++] = MR_EXIT;
	if (V.menu_row >= V.n_menu_rows)
		V.menu_row = V.n_menu_rows - 1;
}

static void level_text(int lv, char *out, size_t cap)
{
	char num[12];
	snprintf(num, sizeof(num), "%d", lv);
	join(out, (int)cap, num, S(S_LEVEL_1 + lv - 1));
}

/* eight bars of growing height, filled up to the level; the first at x, the next step further
 * (step < 0: growing to the left, for right-to-left languages) */
static void level_bars(int x, int y, int lv, int focus, int step)
{
	for (int i = 0; i < NLEVELS; i++) {
		int h = 8 + i * 2;
		round_rect(x + i * step, y - h, 6, h, 2, i < lv ? (focus ? C_AMBER : C_TEXT) : C_LINE, 255);
	}
}

/* text from x, or ending at x when right to left; returns the x after it (before it, right to left) */
static int text_dir(const struct lc_font *f, int x, int y, const char *s, uint32_t c)
{
	if (!rtl)
		return text(f, x, y, s, c, 255);
	x -= text_w(f, s);
	text(f, x, y, s, c, 255);
	return x;
}

/* the label at the start of the row (the right end, right to left) and the value at the other end
 * between the arrows of left/right. Labels and values that do not fit get f20, then are cut. The
 * level row (bars) keeps x + 236 ... x + 305 for its bars (mirrored right to left). */
static void value_row(int x, int w, int yb, const char *label, const char *val, int sel, int bars)
{
	static const struct lc_font *const sizes[] = { &f24, &f20 };
	const char *lt = "\xe2\x80\xb9", *rt = "\xe2\x80\xba";
	const struct lc_font *lf = &f24, *vf = &f24;
	char lb[160], vb[160];
	int aw = 26 + 12 + text_w(&f24, lt), lmax, vmax; /* aw: the arrows around a chosen value */
	if (bars) {
		lmax = 236 - 34 - 12;
		vmax = w - 34 - aw - (236 + NLEVELS * 9 + 13);
		lf = fit_font(sizes, 2, label, lmax);
		if (val)
			vf = fit_font(sizes, 2, val, vmax);
	} else {
		int room = w - 68 - 16, lw = text_w(lf, label), vw = val ? text_w(vf, val) + aw : 0;
		if (lw + vw > room) {
			fit_note("smaller row", label);
			lf = vf = &f20;
			lw = text_w(lf, label);
			vw = val ? text_w(vf, val) + aw : 0;
		}
		lmax = room - (vw < room / 2 ? vw : room / 2);
		vmax = room - aw - (lw < lmax ? lw : lmax);
	}
	label = fit_text(lf, label, lmax, rtl, lb, sizeof(lb));
	if (val)
		val = fit_text(vf, val, vmax, rtl, vb, sizeof(vb));
	if (sel) {
		round_rect(x + 14, yb - 33, w - 28, 46, 12, C_AMBER, 40);
		round_rect(rtl ? x + w - 19 : x + 14, yb - 27, 5, 34, 2, C_AMBER, 255);
	}
	text_dir(lf, rtl ? x + w - 34 : x + 34, yb, label, sel ? C_INK : C_TEXT);
	if (!val)
		return;
	if (rtl) {
		int lx = x + 34;
		if (sel) {
			text(&f24, lx, yb, lt, C_AMBER, 255);
			lx += 26;
		}
		text(vf, lx, yb, val, sel ? C_AMBER : C_MUTE, 255);
		if (sel)
			text(&f24, lx + text_w(vf, val) + 12, yb, rt, C_AMBER, 255);
		return;
	}
	int rx = x + w - 34;
	if (sel) {
		text_r(&f24, rx, yb, rt, C_AMBER);
		rx -= 26;
	}
	text_r(vf, rx, yb, val, sel ? C_AMBER : C_MUTE);
	if (sel)
		text_r(&f24, rx - text_w(vf, val) - 12, yb, lt, C_AMBER);
}

void draw_menu(void)
{
	static const int labels[MR_N] = { S_RESUME, S_NEW, S_UNDO, S_HINT, S_LEVEL, S_ROTATE, S_FLIP, S_THEME, S_EXIT };
	char val[96], tb[128];
	build_menu();
	int x = PX - 24, w = PW + 48, h = 112 + V.n_menu_rows * 52 + 58, y = (SH - h) / 2;
	const char *keys[4] = { "OK", S(S_KEY_CHOOSE), "BACK", S(S_KEY_CLOSE) };
	round_rect_ring(x - 10, y + 8, w + 20, h + 14, 26, C_BLACK, 130, x + 20, y + 20, w - 40, h - 40);
	round_rect(x, y, w, h, 20, C_CARD, 255);
	round_frame(x, y, w, h, 20, 1, C_LINE, 255);
	text_dir(&f28, rtl ? x + w - 34 : x + 34, y + 54, fit_text(&f28, S(S_MENU), w - 68, rtl, tb, sizeof(tb)), C_INK);
	for (int i = 0; i < V.n_menu_rows; i++) {
		int row = V.menu_rows[i], yb = y + 112 + i * 52;
		const char *v = NULL;
		if (row == MR_LEVEL) {
			level_text(G.level, val, sizeof(val));
			v = val;
		} else if (row == MR_ROTATE) {
			v = S(G.rotate ? S_AUTO : S_OFF);
		} else if (row == MR_THEME) {
			v = S(S_THEME_0 + V.theme);
		}
		value_row(x, w, yb, S(labels[row]), v, i == V.menu_row, 0);
	}
	chips(rtl ? x + w - 34 : x + 34, y + h - 24, w - 68, keys, 2, rtl);
}

static int count_type(int color, int type)
{
	int n = 0;
	for (int sq = 0; sq < 128; sq++)
		if (!OFFBOARD(sq) && G.pos.sq[sq] == (color | type))
			n++;
	return n;
}

/* x of a box of width w on the card, mirrored when right to left */
static int mx(int x, int w)
{
	return rtl ? 2 * PX + PW - x - w : x;
}

/* a player's card: who, whose move, what they are up (pieces the other side lacks); mirrored
 * right to left */
void draw_card(int y0, int color)
{
	static const int order[5] = { QUEEN, ROOK, BISHOP, KNIGHT, PAWN };
	static const int value[7] = { 0, 1, 3, 3, 5, 9, 0 };
	int h = 98, active = !G.result && G.pos.side == color, opp = color ^ 8;
	int computer = G.vs_ai && color != G.player;
	char sub[160], nb[128], sb[160], plus[12];
	const char *name = G.vs_ai ? S(computer ? S_COMPUTER : S_YOU) : S(color == WHITE ? S_WHITE : S_BLACK);
	uint32_t sub_c = C_MUTE;

	/* material: what this side has more of */
	int up = 0, nshow = 0, shown[16];
	for (int i = 0; i < 5; i++) {
		int d = count_type(color, order[i]) - count_type(opp, order[i]);
		for (int k = 0; k < d && nshow < 16; k++)
			shown[nshow++] = order[i];
		up += (count_type(color, order[i]) - count_type(opp, order[i])) * value[order[i]];
	}
	snprintf(plus, sizeof(plus), "+%d", up);

	bg_box(PX, y0, PW, h, 18, C_WHITE, active ? 34 : 13);
	if (active) {
		round_frame(PX, y0, PW, h, 18, 2, C_AMBER, 230);
		round_rect(mx(PX + 2, 5), y0 + 20, 5, h - 40, 2, C_AMBER, 255);
	}
	int dx = rtl ? PX + PW - 38 : PX + 38, dy = y0 + 36;
	ring(dx, dy, 15, 0, color == WHITE ? RGB(248, 244, 236) : RGB(18, 16, 14), 255);
	ring(dx, dy, 15, 12, color == WHITE ? RGB(120, 110, 100) : RGB(196, 186, 172), 255);
	name = fit_text(&f28, name, PW - 66 - 22 - (up > 0 ? text_w(&f24, plus) + 12 : 0), rtl, nb, sizeof(nb));
	text_dir(&f28, rtl ? PX + PW - 66 : PX + 66, y0 + 46, name, C_INK);
	if (up > 0) {
		if (rtl)
			text(&f24, PX + 22, y0 + 44, plus, C_TEXT, 255);
		else
			text_r(&f24, PX + PW - 22, y0 + 44, plus, C_TEXT);
	}

	sub[0] = 0;
	if (G.result) {
		if (G.result == GS_CHECKMATE) {
			int won = (G.pos.side ^ 8) == color;
			snprintf(sub, sizeof(sub), "%s", S(won ? S_WINNER : S_LOST));
			sub_c = won ? C_AMBER : C_MUTE;
		} else {
			snprintf(sub, sizeof(sub), "%s", S(S_DRAW));
		}
	} else if (active && job_busy() && job_purpose() == P_MOVE) {
		static const char *const dots[4] = { "", ".", "..", "..." };
		const char *d = dots[(now_ms() / 400) % 4];
		snprintf(sub, sizeof(sub), "%s%s", rtl ? d : S(S_THINKING), rtl ? S(S_THINKING) : d);
		sub_c = C_AMBER;
	} else if (active && job_busy() && job_purpose() == P_HINT) {
		snprintf(sub, sizeof(sub), rtl ? "\xe2\x80\xa6%s" : "%s\xe2\x80\xa6", S(S_HINTING));
		sub_c = C_HINT;
	} else if (active) {
		const char *t = S(G.vs_ai ? S_YOUR_MOVE : S_TO_MOVE);
		if (G.check_sq >= 0)
			join(sub, sizeof(sub), t, S(S_CHECK));
		else
			snprintf(sub, sizeof(sub), "%s", t);
		sub_c = G.check_sq >= 0 ? C_RED : C_AMBER;
		if (G.check_sq >= 0)
			sub_c = RGB(255, 110, 96);
	} else if (computer) {
		level_text(G.level, sub, sizeof(sub));
	} else if (G.vs_ai) {
		snprintf(sub, sizeof(sub), "%s", S(color == WHITE ? S_WHITE : S_BLACK));
	}
	const char *st = fit_text(&f20, sub, PW - 66 - 22 - (nshow ? 16 + 30 + (nshow - 1) * 10 : 0), rtl, sb, sizeof(sb));
	int sx = text_dir(&f20, rtl ? PX + PW - 66 : PX + 66, y0 + 80, st, sub_c);

	/* the pieces this side is up, at the card's end, closer together when there are many */
	if (nshow) {
		int room = rtl ? sx - 16 - (PX + 22) : PX + PW - 22 - (sx + 16), step = 20;
		if (nshow * step > room)
			step = room / nshow > 10 ? room / nshow : 10;
		int x = PX + PW - 22 - 30 - (nshow - 1) * step;
		for (int i = 0; i < nshow; i++)
			blit(piece30[(opp ? 6 : 0) + shown[i] - 1], 30, mx(x + i * step, 30), y0 + 57);
	}
}

void draw_panel(void)
{
	char s[224], tb[128], sb[224];
	const char *keys[6] = { "OK", S(S_KEY_MOVE), "BACK", S(S_KEY_CANCEL), "PLAY", S(S_KEY_MENU) };
	set_clip(PX - 40, 0, SW - (PX - 40), SH);
	background();
	text_dir(&f44, rtl ? PX + PW : PX, 76, fit_text(&f44, S(S_TITLE), PW, rtl, tb, sizeof(tb)), C_INK);
	if (G.vs_ai) {
		char lv[96];
		level_text(G.level, lv, sizeof(lv));
		join(s, sizeof(s), S(S_VS_AI), lv);
	} else if (G.rotate) {
		join(s, sizeof(s), S(S_PVP), S(S_ROTATE));
	} else {
		snprintf(s, sizeof(s), "%s", S(S_PVP));
	}
	text_dir(&f20, rtl ? PX + PW : PX, 108, fit_text(&f20, s, PW, rtl, sb, sizeof(sb)), C_MUTE);

	/* the cards follow the board: the side at the bottom of the board is the bottom card */
	int bottom = V.flipped ? BLACK : WHITE;
	draw_card(130, bottom ^ 8);
	draw_card(546, bottom);

	/* moves */
	bg_box(PX, 240, PW, 294, 16, C_WHITE, 8);
	int rows = (G.pos.nhist + 1) / 2, first = rows > 8 ? rows - 8 : 0;
	for (int i = first; i < rows; i++) {
		int yb = 274 + (i - first) * 34;
		char num[16];
		snprintf(num, sizeof(num), "%d.", i + 1);
		text_r(&f20, PX + 54, yb, num, C_MUTE);
		for (int k = 0; k < 2; k++) {
			int ply = 2 * i + k;
			if (ply >= G.pos.nhist)
				break;
			int x = PX + 72 + k * 180, last = ply == G.pos.nhist - 1;
			if (last)
				round_rect(x - 9, yb - 26, san_w(G.sans[ply]) + 18, 34, 9, C_AMBER, 60);
			san_draw(x, yb, G.sans[ply], last ? C_INK : C_TEXT);
		}
	}

	chips(rtl ? PX + PW : PX, 682, SW - 24 - PX, keys, 3, rtl);
	no_clip();
}

void build_nd(void)
{
	V.n_nd_rows = 0;
	V.nd_rows[V.n_nd_rows++] = ND_OPP;
	if (NG.ai) {
		V.nd_rows[V.n_nd_rows++] = ND_LEVEL;
		V.nd_rows[V.n_nd_rows++] = ND_SIDE;
	} else {
		V.nd_rows[V.n_nd_rows++] = ND_ROTATE;
	}
	V.nd_rows[V.n_nd_rows++] = ND_START;
	if (V.nd_row >= V.n_nd_rows)
		V.nd_row = V.n_nd_rows - 1;
}

/* the note under "Turn the board": up to two lines */
static void draw_note(int x, int w, int yb, const char *s)
{
	char l1[192], l2[192], cut[192];
	wrap_text(&f20, s, w - 68, rtl, l1, l2, sizeof(l1));
	text_dir(&f20, rtl ? x + w - 34 : x + 34, yb, fit_text(&f20, l1, w - 68, rtl, cut, sizeof(cut)), C_MUTE);
	if (l2[0])
		text_dir(&f20, rtl ? x + w - 34 : x + 34, yb + 26, fit_text(&f20, l2, w - 68, rtl, cut, sizeof(cut)), C_MUTE);
}

void draw_newgame_card(void)
{
	static const struct lc_font *const button[] = { &f28, &f24, &f20 };
	char val[96], tb[128];
	build_nd();
	int w = 660, h = 452, x = (SW - w) / 2, y = (SH - h) / 2;
	const char *keys[6] = { "\xe2\x86\x90 \xe2\x86\x92", S(S_KEY_CHANGE), "OK", S(S_KEY_START), "BACK", S(S_KEY_CANCEL) };
	round_rect_ring(x - 10, y + 8, w + 20, h + 14, 30, C_BLACK, 130, x + 24, y + 24, w - 48, h - 48);
	round_rect(x, y, w, h, 24, C_CARD, 255);
	round_frame(x, y, w, h, 24, 1, C_LINE, 255);
	text_dir(&f44, rtl ? x + w - 34 : x + 34, y + 72, fit_text(&f44, S(S_NEWGAME), w - 68, rtl, tb, sizeof(tb)), C_INK);
	int yb = y + 142;
	for (int i = 0; i < V.n_nd_rows; i++) {
		int row = V.nd_rows[i], sel = i == V.nd_row;
		if (row == ND_START) {
			int bw = 320, bx = x + (w - bw) / 2, by = y + h - 132;
			const struct lc_font *bf = fit_font(button, 3, S(S_START_GAME), bw - 32);
			if (sel)
				round_rect(bx, by, bw, 58, 16, C_AMBER, 255);
			else
				round_frame(bx, by, bw, 58, 16, 2, C_MUTE, 255);
			text_c(bf, bx + bw / 2, by + 39, fit_text(bf, S(S_START_GAME), bw - 32, rtl, tb, sizeof(tb)),
			       sel ? RGB(30, 22, 10) : C_TEXT);
			continue;
		}
		const char *label = "", *v = val;
		if (row == ND_OPP) {
			label = S(S_OPP);
			v = S(NG.ai ? S_OPP_AI : S_OPP_FRIEND);
		} else if (row == ND_LEVEL) {
			label = S(S_LEVEL);
			level_text(NG.level, val, sizeof(val));
			level_bars(rtl ? x + w - 242 : x + 236, yb - 2, NG.level, sel, rtl ? -9 : 9);
		} else if (row == ND_SIDE) {
			label = S(S_MY_COLOR);
			v = S(NG.side == 0 ? S_WHITE : NG.side == 1 ? S_BLACK : S_RANDOM);
		} else if (row == ND_ROTATE) {
			label = S(S_ROTATE);
			v = S(NG.rotate ? S_AUTO : S_OFF);
		}
		value_row(x, w, yb, label, v, sel, row == ND_LEVEL);
		if (row == ND_ROTATE)
			draw_note(x, w, yb + 40, S(S_ROTATE_NOTE));
		yb += row == ND_ROTATE ? 100 : 60;
	}
	chips(rtl ? x + w - 34 : x + 34, y + h - 26, w - 68, keys, 3, rtl);
}
