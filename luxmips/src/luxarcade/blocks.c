/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxarcade blocks: shapes of four squares fall into a 10 x 20 well; a full row clears. Rotation
 * with wall kicks in the usual modern way (3 x 3 and 4 x 4 boxes), the shapes dealt from shuffled
 * bags of seven, a ghost where the shape will land, half a second before it locks (a move or a turn
 * on the ground gives it again, up to 15 times). The look is LuxMIPS's: glassy tiles in the menu's
 * warm colours, a dark well, panels left and right.
 * Keys: left/right move, OK turns (ALT2 the other way), up drops, down falls faster, BACK or PLAY pause. */
#include "arcade.h"
#include <stdio.h>
#include <string.h>

#define COLS 10
#define ROWS 22                /* two hidden rows on top where the shapes appear */
#define HID 2
#define CELL 32
#define BX ((SW - COLS * CELL) / 2)
#define BY 40
#define BH ((ROWS - HID) * CELL)
#define NB 7

/* the seven shapes in their spawn orientation, (x, y) in a box of size BOX[] */
static const signed char SHAPES[NB][4][2] = {
	{ { 0, 1 }, { 1, 1 }, { 2, 1 }, { 3, 1 } }, /* I */
	{ { 1, 0 }, { 2, 0 }, { 1, 1 }, { 2, 1 } }, /* O */
	{ { 1, 0 }, { 0, 1 }, { 1, 1 }, { 2, 1 } }, /* T */
	{ { 1, 0 }, { 2, 0 }, { 0, 1 }, { 1, 1 } }, /* S */
	{ { 0, 0 }, { 1, 0 }, { 1, 1 }, { 2, 1 } }, /* Z */
	{ { 0, 0 }, { 0, 1 }, { 1, 1 }, { 2, 1 } }, /* J */
	{ { 2, 0 }, { 0, 1 }, { 1, 1 }, { 2, 1 } }, /* L */
};
static const int BOX[NB] = { 4, 4, 3, 3, 3, 3, 3 };
/* LuxMIPS's colours, one per shape */
static const uint32_t COLOR[NB] = {
	RGB(240, 84, 150),  /* I rose */
	RGB(52, 214, 168),  /* O mint */
	RGB(255, 176, 46),  /* T amber */
	RGB(64, 166, 255),  /* S sky */
	RGB(170, 222, 64),  /* Z lime */
	RGB(255, 112, 82),  /* J coral */
	RGB(160, 112, 255), /* L violet */
};
/* wall kicks, (dx, dy) with y down: [rotation before][0 clockwise, 1 counter-clockwise][try] */
static const signed char KICK[4][2][5][2] = {
	{ { { 0, 0 }, { -1, 0 }, { -1, -1 }, { 0, 2 }, { -1, 2 } }, { { 0, 0 }, { 1, 0 }, { 1, -1 }, { 0, 2 }, { 1, 2 } } },
	{ { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, -2 }, { 1, -2 } }, { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, -2 }, { 1, -2 } } },
	{ { { 0, 0 }, { 1, 0 }, { 1, -1 }, { 0, 2 }, { 1, 2 } }, { { 0, 0 }, { -1, 0 }, { -1, -1 }, { 0, 2 }, { -1, 2 } } },
	{ { { 0, 0 }, { -1, 0 }, { -1, 1 }, { 0, -2 }, { -1, -2 } }, { { 0, 0 }, { -1, 0 }, { -1, 1 }, { 0, -2 }, { -1, -2 } } },
};
static const signed char KICK_I[4][2][5][2] = {
	{ { { 0, 0 }, { -2, 0 }, { 1, 0 }, { -2, 1 }, { 1, -2 } }, { { 0, 0 }, { -1, 0 }, { 2, 0 }, { -1, -2 }, { 2, 1 } } },
	{ { { 0, 0 }, { -1, 0 }, { 2, 0 }, { -1, -2 }, { 2, 1 } }, { { 0, 0 }, { 2, 0 }, { -1, 0 }, { 2, -1 }, { -1, 2 } } },
	{ { { 0, 0 }, { 2, 0 }, { -1, 0 }, { 2, -1 }, { -1, 2 } }, { { 0, 0 }, { 1, 0 }, { -2, 0 }, { 1, 2 }, { -2, -1 } } },
	{ { { 0, 0 }, { 1, 0 }, { -2, 0 }, { 1, 2 }, { -2, -1 } }, { { 0, 0 }, { -2, 0 }, { 1, 0 }, { -2, 1 }, { 1, -2 } } },
};

