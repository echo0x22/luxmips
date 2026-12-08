/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxarcade snake: steer the snake to the food, it grows by one each time and gets a little faster;
 * a bonus appears after every fifth bite and fades after six seconds. Running into the snake itself
 * ends the game; so does a wall, unless the walls wrap around (the pause card's "Walls" row: the snake
 * leaves on one side and comes back on the other; the board's frame glows mint, its own best score). The body is beads in two shades of mint (alternating by square, so they
 * never have to be redrawn as the snake moves: a step changes four squares at most), the head has
 * eyes that look where it goes. Keys: arrows steer (two turns can wait), BACK or PLAY pause. */
#include "arcade.h"
#include <stdio.h>
#include <string.h>

#define COLS 32
#define ROWS 16
#define CELL 36
#define OX ((SW - COLS * CELL) / 2)
#define OY 104
#define MAXN (COLS * ROWS)

enum { S_READY, S_RUN, S_DYING, S_OVER };
enum { W_SOLID, W_WRAP };
static const int WALL_NAMES[2] = { T_WALLS_SOLID, T_WALLS_WRAP };
static const int DX[4] = { 0, 1, 0, -1 }, DY[4] = { -1, 0, 1, 0 }; /* up right down left = mask bits 1 2 4 8 */

static struct {
	short x[MAXN], y[MAXN];        /* the body, a ring: head at (head), tail at (head - len + 1) */
	int head, len, grow, dir, queue[2], nq;
	int fx, fy, bx, by, bonus_on, bites, state, frame;
	long score, best;
	int wrap;
	uint64_t step_at, anim_at, pulse_at, bonus_until, paused_at;
	unsigned char occ[ROWS][COLS];
} Z;

/* every tile in two versions, one per board tone: the board is a quiet checkerboard */
static struct tile empty[2], body[2][16], head_t[2][4], tail_t[2][4], food[2][8], bonus[2][8], dead[2], crash[2];
static const uint32_t TONE[2] = { RGB(17, 15, 14), RGB(22, 20, 18) };
#define SNAKE_A RGB(70, 222, 160)
#define SNAKE_B RGB(46, 186, 140)

/* ---------------------------------------------------------------- tiles */
static void paint_empty(int p)
{
	tile_begin(CELL, CELL);
	fill(0, 0, CELL, CELL, TONE[p]);
}

/* a bead: the core square, bridges to the connected sides (mask: 1 up, 2 right, 4 down, 8 left) */
static void bead(int mask, int inset, uint32_t c, int shine)
{
	int a = inset, b = CELL - inset, w = b - a;
	if (mask & 1) fill(a + 3, 0, w - 6, a + 4, shade(c, 230));
	if (mask & 4) fill(a + 3, b - 4, w - 6, CELL - b + 4, shade(c, 230));
	if (mask & 8) fill(0, a + 3, a + 4, w - 6, shade(c, 230));
	if (mask & 2) fill(b - 4, a + 3, CELL - b + 4, w - 6, shade(c, 230));
	rr_vgrad(a, a, w, w, w / 3, shade(c, 290), shade(c, 200));
	if (shine)
		round_rect(a + w / 4, a + 3, w / 2, w / 3, w / 6, C_WHITE, 52);
}

