/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxarcade mines: open every square without a mine. A number tells how many of the eight
 * neighbours hide one; a flag marks a mine you are sure of; OK on a number whose flags are all
 * placed opens the rest around it. The first square opened is never a mine (nor its neighbours):
 * the mines are laid only then. Fields: 9 x 9 with 10 mines, 16 x 16 with 40, 30 x 16 with 99.
 * Opening spreads in rings, a lost game sets the mines off one after another from the one hit.
 * Keys: arrows move, OK opens, PLAY (or a gamepad's square) flags, BACK pauses. */
#include "arcade.h"
#include <stdio.h>
#include <string.h>

#define MAXW 30
#define MAXH 16
#define TOP 108
static const int FW[3] = { 9, 16, 30 }, FH[3] = { 9, 16, 16 }, FN[3] = { 10, 40, 99 }, FS[3] = { 56, 36, 36 };
static const int NAMES[3] = { T_EASY, T_MEDIUM, T_HARD };
static const uint32_t NUM[9] = { 0, RGB(96, 180, 255), RGB(70, 220, 160), RGB(255, 112, 90), RGB(176, 132, 255),
				 RGB(255, 182, 52), RGB(60, 212, 222), RGB(246, 104, 172), RGB(204, 198, 190) };

enum { M_READY, M_PLAY, M_OPENING, M_LOST, M_WON, M_OVER };
static struct {
	int w, h, n, s, ox, oy, opt;
	unsigned char mine[MAXH][MAXW], open[MAXH][MAXW], flag[MAXH][MAXW], near[MAXH][MAXW];
	int cx, cy, state, flags, opened, hit_x, hit_y;
	uint64_t t0, elapsed, paused_at, anim_at, breath_at;
	short order[MAXW * MAXH][2];        /* opening rings / mines going off, in order */
	unsigned char ring[MAXW * MAXH];
	int n_order, done;
	long best;
} M;

/* the opened squares in two tones (a quiet checkerboard, easier to count along) */
struct cellset {
	struct tile covered, flag, open[2], num[2][9], mine[2], hit, wrong, gold;
};
static struct cellset TS[3];

/* ---------------------------------------------------------------- tiles */
static void paint_open(int s, int p)
{
	tile_begin(s, s);
	fill(0, 0, s, s, p ? RGB(25, 22, 20) : RGB(19, 17, 16));
	fill(s - 1, 0, 1, s, C_GRID);
	fill(0, s - 1, s, 1, C_GRID);
	fill(0, 0, s - 1, 1, RGB(14, 12, 11)); /* a little inset under the row above */
}

static void paint_covered(int s)
{
	int m = s >= 50 ? 3 : 2, w = s - 2 * m - 1, r = s / 6;
	tile_begin(s, s);
	fill(0, 0, s, s, C_BOARD);
	round_rect(m, m + 1, w, w, r, C_BLACK, 80);
	rr_vgrad(m, m, w, w, r, RGB(84, 77, 70), RGB(50, 46, 42));
	round_rect(m + 2, m + 2, w - 4, w * 2 / 5, r - 1, C_WHITE, 22);
	fill(m + r, m + 1, w - 2 * r, 1, RGB(120, 112, 102));
	round_frame(m, m, w, w, r, 1, RGB(36, 33, 30), 200);
}

static void flag_on(int s, uint32_t cloth)
{
	int px = s * 36 / 100, top = s * 22 / 100, bot = s * 76 / 100, pw = s / 16 + 1, ph = s * 30 / 100, pl = s * 38 / 100;
	glow(px + pl / 2, top + ph / 2, s / 3, cloth, 60);
	for (int y = 0; y <= ph; y++) { /* the pennant: a triangle off the pole, widest in the middle */
		int d = y <= ph / 2 ? y : ph - y;
		fill(px + pw, top + y, pl * d * 2 / ph, 1, lerp_c(shade(cloth, 290), shade(cloth, 196), (unsigned)(y * 256 / ph)));
	}
	fill(px, top, pw, bot - top, RGB(232, 222, 208));                                        /* the pole */
	round_rect(px - s / 7, bot - pw, s * 2 / 7 + pw, pw + 1, pw / 2 + 1, RGB(200, 190, 176), 255); /* its foot */
}

static int sin256(int a) /* sin of a full turn in 256 steps, Q14 */
{
	a &= 255;
	return a <= 128 ? sin_k(a) : -sin_k(a - 128);
}

static void mine_on(int s)
{
	int c = s / 2, r = s * 21 / 100, k = s / 11 + 1;
	glow(c, c, s / 2, RGB(255, 90, 60), 70);
	for (int i = 0; i < 8; i++) { /* eight spikes */
		int dx = sin256(i * 32 + 64) * (r + s / 10) >> 14, dy = sin256(i * 32) * (r + s / 10) >> 14;
		round_rect(c + dx - k / 2, c + dy - k / 2, k, k, k / 2, RGB(44, 42, 48), 255);
	}
	round_rect(c - r, c - r, 2 * r, 2 * r, r, RGB(34, 32, 38), 255);
	round_rect(c - r / 2, c - r / 2, r / 2 + 1, r / 2 + 1, r / 4 + 1, RGB(160, 156, 170), 255);
}

static void paint_set(struct cellset *t, int s)
{
	const struct lc_font *f = s >= 50 ? &f44 : &f28;
	paint_covered(s);
	t->covered = tile_end();
	paint_covered(s);
	flag_on(s, RGB(255, 86, 64));
	t->flag = tile_end();
	paint_covered(s);
	flag_on(s, C_GOLD);
	t->gold = tile_end();
	for (int p = 0; p < 2; p++) {
		paint_open(s, p);
		t->open[p] = tile_end();
		for (int n = 1; n <= 8; n++) {
			char d[2] = { (char)('0' + n), 0 };
			paint_open(s, p);
			glow(s / 2, s / 2, s * 2 / 3, NUM[n], 18);
			text_c(f, s / 2, s / 2 + (s >= 50 ? 16 : 10), d, NUM[n]);
			t->num[p][n] = tile_end();
		}
		paint_open(s, p);
		mine_on(s);
		t->mine[p] = tile_end();
	}
	tile_begin(s, s);
	fill(0, 0, s, s, RGB(150, 34, 30));
	rr_vgrad(1, 1, s - 3, s - 3, s / 6, RGB(200, 52, 40), RGB(120, 24, 22));
	mine_on(s);
	t->hit = tile_end();
	paint_covered(s);
	flag_on(s, RGB(255, 86, 64));
	for (int k = -1; k <= 1; k++)
		for (int i = s / 5; i < s * 4 / 5; i++) {
			fill(i + k, i, 2, 1, RGB(255, 236, 220));
			fill(s - 1 - i + k, i, 2, 1, RGB(255, 236, 220));
		}
	t->wrong = tile_end();
}

static void mines_init(void)
{
	paint_set(&TS[0], 56);
	paint_set(&TS[1], 36);
	TS[2] = TS[1];
}

/* ---------------------------------------------------------------- drawing */
static int breath(void)
{
	int p = (int)(now_ms() / 6 % 256);
	return 120 + (p < 128 ? p : 255 - p) * 135 / 128;
}

static void draw_cell(int x, int y)
{
	const struct cellset *t = &TS[M.opt];
	const struct tile *tl = &t->covered;
	int px = M.ox + x * M.s, py = M.oy + y * M.s;
	int end = M.state == M_LOST || (M.state == M_OVER && M.hit_x >= 0);
	if (M.open[y][x]) {
		int p = (x + y) & 1;
		if (M.mine[y][x])
			tl = x == M.hit_x && y == M.hit_y ? &t->hit : &t->mine[p];
		else
			tl = M.near[y][x] ? &t->num[p][M.near[y][x]] : &t->open[p];
	} else if (M.flag[y][x]) {
		tl = M.state == M_WON || (M.state == M_OVER && M.hit_x < 0) ? &t->gold : end && !M.mine[y][x] ? &t->wrong : &t->flag;
	}
	tile_draw(tl, px, py);
	if (x == M.cx && y == M.cy && M.state <= M_OPENING) {
		int a = breath(), m = M.s >= 50 ? 2 : 1;
		round_frame(px + m, py + m, M.s - 2 * m - 1, M.s - 2 * m - 1, M.s / 6 + 1, M.s >= 50 ? 4 : 3, C_CYAN, (unsigned)a);
	}
	dirty(px, py, M.s, M.s);
}

static void draw_field(void)
{
	for (int y = 0; y < M.h; y++)
		for (int x = 0; x < M.w; x++)
			draw_cell(x, y);
}

static void draw_status(void)
{
	char v[32], l[64];
	int x = SW - 80, y = 83;
	back(560, 40, SW - 560, 48);
	uint64_t ms = M.state == M_PLAY || M.state == M_OPENING ? M.elapsed + (now_ms() - M.t0) : M.elapsed;
	if (M.state == M_READY)
		ms = 0;
	fmt_time(v, sizeof(v), (long)ms);
	x -= text_w(&f28, v);
	text(&f28, x, y, v, C_INK, 255);
	x -= text_w(&f20, T(T_TIME)) + 12;
	text(&f20, x, y - 1, T(T_TIME), C_MUTE, 255);
	snprintf(v, sizeof(v), "%d", M.n - M.flags);
	x -= 48 + text_w(&f28, v);
	text(&f28, x, y, v, M.n - M.flags < 0 ? C_RED : C_AMBER, 255);
	snprintf(l, sizeof(l), "%s", T(T_LEFT_MINES));
	x -= text_w(&f20, l) + 12;
	text(&f20, x, y - 1, l, C_MUTE, 255);
	dirty(560, 40, SW - 560, 48);
}

/* what never changes for a field size: painted once into back()'s layer */
static void mines_static(void)
{
	static const int K[] = { A_OK, T_K_OPEN, A_ALT, T_K_FLAG, A_BACK, T_K_PAUSE };
	title_bar(T_MINES, NULL);
	int bw = M.w * M.s, bh = M.h * M.s;
	round_rect(M.ox - 14, M.oy - 14, bw + 28, bh + 28, 20, C_BLACK, 90);
	round_rect(M.ox - 10, M.oy - 10, bw + 20, bh + 20, 16, RGB(36, 32, 29), 255);
	round_frame(M.ox - 10, M.oy - 10, bw + 20, bh + 20, 16, 1, C_LINE, 255);
	int x = M.ox;
	for (int i = 0; i < 3; i++)
		x = chip(x, SH - 12, key_name(K[2 * i]), T(K[2 * i + 1]));
}

static void mines_draw(void)
{
	look_static(M.opt, mines_static);
	back(0, 0, SW, SH);
	draw_field();
	draw_status();
	if (M.state == M_READY && M.opt == 0)
		text_r(&f20, M.ox + M.w * M.s, SH - 13, T(T_FIRST_OPEN), C_MUTE);
	dirty(0, 0, SW, SH);
}

/* ---------------------------------------------------------------- the game */
static void mines_start(void)
{
	int opt = mines_game.option;
	memset(&M, 0, sizeof(M));
	M.opt = opt;
	M.w = FW[opt];
	M.h = FH[opt];
	M.n = FN[opt];
	M.s = FS[opt];
	M.ox = (SW - M.w * M.s) / 2;
	M.oy = TOP + (SH - 44 - TOP - M.h * M.s) / 2;
	M.cx = M.w / 2;
	M.cy = M.h / 2;
	M.hit_x = M.hit_y = -1;
	M.state = M_READY;
	char key[16];
	snprintf(key, sizeof(key), "mines%d", opt);
	M.best = best_get(key);
	rep_delay = 260;
	rep_rate = 70;
}

static void lay(int sx, int sy)
{
	int left = M.n;
	while (left) {
		int x = (int)(rnd() % (uint32_t)M.w), y = (int)(rnd() % (uint32_t)M.h);
		if (M.mine[y][x] || (x >= sx - 1 && x <= sx + 1 && y >= sy - 1 && y <= sy + 1))
			continue;
		M.mine[y][x] = 1;
		left--;
	}
	for (int y = 0; y < M.h; y++)
		for (int x = 0; x < M.w; x++) {
			int n = 0;
			for (int dy = -1; dy <= 1; dy++)
				for (int dx = -1; dx <= 1; dx++) {
					int xx = x + dx, yy = y + dy;
					n += xx >= 0 && xx < M.w && yy >= 0 && yy < M.h && M.mine[yy][xx];
				}
			M.near[y][x] = (unsigned char)(n - M.mine[y][x]);
		}
}

/* the squares one OK opens, in rings from (x, y): a square without a number opens its neighbours */
static void open_from(int sx, int sy)
{
	static unsigned char seen[MAXH][MAXW];
	int head = 0;
	memset(seen, 0, sizeof(seen));
	M.n_order = 0;
	M.done = 0;
	if (M.open[sy][sx] || M.flag[sy][sx])
		return;
	M.order[0][0] = (short)sx;
	M.order[0][1] = (short)sy;
	M.ring[0] = 0;
	M.n_order = 1;
	seen[sy][sx] = 1;
	while (head < M.n_order) {
		int x = M.order[head][0], y = M.order[head][1], r = M.ring[head];
		head++;
		if (M.mine[y][x] || M.near[y][x])
			continue;
		for (int dy = -1; dy <= 1; dy++)
			for (int dx = -1; dx <= 1; dx++) {
				int xx = x + dx, yy = y + dy;
				if (xx < 0 || xx >= M.w || yy < 0 || yy >= M.h || seen[yy][xx] || M.open[yy][xx] || M.flag[yy][xx])
					continue;
				seen[yy][xx] = 1;
				M.order[M.n_order][0] = (short)xx;
				M.order[M.n_order][1] = (short)yy;
				M.ring[M.n_order] = (unsigned char)(r + 1 < 255 ? r + 1 : 255);
				M.n_order++;
			}
	}
}

static void lose(int x, int y)
{
	M.hit_x = x;
	M.hit_y = y;
	M.elapsed += now_ms() - M.t0;
	M.state = M_LOST;
	M.n_order = 0;
	M.done = 0;
	/* the other mines, nearest first */
	for (int d = 0; d < MAXW + MAXH; d++)
		for (int yy = 0; yy < M.h; yy++)
			for (int xx = 0; xx < M.w; xx++) {
				int dx = xx > x ? xx - x : x - xx, dy = yy > y ? yy - y : y - yy;
				if ((dx > dy ? dx : dy) == d && M.mine[yy][xx] && !M.flag[yy][xx]) {
					M.order[M.n_order][0] = (short)xx;
					M.order[M.n_order][1] = (short)yy;
					M.n_order++;
				}
			}
	M.open[y][x] = 1;
	draw_cell(x, y);
	for (int yy = 0; yy < M.h; yy++) /* wrong flags show at once */
		for (int xx = 0; xx < M.w; xx++)
			if (M.flag[yy][xx] && !M.mine[yy][xx])
				draw_cell(xx, yy);
	M.anim_at = now_ms() + 260;
	draw_status();
}

static void check_won(void)
{
	if (M.opened != M.w * M.h - M.n)
		return;
	M.elapsed += now_ms() - M.t0;
	M.state = M_WON;
	M.n_order = 0;
	M.done = 0;
	for (int y = 0; y < M.h; y++)
		for (int x = 0; x < M.w; x++)
			if (M.mine[y][x]) {
				M.order[M.n_order][0] = (short)x;
				M.order[M.n_order][1] = (short)y;
				M.n_order++;
			}
	M.anim_at = now_ms() + 120;
}

static void open_square(int x, int y)
{
	if (M.state == M_READY) {
		lay(x, y);
		M.state = M_PLAY;
		M.t0 = now_ms();
		mines_draw();
	}
	if (M.flag[y][x] || M.open[y][x])
		return;
	if (M.mine[y][x]) {
		lose(x, y);
		return;
	}
	open_from(x, y);
	if (M.n_order) {
		M.state = M_OPENING;
		M.anim_at = now_ms();
	}
}

/* OK on an opened number whose flags are all down: open the other neighbours */
static void chord(int x, int y)
{
	int flags = 0;
	for (int dy = -1; dy <= 1; dy++)
		for (int dx = -1; dx <= 1; dx++) {
			int xx = x + dx, yy = y + dy;
			flags += xx >= 0 && xx < M.w && yy >= 0 && yy < M.h && M.flag[yy][xx];
		}
	if (!M.near[y][x] || flags != M.near[y][x])
		return;
	for (int dy = -1; dy <= 1; dy++)
		for (int dx = -1; dx <= 1; dx++) {
			int xx = x + dx, yy = y + dy;
			if (xx < 0 || xx >= M.w || yy < 0 || yy >= M.h || M.open[yy][xx] || M.flag[yy][xx])
				continue;
			if (M.mine[yy][xx]) {
				lose(xx, yy);
				return;
			}
		}
	for (int dy = -1; dy <= 1; dy++)
		for (int dx = -1; dx <= 1; dx++) {
			int xx = x + dx, yy = y + dy;
			if (xx < 0 || xx >= M.w || yy < 0 || yy >= M.h || M.open[yy][xx] || M.flag[yy][xx])
				continue;
			open_from(xx, yy);
			for (int i = 0; i < M.n_order; i++) {
				int ox = M.order[i][0], oy = M.order[i][1];
				if (!M.open[oy][ox]) {
					M.open[oy][ox] = 1;
					M.opened++;
					draw_cell(ox, oy);
				}
			}
		}
	M.n_order = 0;
	check_won();
}

static void move_cursor(int dx, int dy)
{
	int ox = M.cx, oy = M.cy;
	M.cx = (M.cx + dx + M.w) % M.w;
	M.cy = (M.cy + dy + M.h) % M.h;
	draw_cell(ox, oy);
	draw_cell(M.cx, M.cy);
}

static void mines_action(int a)
{
	if (a == A_BACK) {
		pause_open();
		return;
	}
	if (M.state > M_OPENING)
		return;
	switch (a) {
	case A_UP: move_cursor(0, -1); break;
	case A_DOWN: move_cursor(0, 1); break;
	case A_LEFT: move_cursor(-1, 0); break;
	case A_RIGHT: move_cursor(1, 0); break;
	case A_OK:
		if (M.state == M_OPENING)
			break;
		if (M.open[M.cy][M.cx])
			chord(M.cx, M.cy);
		else
			open_square(M.cx, M.cy);
		break;
	case A_ALT:
	case A_ALT2:
		if (!M.open[M.cy][M.cx] && M.state != M_READY) {
			M.flag[M.cy][M.cx] ^= 1;
			M.flags += M.flag[M.cy][M.cx] ? 1 : -1;
			draw_cell(M.cx, M.cy);
			draw_status();
		}
		break;
	}
}

static void mines_pointer(int x, int y, int click)
{
	int cx = (x - M.ox) / M.s, cy = (y - M.oy) / M.s;
	if (x < M.ox || y < M.oy || cx >= M.w || cy >= M.h)
		return;
	if (cx != M.cx || cy != M.cy)
		move_cursor(cx - M.cx, cy - M.cy);
	if (click)
		mines_action(A_OK);
}

static void finish(int won)
{
	char key[16], big[32];
	long t = (long)M.elapsed;
	int rec = won && (!M.best || t < M.best);
	snprintf(key, sizeof(key), "mines%d", M.opt);
	if (rec)
		best_put(key, t);
	M.state = M_OVER;
	fmt_time(big, sizeof(big), t);
	game_over(won, t, rec ? t : M.best, rec, big, won ? T(T_CLEARED) : T(T_BOOM));
}

static long mines_tick(uint64_t now)
{
	long next = -1;
	if (M.state <= M_OPENING && now >= M.breath_at) { /* the cursor breathes */
		draw_cell(M.cx, M.cy);
		M.breath_at = now + 50;
	}
	if (M.state == M_PLAY || M.state == M_OPENING) {
		static uint64_t shown;
		if ((now - M.t0 + M.elapsed) / 1000 != shown) {
			shown = (now - M.t0 + M.elapsed) / 1000;
			draw_status();
		}
		long t = 1000 - (long)((now - M.t0 + M.elapsed) % 1000);
		next = t;
	}
	if (M.state == M_OPENING && now >= M.anim_at) {
		int r = M.done < M.n_order ? M.ring[M.done] : 0;
		while (M.done < M.n_order && M.ring[M.done] == r) {
			int x = M.order[M.done][0], y = M.order[M.done][1];
			if (!M.open[y][x]) {
				M.open[y][x] = 1;
				M.opened++;
				draw_cell(x, y);
			}
			M.done++;
		}
		M.anim_at = now + 18;
		if (M.done >= M.n_order) {
			M.state = M_PLAY;
			check_won();
		}
	}
	if ((M.state == M_LOST || M.state == M_WON) && now >= M.anim_at) {
		if (M.done < M.n_order) {
			int x = M.order[M.done][0], y = M.order[M.done][1];
			if (M.state == M_LOST)
				M.open[y][x] = 1;
			else if (!M.flag[y][x]) {
				M.flag[y][x] = 1;
				M.flags++;
			}
			draw_cell(x, y);
			M.done++;
			M.anim_at = now + (M.state == M_LOST ? (M.n_order > 40 ? 18 : 45) : 25);
		} else {
			if (M.state == M_WON)
				draw_status();
			finish(M.state == M_WON);
			return -1;
		}
	}
	if (M.state <= M_OPENING) {
		long t = (long)(M.breath_at > now ? M.breath_at - now : 0);
		next = next < 0 || t < next ? t : next;
	}
	if (M.state == M_OPENING || M.state == M_LOST || M.state == M_WON) {
		long t = (long)(M.anim_at > now ? M.anim_at - now : 0);
		next = next < 0 || t < next ? t : next;
	}
	return next;
}

static void mines_paused(int on)
{
	uint64_t now = now_ms();
	if (on) {
		M.paused_at = now;
		return;
	}
	M.t0 += now - M.paused_at;
	M.anim_at += now - M.paused_at;
}

struct game mines_game = { "mines", T_MINES, mines_init, mines_start, mines_draw, mines_action, mines_tick,
			   mines_paused, 0, T_FIELD, NAMES, 3, mines_pointer };


#ifdef LUXARCADE_RULES_TEST
/* tools/rules_test.c: the rules, without a screen */
#include <stdio.h>
extern uint64_t test_clock;
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "mines: " __VA_ARGS__); fputc('\n', stderr); fails++; } } while (0)
int mines_test(void)
{
	int fails = 0;
	for (int round = 0; round < 50; round++) {
		mines_game.option = round % 3;
		mines_start();
		int sx = (int)(rnd() % (uint32_t)M.w), sy = (int)(rnd() % (uint32_t)M.h), n = 0, bad = 0;
		open_square(sx, sy);
		for (int y = 0; y < M.h; y++)
			for (int x = 0; x < M.w; x++) {
				n += M.mine[y][x];
				if (M.mine[y][x] && x >= sx - 1 && x <= sx + 1 && y >= sy - 1 && y <= sy + 1)
					bad++;
				int c = 0;
				for (int dy = -1; dy <= 1; dy++)
					for (int dx = -1; dx <= 1; dx++)
						if ((dx || dy) && x + dx >= 0 && x + dx < M.w && y + dy >= 0 && y + dy < M.h)
							c += M.mine[y + dy][x + dx];
				if (!M.mine[y][x] && c != M.near[y][x])
					bad += 100;
			}
		CHECK(n == M.n, "field %d: %d mines laid, %d wanted", M.opt, n, M.n);
		CHECK(bad == 0, "field %d: a mine next to the first square or a wrong number (%d)", M.opt, bad);
		while (M.state == M_OPENING) {
			test_clock += 20;
			mines_tick(test_clock);
		}
		CHECK(M.state == M_PLAY || M.state == M_WON, "field %d: the first square lost (state %d)", M.opt, M.state);
		int around = 0; /* the first square has no mine near it: it and all its neighbours open */
		for (int dy = -1; dy <= 1; dy++)
			for (int dx = -1; dx <= 1; dx++)
				around += sx + dx >= 0 && sx + dx < M.w && sy + dy >= 0 && sy + dy < M.h;
		CHECK(M.open[sy][sx] && M.opened >= around, "field %d: the first square opened only %d of %d", M.opt, M.opened, around);
	}
	return fails;
}
#endif