enum { ST_FALL, ST_CLEAR, ST_DEAD, ST_OVER };
static struct {
	unsigned char grid[ROWS][COLS];  /* 0 empty, 1 + shape */
	int type, rot, x, y;             /* the falling shape */
	int bag[NB], bag_n, queue[3];
	int state, frame, clear_rows[4], n_clear, resets;
	long score, lines, level, best;
	uint64_t fall_at, lock_at, anim_at, popup_until, paused_at, trail_until;
	char popup[48];                  /* shown under the left panel, "" none */
	int trail_x[4], trail_y0, trail_y1, trail_type, n_trail; /* the streak a drop leaves */
} B;

static struct tile gem[NB], gem_m[NB], gem_s[NB], ghost[NB], empty, flash[5], dead;

/* ---------------------------------------------------------------- shapes */
static void cells(int type, int rot, int out[4][2])
{
	int n = BOX[type];
	for (int i = 0; i < 4; i++) {
		int x = SHAPES[type][i][0], y = SHAPES[type][i][1];
		for (int r = 0; r < (type == 1 ? 0 : rot); r++) { /* clockwise in the box; O does not turn */
			int t = x;
			x = n - 1 - y;
			y = t;
		}
		out[i][0] = x;
		out[i][1] = y;
	}
}

static int fits(int type, int rot, int x, int y)
{
	int c[4][2];
	cells(type, rot, c);
	for (int i = 0; i < 4; i++) {
		int cx = x + c[i][0], cy = y + c[i][1];
		if (cx < 0 || cx >= COLS || cy >= ROWS || (cy >= 0 && B.grid[cy][cx]))
			return 0;
	}
	return 1;
}

static int deal(void)
{
	if (!B.bag_n) {
		for (int i = 0; i < NB; i++)
			B.bag[i] = i;
		for (int i = NB - 1; i > 0; i--) {
			int j = (int)(rnd() % (uint32_t)(i + 1)), t = B.bag[i];
			B.bag[i] = B.bag[j];
			B.bag[j] = t;
		}
		B.bag_n = NB;
	}
	return B.bag[--B.bag_n];
}

static long gravity(void)
{
	static const int MS[] = { 800, 717, 633, 550, 467, 383, 300, 217, 150, 117, 100, 90, 83, 75, 67, 58, 50 };
	int l = (int)B.level - 1;
	return MS[l < 17 ? l : 16];
}

static int ghost_y(void)
{
	int y = B.y;
	while (fits(B.type, B.rot, B.x, y + 1))
		y++;
	return y;
}

/* ---------------------------------------------------------------- tiles */
static void paint_gem(int s, uint32_t c, uint32_t under, int grid)
{
	tile_begin(s, s);
	fill(0, 0, s, s, under);
	if (grid) {
		fill(s - 1, 0, 1, s, C_GRID);
		fill(0, s - 1, s, 1, C_GRID);
	}
	int m = s >= 30 ? 2 : 1, w = s - 2 * m - (grid ? 1 : 0), r = s / 5;
	round_rect(m, m + 1, w, w, r, C_BLACK, 70);                          /* a shadow under it */
	rr_vgrad(m, m, w, w, r, shade(c, 316), shade(c, 168));                  /* the glass */
	round_rect(m + 2, m + 2, w - 4, w * 9 / 20, r - 1, C_WHITE, 46);       /* the shine on top */
	round_frame(m, m, w, w, r, 1, shade(c, 120), 210);                    /* a darker rim */
	fill(m + r, m + 1, w - 2 * r, 1, mix_c(shade(c, 330), C_WHITE, 150)); /* the lit top edge */
	round_rect(m + w / 2 - w / 6, m + w / 2 - w / 6, w / 3, w / 3, w / 6, C_WHITE, 26); /* a glint */
}

static void paint_empty(void)
{
	tile_begin(CELL, CELL);
	fill(0, 0, CELL, CELL, C_BOARD);
	fill(CELL - 1, 0, 1, CELL, C_GRID);
	fill(0, CELL - 1, CELL, 1, C_GRID);
	fill(CELL / 2 - 1, CELL / 2 - 1, 2, 2, RGB(30, 27, 25));
}

