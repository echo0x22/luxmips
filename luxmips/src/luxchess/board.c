/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxchess board: squares in the chosen theme, last move, check, the picked-up piece (lifted, on
 * orange), its legal moves (dots, rings; a faded copy where the frame stands), the frame (cyan,
 * breathing while it is your move), promotion choice, result card and the animated half turn. */
#include "ui.h"
#include <stdlib.h>
#include <string.h>

/* light and dark squares, chosen for a projector (a strong light/dark difference) */
const struct theme THEMES[NTHEMES] = {
	{ RGB(242, 224, 192), RGB(172, 120, 78) },  /* wood */
	{ RGB(238, 238, 210), RGB(112, 148, 80) },  /* tournament */
	{ RGB(228, 234, 238), RGB(116, 146, 170) }, /* ice */
};

void mark(int sq)
{
	if (sq >= 0 && sq < 128 && !OFFBOARD(sq))
		V.dirty_sq[sq] = 1;
}

int mirror(int sq)
{
	return SQ(7 - (sq & 7), 7 - (sq >> 4));
}

void sq_xy(int sq, int *x, int *y)
{
	int f = sq & 7, r = sq >> 4;
	*x = BX + (V.flipped ? 7 - f : f) * SQS;
	*y = BY + (V.flipped ? r : 7 - r) * SQS;
}

int xy_sq(int x, int y)
{
	if (x < BX || y < BY || x >= BX + BW || y >= BY + BW)
		return -1;
	int col = (x - BX) / SQS, row = (y - BY) / SQS;
	return V.flipped ? SQ(7 - col, row) : SQ(col, 7 - row);
}

static int target_kind(int sq) /* 0 no, 1 move, 2 capture */
{
	for (int i = 0; i < V.ntargets; i++)
		if (M_TO(V.targets[i]) == sq)
			return (V.targets[i] & MF_CAPTURE) ? 2 : 1;
	return 0;
}

int human_turn(void)
{
	return !G.result && (!G.vs_ai || G.pos.side == G.player);
}

int pulse_on(void)
{
	return human_turn() && !V.menu_open && !V.nd_open && !V.promo.open && !V.over_open && !V.spin.on;
}

static unsigned cursor_alpha(void)
{
	static int still = -1;
	if (still < 0)
		still = getenv("LUXCHESS_STILL") != NULL; /* tests: the same picture every time */
	if (!pulse_on() || still)
		return still ? 85 : 70;
	int k = (int)(now_ms() % 1400) * 256 / 1400; /* one breath in 1.4 s */
	int s = k <= 128 ? sin_k(k) : -sin_k(k - 128);
	return (unsigned)(85 + s * 45 / 16384);
}

static void square_base(int sq, int x, int y)
{
	int light = ((sq & 7) + (sq >> 4)) & 1;
	fill(x, y, SQS, SQS, light ? THEMES[V.theme].light : THEMES[V.theme].dark);
}

void draw_square(int sq)
{
	int x, y, f = sq & 7, r = sq >> 4;
	sq_xy(sq, &x, &y);
	int light = (f + r) & 1;
	square_base(sq, x, y);
	if (G.last_move && (sq == M_FROM(G.last_move) || sq == M_TO(G.last_move)))
		blend(x, y, SQS, SQS, C_LAST, 120);
	if (V.hint_move && (sq == M_FROM(V.hint_move) || sq == M_TO(V.hint_move)))
		blend(x, y, SQS, SQS, C_HINT, 150);
	int k = target_kind(sq);
	if (sq == V.selected)
		blend(x, y, SQS, SQS, C_PICK, 205);
	if (sq == V.cursor) /* a tint that breathes while it is your move: easy to find from the sofa */
		blend(x, y, SQS, SQS, C_CURSOR, cursor_alpha());
	if (sq == G.check_sq)
		glow(x + SQS / 2, y + SQS / 2, 46, C_RED, 240);
	uint32_t lab = light ? THEMES[V.theme].dark : THEMES[V.theme].light;
	char s[2] = { 0, 0 };
	if ((V.flipped ? r : 7 - r) == 7) {
		s[0] = (char)('a' + f);
		text(&f16, x + SQS - 14, y + SQS - 6, s, lab, 255);
	}
	if ((V.flipped ? 7 - f : f) == 0) {
		s[0] = (char)('1' + r);
		text(&f16, x + 5, y + 19, s, lab, 255);
	}
	int pc = G.pos.sq[sq];
	int hidden = V.mv.on && (sq == V.mv.hide[0] || (V.mv.n > 1 && sq == V.mv.hide[1]));
	if (pc && !hidden && sq == V.selected) { /* picked up: lifted, with a shadow under it */
		shadow_ellipse(x + SQS / 2, y + SQS - 12, 25, 8, 120);
		blit(piece80[pidx(pc)], 80, x, y - 7);
	} else if (pc && !hidden) {
		blit(piece80[pidx(pc)], 80, x, y);
	}
	if (k == 1 && sq == V.cursor) /* where the picked piece would stand */
		blit_faded(piece80[pidx(G.pos.sq[V.selected])], 80, x, y, 150);
	else if (k == 1)
		ring(x + SQS / 2, y + SQS / 2, 17, 0, C_DOT, 165);
	else if (k == 2 && sq == V.cursor) /* "this one would be taken": an orange ring inside the frame */
		ring(x + SQS / 2, y + SQS / 2, 31, 25, C_PICK, 255);
	else if (k == 2)
		ring(x + SQS / 2, y + SQS / 2, 40, 31, C_DOT, 165);
	if (sq == V.cursor) {
		round_frame(x, y, SQS, SQS, 10, 9, C_BLACK, 170);
		round_frame(x + 1, y + 1, SQS - 2, SQS - 2, 9, 7, C_CURSOR, 255);
	}
}