static void snake_init(void)
{
	for (int p = 0; p < 2; p++) {
		paint_empty(p);
		empty[p] = tile_end();
		for (int m = 0; m < 16; m++) {
			paint_empty(p);
			bead(m, 5, p ? SNAKE_B : SNAKE_A, 1);
			body[p][m] = tile_end();
		}
		for (int d = 0; d < 4; d++) {
			paint_empty(p);
			glow(CELL / 2, CELL / 2, CELL * 3 / 4, SNAKE_A, 40);
			bead(1 << ((d + 2) % 4), 3, RGB(110, 240, 186), 1); /* the neck joins behind it */
			/* eyes, set towards where it goes */
			int ex = CELL / 2 + DX[d] * 6, ey = CELL / 2 + DY[d] * 6, px = -DY[d] * 7, py = DX[d] * 7;
			for (int s = -1; s <= 1; s += 2) {
				int cx = ex + s * px, cy = ey + s * py;
				round_rect(cx - 4, cy - 4, 9, 9, 4, RGB(250, 250, 244), 255);
				round_rect(cx - 2 + DX[d] * 2, cy - 2 + DY[d] * 2, 5, 5, 2, RGB(16, 22, 20), 255);
			}
			head_t[p][d] = tile_end();
			paint_empty(p);
			bead(1 << d, 10, p ? SNAKE_B : SNAKE_A, 0); /* the tail: a small bead joined towards the body */
			tail_t[p][d] = tile_end();
		}
		for (int k = 0; k < 8; k++) {
			int pulse = k < 4 ? k : 8 - k, r = 9 + pulse;
			paint_empty(p);
			glow(CELL / 2, CELL / 2, CELL / 2 + pulse * 2, C_AMBER, (unsigned)(60 + pulse * 14));
			rr_vgrad(CELL / 2 - r, CELL / 2 - r, 2 * r, 2 * r, r, RGB(255, 214, 110), RGB(255, 140, 30));
			round_rect(CELL / 2 - r / 2, CELL / 2 - r + 3, r, r * 2 / 3, r / 3, C_WHITE, 90);
			fill(CELL / 2 + 1, CELL / 2 - r - 4, 2, 5, RGB(120, 200, 90)); /* a stalk */
			food[p][k] = tile_end();
			paint_empty(p);
			glow(CELL / 2, CELL / 2, CELL / 2 + pulse * 3, RGB(176, 120, 255), (unsigned)(80 + pulse * 16));
			ring(CELL / 2, CELL / 2, 14 + pulse / 2, 11 + pulse / 2, RGB(214, 186, 255), 220);
			rr_vgrad(CELL / 2 - 8, CELL / 2 - 8, 16, 16, 8, RGB(236, 220, 255), RGB(150, 96, 255));
			bonus[p][k] = tile_end();
		}
		paint_empty(p);
		bead(0, 5, p ? RGB(84, 80, 76) : RGB(100, 96, 90), 0);
		dead[p] = tile_end();
		paint_empty(p);
		glow(CELL / 2, CELL / 2, CELL, C_RED, 90);
		bead(0, 3, RGB(240, 70, 56), 1);
		crash[p] = tile_end();
	}
}

/* ---------------------------------------------------------------- drawing */
static int seg(int i) /* ring index of the i-th segment from the head */
{
	return (Z.head - i + MAXN) % MAXN;
}

static int dir_to(int ax, int ay, int bx, int by) /* the side of (a) that (b) is on */
{
	int dx = bx - ax, dy = by - ay;
	if (dx > 1 || dx < -1) /* neighbours across an open wall: b is beyond the other edge */
		dx = dx > 0 ? -1 : 1;
	if (dy > 1 || dy < -1)
		dy = dy > 0 ? -1 : 1;
	return dx > 0 ? 1 : dx < 0 ? 3 : dy > 0 ? 2 : 0;
}

static void draw_seg(int i)
{
	int k = seg(i), x = Z.x[k], y = Z.y[k], p = (x + y) & 1;
	const struct tile *t;
	if (Z.state >= S_DYING && i < Z.frame)
		t = i == 0 ? &crash[p] : &dead[p];
	else if (i == 0)
		t = &head_t[p][Z.dir];
	else if (i == Z.len - 1) {
		int n = seg(i - 1);
		t = &tail_t[p][dir_to(x, y, Z.x[n], Z.y[n])];
	} else {
		int a = seg(i - 1), b = seg(i + 1);
		t = &body[p][(1 << dir_to(x, y, Z.x[a], Z.y[a])) | (1 << dir_to(x, y, Z.x[b], Z.y[b]))];
	}
	tile_draw(t, OX + x * CELL, OY + y * CELL);
	dirty(OX + x * CELL, OY + y * CELL, CELL, CELL);
}

/* the tile set of square (x, y): its board tone */
#define AT(set, x, y) (&(set)[((x) + (y)) & 1])

static void draw_at(int x, int y, const struct tile *t)
{
	tile_draw(t, OX + x * CELL, OY + y * CELL);
	dirty(OX + x * CELL, OY + y * CELL, CELL, CELL);
}

static int pulse(void)
{
	return (int)(now_ms() / 90 % 8);
}