static void blocks_init(void)
{
	for (int i = 0; i < NB; i++) {
		paint_gem(CELL, COLOR[i], C_BOARD, 1);
		gem[i] = tile_end();
		paint_gem(26, COLOR[i], C_PANEL, 0);
		gem_m[i] = tile_end();
		paint_gem(20, COLOR[i], C_PANEL, 0);
		gem_s[i] = tile_end();
		paint_empty();
		round_rect(3, 3, CELL - 7, CELL - 7, 6, COLOR[i], 26);
		round_frame(3, 3, CELL - 7, CELL - 7, 6, 2, COLOR[i], 150);
		ghost[i] = tile_end();
	}
	paint_empty();
	empty = tile_end();
	for (int k = 0; k < 5; k++) { /* a cleared row: white heat, then gone */
		static const unsigned A[5] = { 255, 220, 160, 90, 36 };
		paint_empty();
		round_rect(2, 2, CELL - 5, CELL - 5, 6, k < 2 ? C_WHITE : RGB(255, 236, 200), A[k]);
		glow(CELL / 2, CELL / 2, CELL, C_WHITE, A[k] / 3);
		flash[k] = tile_end();
	}
	paint_gem(CELL, RGB(92, 86, 80), C_BOARD, 1);
	dead = tile_end();
}

/* ---------------------------------------------------------------- drawing */
static const struct tile *shown[ROWS][COLS]; /* the tile each square of the screen's well shows, NULL: not known */

/* Only the squares whose tile changed are drawn and go to the screen (a move: the shape's and its
 * ghost's old and new squares), as one rectangle per run of changed rows. The squares under a
 * drop's fading streak are drawn and blended again in every frame of it. */
static void draw_well(void)
{
	int g[4][2], a[4][2], gy = B.state == ST_FALL ? ghost_y() : -99, run = -1, rx0 = 0, rx1 = 0;
	int streak = B.n_trail && now_ms() < B.trail_until;
	unsigned sa = streak ? (unsigned)(B.trail_until - now_ms()) * 70 / 120 : 0;
	const struct tile *want[ROWS][COLS];
	unsigned char lit[ROWS][COLS]; /* squares under the streak (not under the shape or its ghost) */
	cells(B.type, B.rot, a);
	memcpy(g, a, sizeof(g));
	memset(lit, 0, sizeof(lit));
	for (int y = HID; y < ROWS; y++) {
		int dead_row = B.state >= ST_DEAD && y >= ROWS - B.frame;
		for (int x = 0; x < COLS; x++) {
			const struct tile *t = &empty;
			if (B.grid[y][x])
				t = dead_row ? &dead : &gem[B.grid[y][x] - 1];
			want[y][x] = t;
		}
	}
	if (B.state == ST_CLEAR) /* a cleared row: white heat, then gone */
		for (int i = 0; i < B.n_clear; i++)
			for (int x = 0; x < COLS; x++)
				want[B.clear_rows[i]][x] = &flash[B.frame < 5 ? B.frame : 4];
	for (int i = 0; i < (streak ? B.n_trail : 0); i++) /* a drop: a fading streak above where it landed */
		for (int y = B.trail_y0 < HID ? HID : B.trail_y0; y < B.trail_y1; y++)
			lit[y][B.trail_x[i]] = 1;
	if (B.state == ST_FALL) { /* the ghost and the shape are drawn over the streak */
		for (int i = 0; i < 4; i++)
			if (gy + g[i][1] >= HID && gy != B.y)
				want[gy + g[i][1]][B.x + g[i][0]] = &ghost[B.type], lit[gy + g[i][1]][B.x + g[i][0]] = 0;
		for (int i = 0; i < 4; i++)
			if (B.y + a[i][1] >= HID)
				want[B.y + a[i][1]][B.x + a[i][0]] = &gem[B.type], lit[B.y + a[i][1]][B.x + a[i][0]] = 0;
	}
	set_clip(BX, BY, COLS * CELL, BH);
	for (int y = HID; y <= ROWS; y++) {
		int lo = COLS, hi = -1;
		for (int x = 0; y < ROWS && x < COLS; x++) {
			if (!lit[y][x] && shown[y][x] == want[y][x])
				continue;
			tile_draw(want[y][x], BX + x * CELL, BY + (y - HID) * CELL);
			if (lit[y][x])
				blend(BX + x * CELL + 6, BY + (y - HID) * CELL, CELL - 13, CELL, COLOR[B.trail_type], sa);
			shown[y][x] = lit[y][x] ? NULL : want[y][x];
			lo = x < lo ? x : lo;
			hi = x;
		}
		if (hi >= 0 && run < 0) { /* a run of changed rows starts */
			run = y;
			rx0 = lo, rx1 = hi;
		} else if (hi >= 0) {
			rx0 = lo < rx0 ? lo : rx0;
			rx1 = hi > rx1 ? hi : rx1;
		} else if (run >= 0) {
			dirty(BX + rx0 * CELL, BY + (run - HID) * CELL, (rx1 - rx0 + 1) * CELL, (y - run) * CELL);
			run = -1;
		}
	}
	no_clip();
}