static void draw_promo(void)
{
	static const int kinds[4] = { QUEEN, KNIGHT, ROOK, BISHOP };
	int x, y;
	blend(BX, BY, BW, BW, C_BLACK, 130);
	sq_xy(V.promo.to, &x, &y);
	int step = y == BY ? SQS : -SQS;
	for (int i = 0; i < 4; i++, y += step) {
		round_rect(x + 3, y + 3, SQS - 6, SQS - 6, 37, RGB(248, 243, 234), 255);
		if (i == V.promo.row)
			round_frame(x, y, SQS, SQS, 40, 6, C_AMBER, 255);
		blit(piece80[(G.pos.side ? 6 : 0) + kinds[i] - 1], 80, x, y);
	}
}

static void result_text(const char **title, const char **sub)
{
	switch (G.result) {
	case GS_CHECKMATE: {
		int winner = G.pos.side ^ 8;
		*title = S(S_MATE);
		*sub = G.vs_ai ? S(winner == G.player ? S_YOU_WIN : S_AI_WINS) : S(winner == WHITE ? S_WINS_WHITE : S_WINS_BLACK);
		break;
	}
	case GS_STALEMATE:
		*title = S(S_STALEMATE);
		*sub = S(S_DRAW);
		break;
	case GS_DRAW_REPETITION:
		*title = S(S_DRAW);
		*sub = S(S_REPETITION);
		break;
	case GS_DRAW_FIFTY:
		*title = S(S_DRAW);
		*sub = S(S_FIFTY);
		break;
	default:
		*title = S(S_DRAW);
		*sub = S(S_MATERIAL);
	}
}

static void draw_over(void)
{
	static const struct lc_font *const big[] = { &f44, &f28 }, *const small[] = { &f28, &f24, &f20 };
	const char *title, *sub;
	const char *keys[4] = { "OK", S(S_NEWGAME), "BACK", S(S_TO_BOARD) };
	int w = 500, h = 236, x = BX + (BW - w) / 2, y = BY + (BW - h) / 2;
	char t1[128], t2[128];
	result_text(&title, &sub);
	const struct lc_font *tf = fit_font(big, 2, title, w - 40), *sf = fit_font(small, 3, sub, w - 40);
	title = fit_text(tf, title, w - 40, rtl, t1, sizeof(t1));
	sub = fit_text(sf, sub, w - 40, rtl, t2, sizeof(t2));
	blend(BX, BY, BW, BW, C_BLACK, 150);
	round_rect_ring(x - 8, y + 6, w + 16, h + 12, 28, C_BLACK, 110, x + 22, y + 22, w - 44, h - 44);
	round_rect(x, y, w, h, 22, C_CARD, 255);
	round_frame(x, y, w, h, 22, 2, C_AMBER, 200);
	text_c(tf, x + w / 2, y + 82, title, C_INK);
	text_c(sf, x + w / 2, y + 130, sub, C_AMBER);
	int cw = chips_w(keys, 2, &f20);
	if (cw > w - 40)
		cw = chips_w(keys, 2, &f16);
	chips(rtl ? x + (w + cw) / 2 : x + (w - cw) / 2, y + 196, w - 40, keys, 2, rtl);
}