static void draw_status(void)
{
	char v[32];
	int x = SW - 80, y = 83;
	back(560, 40, SW - 560, 48);
	fmt_num(v, sizeof(v), Z.best > Z.score ? Z.best : Z.score);
	x -= text_w(&f28, v);
	text(&f28, x, y, v, Z.score > 0 && Z.score >= Z.best ? C_GOLD : C_MUTE, 255);
	x -= text_w(&f20, T(T_BEST)) + 12;
	text(&f20, x, y - 1, T(T_BEST), C_MUTE, 255);
	fmt_num(v, sizeof(v), Z.score);
	x -= 48 + text_w(&f28, v);
	text(&f28, x, y, v, C_AMBER, 255);
	x -= text_w(&f20, T(T_SCORE)) + 12;
	text(&f20, x, y - 1, T(T_SCORE), C_MUTE, 255);
	snprintf(v, sizeof(v), "%d", Z.len);
	x -= 48 + text_w(&f28, v);
	text(&f28, x, y, v, C_INK, 255);
	x -= text_w(&f20, T(T_LENGTH)) + 12;
	text(&f20, x, y - 1, T(T_LENGTH), C_MUTE, 255);
	dirty(560, 40, SW - 560, 48);
}

/* what never changes for a wall setting: painted once into back()'s layer */
static void snake_static(void)
{
	title_bar(T_SNAKE, NULL);
	round_rect(OX - 14, OY - 14, COLS * CELL + 28, ROWS * CELL + 28, 20, C_BLACK, 90);
	round_rect(OX - 10, OY - 10, COLS * CELL + 20, ROWS * CELL + 20, 16, RGB(36, 32, 29), 255);
	if (Z.wrap) { /* open walls: a mint glow along the frame */
		round_frame(OX - 12, OY - 12, COLS * CELL + 24, ROWS * CELL + 24, 18, 3, C_MINT, 70);
		round_frame(OX - 10, OY - 10, COLS * CELL + 20, ROWS * CELL + 20, 16, 2, C_MINT, 200);
	} else {
		round_frame(OX - 10, OY - 10, COLS * CELL + 20, ROWS * CELL + 20, 16, 1, C_LINE, 255);
	}
	for (int y = 0; y < ROWS; y++)
		for (int x = 0; x < COLS; x++)
			tile_draw(AT(empty, x, y), OX + x * CELL, OY + y * CELL);
	int x = chip(OX, SH - 12, "← ↑ → ↓", T(T_K_TURN));
	chip(x, SH - 12, key_name(A_ALT), T(T_K_PAUSE));
	char walls[64];
	snprintf(walls, sizeof(walls), "%s: %s", T(T_WALLS), T(WALL_NAMES[Z.wrap]));
	text_r(&f20, OX + COLS * CELL, SH - 13, walls, Z.wrap ? C_MINT : C_MUTE);
}

static void snake_draw(void)
{
	look_static(Z.wrap, snake_static);
	back(0, 0, SW, SH); /* the board is empty there */
	for (int i = 0; i < Z.len; i++)
		draw_seg(i);
	if (Z.state < S_DYING) {
		draw_at(Z.fx, Z.fy, &food[(Z.fx + Z.fy) & 1][pulse()]);
		if (Z.bonus_on)
			draw_at(Z.bx, Z.by, &bonus[(Z.bx + Z.by) & 1][pulse()]);
	}
	draw_status();
	dirty(0, 0, SW, SH);
}

/* ---------------------------------------------------------------- the game */
/* a free square for the food or the bonus (not on the snake, not on the other one) */
static void place(int *px, int *py)
{
	int x, y;
	do {
		x = (int)(rnd() % COLS);
		y = (int)(rnd() % ROWS);
	} while (Z.occ[y][x] || (x == Z.fx && y == Z.fy) || (Z.bonus_on && x == Z.bx && y == Z.by));
	*px = x;
	*py = y;
}

static long step_ms(void)
{
	long ms = 150 - 3L * (Z.len - 4);
	return ms < 70 ? 70 : ms;
}

static void snake_start(void)
{
	memset(&Z, 0, sizeof(Z));
	Z.len = 4;
	Z.dir = 1;
	for (int i = 0; i < Z.len; i++) {
		Z.x[i] = (short)(COLS / 2 - 6 + i);
		Z.y[i] = ROWS / 2;
		Z.occ[Z.y[i]][Z.x[i]] = 1;
	}
	Z.head = Z.len - 1;
	Z.fx = Z.fy = -1;
	place(&Z.fx, &Z.fy);
	Z.wrap = snake_game.option == W_WRAP;
	Z.best = best_get(Z.wrap ? "snake_wrap" : "snake");
	Z.state = S_READY;
	Z.step_at = now_ms() + 900;
	rep_delay = 100000; /* a held arrow does not repeat: one press, one turn */
	rep_rate = 100000;
}