#define LX 120
#define LY 150
#define LW 270
#define LH 440
#define RX (BX + COLS * CELL + 60)
#define RY 150
#define RW 250
#define RH 300

/* The left panel's numbers. When only numbers changed (a soft drop: the score), only their glyphs'
 * rectangles are put back from back()'s layer (the empty panel) and drawn again; else the whole
 * panel and the line under it. */
static int left_known; /* the screen shows left_v / left_c / left_pop */
static char left_v[4][32], left_pop[48];
static uint32_t left_c[4];

static void draw_left(void)
{
	char v[4][32];
	uint32_t c[4] = { C_AMBER, C_INK, C_INK, B.score > 0 && B.score >= B.best ? C_GOLD : C_MUTE };
	static const int LBL[4] = { T_SCORE, T_LINES, T_LEVEL, T_BEST };
	int bb[4][4], n = 0;
	fmt_num(v[0], sizeof(v[0]), B.score);
	fmt_num(v[1], sizeof(v[1]), B.lines);
	snprintf(v[2], sizeof(v[2]), "%ld", B.level);
	fmt_num(v[3], sizeof(v[3]), B.best > B.score ? B.best : B.score);
	for (int i = 0; i < 4 && left_known && !strcmp(left_pop, B.popup); i++) {
		int y = LY + 50 + 104 * i, a[4], b[4];
		if (!strcmp(v[i], left_v[i]) && c[i] == left_c[i])
			continue;
		text_ext(&f44, LX + 28, y + 50, left_v[i], a);
		text_ext(&f44, LX + 28, y + 50, v[i], b);
		int *r = bb[n++];
		r[0] = a[0] < b[0] ? a[0] : b[0], r[1] = a[1] < b[1] ? a[1] : b[1];
		r[2] = a[2] > b[2] ? a[2] : b[2], r[3] = a[3] > b[3] ? a[3] : b[3];
		if (r[0] < LX + 20 || r[2] > LX + LW - 20 || r[1] < y + 10 || r[3] > y + 80) { /* near another text */
			n = -1;
			break;
		}
	}
	if (left_known && n >= 0 && !strcmp(left_pop, B.popup)) {
		for (int i = 0, k = 0; i < 4; i++) {
			if (!strcmp(v[i], left_v[i]) && c[i] == left_c[i])
				continue;
			int *r = bb[k++];
			if (r[2] > r[0] && r[3] > r[1]) {
				back(r[0], r[1], r[2] - r[0], r[3] - r[1]);
				text(&f44, LX + 28, LY + 100 + 104 * i, v[i], c[i], 255);
				dirty(r[0], r[1], r[2] - r[0], r[3] - r[1]);
			}
			memcpy(left_v[i], v[i], sizeof(v[i]));
			left_c[i] = c[i];
		}
		return;
	}
	back(LX - 10, LY - 10, LW + 20, SH - LY); /* the empty panel (look_static) */
	for (int i = 0; i < 4; i++) {
		stat_box(LX + 30, LY + 50 + 104 * i, LBL[i], v[i], c[i]);
		memcpy(left_v[i], v[i], sizeof(v[i]));
		left_c[i] = c[i];
	}
	if (B.popup[0])
		text_c(&f28, LX + LW / 2, LY + LH + 60, B.popup, C_GOLD);
	snprintf(left_pop, sizeof(left_pop), "%s", B.popup);
	left_known = 1;
	dirty(LX - 10, LY - 10, LW + 20, SH - LY);
}