static void board_frame_draw(void) /* the squares cover the inside: only the margin is drawn */
{
	int s[4];
	const int st[4][4] = { { BX - 18, BY - 18, BW + 36, 18 }, { BX - 18, BY + BW, BW + 36, 18 }, { BX - 18, BY, 18, BW },
			       { BX + BW, BY, 18, BW } };
	clip_save(s);
	for (int i = 0; i < 4; i++) {
		clip_restore(s);
		clip_and(st[i][0], st[i][1], st[i][2], st[i][3]);
		background();
		round_rect(BX - 12, BY - 6, BW + 24, BW + 20, 16, C_BLACK, 70);
		round_rect(BX - 5, BY - 3, BW + 10, BW + 10, 8, C_BLACK, 140);
	}
	clip_restore(s);
}

/* The margin never changes (the background gradient is made once at the start): drawn once into a
 * copy (190 KB) that every board redraw and every frame of the half turn copies back, instead of
 * two antialiased rounded rectangles over 47k pixels each time (~2.5M instructions a frame). */
#define FRAME_PX (2 * (BW + 36) * 18 + 2 * 18 * BW)
static void board_frame(void)
{
	static uint32_t *saved, bg[BW + 36];
	const int st[4][4] = { { BX - 18, BY - 18, BW + 36, 18 }, { BX - 18, BY + BW, BW + 36, 18 }, { BX - 18, BY, 18, BW },
			       { BX + BW, BY, 18, BW } };
	int s[4];
	clip_save(s); /* {x0, y0, x1, y1} */
	if (saved && memcmp(bg, bg_row + BY - 18, sizeof(bg))) {
		free(saved);
		saved = NULL;
	}
	if (!saved) { /* drawn in full (the clip holds the whole margin), then kept */
		board_frame_draw();
		if (s[0] > BX - 18 || s[1] > BY - 18 || s[2] < BX + BW + 18 || s[3] < BY + BW + 18 ||
		    !(saved = malloc(FRAME_PX * sizeof(*saved))))
			return;
		for (int i = 0, k = 0; i < 4; i++)
			for (int y = st[i][1]; y < st[i][1] + st[i][3]; y++, k += st[i][2])
				memcpy(saved + k, buf + y * SW + st[i][0], st[i][2] * sizeof(*saved));
		memcpy(bg, bg_row + BY - 18, sizeof(bg));
		return;
	}
	for (int i = 0, k = 0; i < 4; k += st[i][2] * st[i][3], i++) {
		int x0 = st[i][0] > s[0] ? st[i][0] : s[0], x1 = st[i][0] + st[i][2] < s[2] ? st[i][0] + st[i][2] : s[2];
		int y0 = st[i][1] > s[1] ? st[i][1] : s[1], y1 = st[i][1] + st[i][3] < s[3] ? st[i][1] + st[i][3] : s[3];
		for (int y = y0; y < y1 && x0 < x1; y++)
			copy_px(buf + y * SW + x0, saved + k + (y - st[i][1]) * st[i][2] + (x0 - st[i][0]), x1 - x0);
	}
}

/* the board turning: squares stay (a half turn maps every square onto one of its colour),
 * the pieces travel on circles around the centre and stay upright */
void draw_board_spin(int k)
{
	int c = cos_k(k), s = sin_k(k);
	set_clip(BX - 18, BY - 18, BW + 36, BW + 36);
	board_frame();
	fill_board(BX, BY, SQS, 8, THEMES[V.theme].light, THEMES[V.theme].dark); /* top left: light either way up */
	int cx = BX + BW / 2, cy = BY + BW / 2;
	int shrink = 16384 - s * 3 / 10; /* drawn in towards the centre mid-turn: the corners stay on the board */
	for (int sq = 0; sq < 128; sq++) {
		if (OFFBOARD(sq) || !G.pos.sq[sq])
			continue;
		int x, y;
		sq_xy(mirror(sq), &x, &y); /* where it was before the turn */
		int dx = (x + SQS / 2 - cx) * shrink / 16384, dy = (y + SQS / 2 - cy) * shrink / 16384;
		int nx = cx + (dx * c - dy * s) / 16384, ny = cy + (dx * s + dy * c) / 16384;
		blit(piece80[pidx(G.pos.sq[sq])], 80, nx - SQS / 2, ny - SQS / 2);
	}
	no_clip();
}

void draw_board(void)
{
	set_clip(BX - 18, BY - 18, BW + 36, BW + 36);
	board_frame();
	for (int r = 0; r < 8; r++)
		for (int f = 0; f < 8; f++)
			draw_square(SQ(f, r));
	for (int i = 0; V.mv.on && i < V.mv.n; i++)
		blit(piece80[V.mv.sprite[i]], 80, V.mv.x[i], V.mv.y[i]);
	if (V.promo.open)
		draw_promo();
	else if (V.over_open && !V.mv.on && !V.spin.on)
		draw_over();
	no_clip();
}