static void die(void)
{
	Z.state = S_DYING;
	Z.frame = 0;
	Z.anim_at = now_ms() + 120;
	draw_seg(0);
}

static void step(void)
{
	if (Z.nq) {
		Z.dir = Z.queue[0];
		Z.queue[0] = Z.queue[1];
		Z.nq--;
	}
	int hx = Z.x[Z.head] + DX[Z.dir], hy = Z.y[Z.head] + DY[Z.dir];
	if (Z.wrap) { /* out on one side, in on the other */
		hx = (hx + COLS) % COLS;
		hy = (hy + ROWS) % ROWS;
	}
	int tk = seg(Z.len - 1), eats = hx == Z.fx && hy == Z.fy, bonus_eat = Z.bonus_on && hx == Z.bx && hy == Z.by;
	int grows = Z.grow > 0 || eats || bonus_eat;
	if (hx < 0 || hx >= COLS || hy < 0 || hy >= ROWS ||
	    (Z.occ[hy][hx] && !(hx == Z.x[tk] && hy == Z.y[tk] && !grows))) {
		Z.frame = 1;
		die();
		return;
	}
	if (!grows) { /* the tail moves on */
		Z.occ[Z.y[tk]][Z.x[tk]] = 0;
		draw_at(Z.x[tk], Z.y[tk], AT(empty, Z.x[tk], Z.y[tk]));
	} else {
		if (Z.grow > 0)
			Z.grow--;
		Z.len++;
	}
	Z.head = (Z.head + 1) % MAXN;
	Z.x[Z.head] = (short)hx;
	Z.y[Z.head] = (short)hy;
	Z.occ[hy][hx] = 1;
	draw_seg(0);
	draw_seg(1);
	draw_seg(Z.len - 1);
	if (eats) {
		Z.score += 10;
		Z.bites++;
		place(&Z.fx, &Z.fy);
		draw_at(Z.fx, Z.fy, &food[(Z.fx + Z.fy) & 1][pulse()]);
		if (Z.bites % 5 == 0 && !Z.bonus_on) {
			place(&Z.bx, &Z.by);
			Z.bonus_on = 1;
			Z.bonus_until = now_ms() + 6000;
		}
		draw_status();
	}
	if (bonus_eat) {
		Z.score += 50;
		Z.bonus_on = 0;
		Z.grow += 2;
		draw_status();
	}
}

static void snake_action(int a)
{
	if (a == A_BACK || a == A_ALT) {
		pause_open();
		return;
	}
	if (Z.state >= S_DYING)
		return;
	int d = a == A_UP ? 0 : a == A_RIGHT ? 1 : a == A_DOWN ? 2 : a == A_LEFT ? 3 : -1;
	if (d < 0)
		return;
	int last = Z.nq ? Z.queue[Z.nq - 1] : Z.dir;
	if (d == last || d == (last + 2) % 4 || Z.nq == 2)
		return;
	Z.queue[Z.nq++] = d;
	if (Z.state == S_READY) { /* the first arrow starts it at once */
		Z.state = S_RUN;
		Z.step_at = now_ms();
	}
}