static void draw_next(void)
{
	back(RX + 20, RY + 60, RW - 40, RH - 70); /* the panel (look_static) where the shapes go (x 73..177, y 86..272) */
	for (int k = 0; k < 3; k++) {
		int type = B.queue[k], c[4][2], s = k ? 20 : 26, minx = 9, maxx = 0, miny = 9, maxy = 0;
		const struct tile *t = k ? &gem_s[type] : &gem_m[type];
		cells(type, 0, c);
		for (int i = 0; i < 4; i++) {
			minx = c[i][0] < minx ? c[i][0] : minx;
			maxx = c[i][0] > maxx ? c[i][0] : maxx;
			miny = c[i][1] < miny ? c[i][1] : miny;
			maxy = c[i][1] > maxy ? c[i][1] : maxy;
		}
		int cx = RX + RW / 2, cy = RY + (k == 0 ? 112 : k == 1 ? 192 : 252);
		int ox = cx - (maxx - minx + 1) * s / 2, oy = cy - (maxy - miny + 1) * s / 2;
		for (int i = 0; i < 4; i++)
			tile_draw(t, ox + (c[i][0] - minx) * s, oy + (c[i][1] - miny) * s);
	}
	dirty(RX + 20, RY + 60, RW - 40, RH - 70);
}

/* what never changes: painted once into back()'s layer */
static void blocks_static(void)
{
	static const int K[] = { A_LEFT, T_K_MOVE, A_OK, T_K_ROTATE, A_UP, T_K_DROP, A_DOWN, T_K_FASTER, A_ALT, T_K_PAUSE };
	title_bar(T_BLOCKS, NULL);
	round_rect(BX - 14, BY - 14, COLS * CELL + 28, BH + 28, 20, C_BLACK, 90);
	round_rect(BX - 10, BY - 10, COLS * CELL + 20, BH + 20, 16, RGB(36, 32, 29), 255);
	round_frame(BX - 10, BY - 10, COLS * CELL + 20, BH + 20, 16, 1, C_LINE, 255);
	for (int y = HID; y < ROWS; y++) /* the empty well */
		for (int x = 0; x < COLS; x++)
			tile_draw(&empty, BX + x * CELL, BY + (y - HID) * CELL);
	panel_card(LX, LY, LW, LH);
	panel_card(RX, RY, RW, RH);
	text(&f20, RX + 28, RY + 44, T(T_NEXT), C_MUTE, 255);
	hints(RX + 4, RY + RH + 64, K, 5);
}

static void blocks_draw(void)
{
	look_static(0, blocks_static);
	back(0, 0, SW, SH);
	for (int y = HID; y < ROWS; y++)
		for (int x = 0; x < COLS; x++)
			shown[y][x] = &empty;
	left_known = 0;
	draw_well();
	draw_left();
	draw_next();
	dirty(0, 0, SW, SH);
}

/* ---------------------------------------------------------------- the game */
static void spawn(void)
{
	B.type = B.queue[0];
	B.queue[0] = B.queue[1];
	B.queue[1] = B.queue[2];
	B.queue[2] = deal();
	B.rot = 0;
	B.x = 3;
	B.y = B.type == 0 ? -1 : 0;
	B.resets = 0;
	B.lock_at = 0;
	B.fall_at = now_ms() + gravity();
	B.state = ST_FALL;
	if (!fits(B.type, B.rot, B.x, B.y)) { /* no room at the top: the end */
		B.state = ST_DEAD;
		B.frame = 0;
		B.anim_at = now_ms() + 300;
	}
	draw_next();
}

static void blocks_start(void)
{
	memset(&B, 0, sizeof(B));
	B.level = 1;
	B.best = best_get("blocks");
	for (int i = 0; i < 3; i++)
		B.queue[i] = deal();
	rep_delay = 170;
	rep_rate = 45;
	spawn();
}

static void lock_piece(void)
{
	int c[4][2];
	cells(B.type, B.rot, c);
	for (int i = 0; i < 4; i++)
		if (B.y + c[i][1] >= 0)
			B.grid[B.y + c[i][1]][B.x + c[i][0]] = (unsigned char)(B.type + 1);
	B.n_clear = 0;
	for (int y = 0; y < ROWS; y++) {
		int n = 0;
		for (int x = 0; x < COLS; x++)
			n += B.grid[y][x] != 0;
		if (n == COLS)
			B.clear_rows[B.n_clear++] = y;
	}
	if (B.n_clear) {
		static const int PTS[5] = { 0, 100, 300, 500, 800 };
		static const int POP[5] = { 0, 0, T_DOUBLE, T_TRIPLE, T_QUAD };
		long level = B.level;
		B.score += PTS[B.n_clear] * B.level;
		B.lines += B.n_clear;
		B.level = 1 + B.lines / 10;
		B.popup[0] = 0;
		if (B.level > level)
			snprintf(B.popup, sizeof(B.popup), T(T_LEVEL_UP), B.level);
		else if (POP[B.n_clear])
			snprintf(B.popup, sizeof(B.popup), "%s", T(POP[B.n_clear]));
		B.popup_until = B.popup[0] ? now_ms() + 1600 : 0;
		B.state = ST_CLEAR;
		B.frame = 0;
		B.anim_at = now_ms() + 40;
		draw_well();
		draw_left();
		return;
	}
	draw_left();
	spawn();
	draw_well();
}

static void collapse(void)
{
	for (int i = 0; i < B.n_clear; i++) {
		int r = B.clear_rows[i];
		memmove(B.grid[1], B.grid[0], (size_t)r * COLS);
		memset(B.grid[0], 0, COLS);
	}
	B.n_clear = 0;
	spawn();
	draw_well();
}

static int on_ground(void)
{
	return !fits(B.type, B.rot, B.x, B.y + 1);
}

static void moved(void)
{
	if (on_ground() && B.resets < 15) {
		B.lock_at = now_ms() + 500;
		B.resets++;
	} else if (!on_ground()) {
		B.lock_at = 0;
	}
	draw_well();
}

static void turn(int ccw)
{
	int to = (B.rot + (ccw ? 3 : 1)) % 4;
	if (B.type == 1)
		return;
	for (int k = 0; k < 5; k++) {
		const signed char *d = B.type == 0 ? KICK_I[B.rot][ccw][k] : KICK[B.rot][ccw][k];
		if (fits(B.type, to, B.x + d[0], B.y + d[1])) {
			B.rot = to;
			B.x += d[0];
			B.y += d[1];
			moved();
			return;
		}
	}
}

static void blocks_action(int a)
{
	if (a == A_BACK || a == A_ALT) {
		pause_open();
		return;
	}
	if (B.state != ST_FALL)
		return;
	switch (a) {
	case A_LEFT:
	case A_RIGHT:
		if (fits(B.type, B.rot, B.x + (a == A_LEFT ? -1 : 1), B.y)) {
			B.x += a == A_LEFT ? -1 : 1;
			moved();
		}
		break;
	case A_DOWN:
		if (fits(B.type, B.rot, B.x, B.y + 1)) {
			B.y++;
			B.score += 1;
			B.fall_at = now_ms() + gravity();
			moved();
			draw_left();
		}
		break;
	case A_UP: {
		int y = ghost_y(), c[4][2];
		cells(B.type, B.rot, c);
		B.n_trail = 0;
		for (int i = 0; i < 4; i++) { /* one streak per column the shape covers, down to its top square there */
			int k = 0;
			while (k < B.n_trail && B.trail_x[k] != B.x + c[i][0])
				k++;
			if (k == B.n_trail)
				B.trail_x[B.n_trail++] = B.x + c[i][0];
		}
		int top = 9;
		for (int i = 0; i < 4; i++)
			top = c[i][1] < top ? c[i][1] : top;
		B.trail_y0 = B.y + top;
		B.trail_y1 = y + top;
		B.trail_type = B.type;
		B.trail_until = y > B.y + 1 ? now_ms() + 120 : 0;
		B.score += 2L * (y - B.y);
		B.y = y;
		lock_piece();
		break;
	}
	case A_OK:
		turn(0);
		break;
	case A_ALT2:
		turn(1);
		break;
	}
}

static long until(uint64_t t, uint64_t now)
{
	return t > now ? (long)(t - now) : 0;
}