static long snake_tick(uint64_t now)
{
	if (Z.state == S_READY && now >= Z.step_at)
		Z.state = S_RUN;
	if (Z.state == S_RUN && now >= Z.step_at) {
		step();
		Z.step_at = now + (uint64_t)step_ms();
	}
	if (Z.state < S_DYING && now >= Z.pulse_at) { /* the food breathes; the bonus blinks before it goes */
		draw_at(Z.fx, Z.fy, &food[(Z.fx + Z.fy) & 1][pulse()]);
		if (Z.bonus_on) {
			const struct tile *e = AT(empty, Z.bx, Z.by);
			if (now >= Z.bonus_until) {
				Z.bonus_on = 0;
				draw_at(Z.bx, Z.by, e);
			} else if (Z.bonus_until - now < 2000 && (now / 160) % 2) {
				draw_at(Z.bx, Z.by, e);
			} else {
				draw_at(Z.bx, Z.by, &bonus[(Z.bx + Z.by) & 1][pulse()]);
			}
		}
		Z.pulse_at = now + 90;
	}
	if (Z.state == S_DYING && now >= Z.anim_at) {
		if (Z.frame < Z.len) { /* grey from the head to the tail */
			int n = Z.len > 40 ? 3 : 1;
			for (int i = 0; i < n && Z.frame < Z.len; i++)
				draw_seg(Z.frame++);
			Z.anim_at = now + 28;
		} else {
			char big[32];
			int rec = Z.score > Z.best;
			if (rec)
				best_put(Z.wrap ? "snake_wrap" : "snake", Z.score);
			fmt_num(big, sizeof(big), Z.score);
			Z.state = S_OVER;
			game_over(0, Z.score, rec ? Z.score : Z.best, rec, big, T(T_CRASH));
			return -1;
		}
	}
	uint64_t next = Z.state == S_DYING ? Z.anim_at : Z.pulse_at;
	if (Z.state <= S_RUN && Z.step_at < next)
		next = Z.step_at;
	return next > now ? (long)(next - now) : 0;
}

static void snake_paused(int on)
{
	uint64_t now = now_ms();
	if (on) {
		Z.paused_at = now;
		return;
	}
	Z.step_at += now - Z.paused_at;
	Z.bonus_until += now - Z.paused_at;
	Z.anim_at += now - Z.paused_at;
}

struct game snake_game = { "snake", T_SNAKE, snake_init, snake_start, snake_draw, snake_action, snake_tick,
			   snake_paused, W_SOLID, T_WALLS, WALL_NAMES, 2, NULL };


#ifdef LUXARCADE_RULES_TEST
/* tools/rules_test.c: the rules, without a screen */
#include <stdio.h>
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "snake: " __VA_ARGS__); fputc('\n', stderr); fails++; } } while (0)
int snake_test(void)
{
	int fails = 0;
	snake_start();
	int hx = Z.x[Z.head], hy = Z.y[Z.head];
	Z.fx = hx + 2;
	Z.fy = hy;
	step();
	CHECK(Z.x[Z.head] == hx + 1 && Z.len == 4, "a step right: head %d, length %d", Z.x[Z.head], Z.len);
	step();
	CHECK(Z.len == 5 && Z.score == 10, "eating: length %d, score %ld", Z.len, Z.score);
	snake_action(A_LEFT); /* straight back: ignored */
	CHECK(Z.nq == 0, "a turn back was queued");
	snake_action(A_UP);
	snake_action(A_LEFT);
	CHECK(Z.nq == 2, "two turns should wait, %d did", Z.nq);
	snake_start();
	Z.state = S_RUN;
	for (int i = 0; i < COLS && Z.state == S_RUN; i++)
		step();
	CHECK(Z.state == S_DYING, "the wall did not stop it (state %d)", Z.state);
	snake_game.option = W_WRAP;
	snake_start();
	Z.state = S_RUN;
	int y0 = Z.y[Z.head];
	for (int i = 0; i < COLS + 3 && Z.state == S_RUN; i++)
		step();
	CHECK(Z.state == S_RUN && Z.y[Z.head] == y0, "open walls: it should go round (state %d)", Z.state);
	CHECK(Z.x[Z.head] == (COLS / 2 - 3 + COLS + 3) % COLS, "open walls: head at %d", Z.x[Z.head]);
	snake_action(A_UP);
	for (int i = 0; i < ROWS + 1 && Z.state == S_RUN; i++)
		step();
	CHECK(Z.state == S_RUN && Z.y[Z.head] == (y0 - ROWS - 1 + 2 * ROWS) % ROWS, "open walls, up through the top: y %d", Z.y[Z.head]);
	snake_game.option = W_SOLID;
	snake_start();
	Z.len = 5; /* a loop: up, left, down runs into itself */
	for (int i = 0; i < 5; i++) {
		int k = seg(i);
		Z.x[k] = (short)(10 - i);
		Z.y[k] = 5;
		Z.occ[5][10 - i] = 1;
	}
	Z.dir = 1;
	Z.state = S_RUN;
	snake_action(A_DOWN);
	step();
	snake_action(A_LEFT);
	step();
	snake_action(A_UP);
	step();
	CHECK(Z.state == S_DYING, "running into itself did not end it");
	return fails;
}
#endif