static long blocks_tick(uint64_t now)
{
	long next = -1;
	if (B.popup[0] && now >= B.popup_until) {
		B.popup[0] = 0;
		draw_left();
	}
	if (B.popup[0])
		next = until(B.popup_until, now);
	if (B.n_trail) { /* the streak fades in three steps */
		if (now >= B.trail_until)
			B.n_trail = 0;
		draw_well();
		if (B.n_trail)
			next = next < 0 || 40 < next ? 40 : next;
	}
	if (B.state == ST_FALL) {
		if (now >= B.fall_at) {
			if (fits(B.type, B.rot, B.x, B.y + 1)) {
				B.y++;
				B.fall_at = now + gravity();
				if (on_ground() && !B.lock_at)
					B.lock_at = now + 500;
				draw_well();
			} else {
				if (!B.lock_at)
					B.lock_at = now + 500;
				B.fall_at = now + gravity();
			}
		}
		if (B.state == ST_FALL && B.lock_at && now >= B.lock_at) {
			if (on_ground())
				lock_piece();
			else
				B.lock_at = 0;
		}
		if (B.state == ST_FALL) {
			long t = until(B.fall_at, now);
			if (B.lock_at && until(B.lock_at, now) < t)
				t = until(B.lock_at, now);
			next = next < 0 || t < next ? t : next;
			return next;
		}
	}
	if (B.state == ST_CLEAR) {
		if (now >= B.anim_at) {
			if (++B.frame >= 6)
				collapse();
			else {
				B.anim_at = now + 40;
				draw_well();
			}
		}
	} else if (B.state == ST_DEAD) {
		if (now >= B.anim_at) {
			if (B.frame < ROWS - HID) {
				B.frame++;
				B.anim_at = now + 30;
				draw_well();
			} else {
				char big[32];
				int rec = B.score > B.best;
				if (rec)
					best_put("blocks", B.score);
				fmt_num(big, sizeof(big), B.score);
				B.state = ST_OVER;
				game_over(0, B.score, rec ? B.score : B.best, rec, big, NULL);
				return next;
			}
		}
	}
	if (B.state == ST_CLEAR || B.state == ST_DEAD) {
		long t = until(B.anim_at, now);
		next = next < 0 || t < next ? t : next;
	}
	return next;
}

static void blocks_paused(int on)
{
	uint64_t now = now_ms();
	if (on) {
		B.paused_at = now;
		return;
	}
	uint64_t d = now - B.paused_at;
	B.fall_at += d;
	if (B.lock_at)
		B.lock_at += d;
	if (B.popup_until)
		B.popup_until += d;
	B.anim_at += d;
}

struct game blocks_game = { "blocks", T_BLOCKS, blocks_init, blocks_start, blocks_draw, blocks_action, blocks_tick,
			    blocks_paused, 0, 0, NULL, 0, NULL };


#ifdef LUXARCADE_RULES_TEST
/* tools/rules_test.c: the rules, without a screen */
#include <stdio.h>
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "blocks: " __VA_ARGS__); fputc('\n', stderr); fails++; } } while (0)
int blocks_test(void)
{
	int fails = 0;
	for (int t = 0; t < NB; t++) {
		int a[4][2], b[4][2];
		cells(t, 0, a);
		for (int r = 0; r < 4; r++) {
			cells(t, r, b);
			for (int i = 0; i < 4; i++)
				CHECK(b[i][0] >= 0 && b[i][0] < BOX[t] && b[i][1] >= 0 && b[i][1] < BOX[t], "shape %d turn %d leaves its box", t, r);
		}
		cells(t, 4, b);
		CHECK(!memcmp(a, b, sizeof(a)), "shape %d: four turns are not a full turn", t);
	}
	blocks_start();
	B.type = 2; /* T pointing right, flat against the left wall: turning needs the kick to the right */
	B.rot = 1;
	B.x = -1;
	B.y = 10;
	CHECK(fits(2, 1, -1, 10), "T at the wall does not fit");
	turn(0);
	CHECK(B.rot == 2 && B.x == 0, "T turned at the wall: rot %d x %d (expected 2, 0)", B.rot, B.x);
	blocks_start();
	for (int x = 0; x < COLS - 1; x++)
		B.grid[ROWS - 1][x] = 1;
	B.type = 0; /* I upright in the last column */
	B.rot = 1;
	B.x = COLS - 3;
	B.y = 2;
	blocks_action(A_UP);
	CHECK(B.state == ST_CLEAR && B.n_clear == 1 && B.lines == 1, "a full row did not clear (state %d, rows %d)", B.state, B.n_clear);
	CHECK(B.score == 100 + 2L * (ROWS - 4 - 2), "score %ld after a drop and a line", B.score);
	collapse();
	CHECK(B.grid[ROWS - 1][COLS - 1] && !B.grid[ROWS - 1][0], "the row above did not come down");
	int seen[NB] = { 0 };
	B.bag_n = 0;
	for (int i = 0; i < 2 * NB; i++)
		seen[deal()]++;
	for (int t = 0; t < NB; t++)
		CHECK(seen[t] == 2, "two bags dealt shape %d %d times", t, seen[t]);
	return fails;
}
#endif
