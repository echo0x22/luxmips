/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxchess game: making moves (with the slide and, for two players, the half turn), new game,
 * take back, hints, saving after every move, and what each key does in each situation. */
#define _GNU_SOURCE
#include "ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct game G; /* zero here (its 50 KB of history stay out of the binary), settings in game_init() */
struct view V = { .cursor = SQ(4, 1), .selected = -1 };
struct choice NG = { .ai = 1, .level = 4, .rotate = 1 };
char data_dir[256] = "/var/lib/luxmips/chess";

void game_init(void)
{
	G.vs_ai = 1;
	G.player = WHITE;
	G.level = 4;
	G.rotate = 1;
	G.check_sq = -1;
}

void save_state(void)
{
	char path[300], tmp[310], u[6];
	snprintf(path, sizeof(path), "%s/state", data_dir);
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	mkdir(data_dir, 0755);
	FILE *f = fopen(tmp, "w");
	if (!f)
		return;
	fprintf(f, "luxchess 2\nopponent %s\nplayer %c\nlevel %d\nflip %d\nrotate %d\ntheme %d\nnext-side %d\nmoves",
		G.vs_ai ? "computer" : "human", G.player == WHITE ? 'w' : 'b', G.level, V.flipped, G.rotate, V.theme, NG.side);
	for (int i = 0; i < G.pos.nhist; i++) {
		move_to_uci(G.pos.hist[i].m, u);
		fprintf(f, " %s", u);
	}
	fputc('\n', f);
	fflush(f);
	fsync(fileno(f)); /* a power cut right after a move must not lose the game */
	if (fclose(f) == 0)
		rename(tmp, path);
}

static void update_check(void)
{
	mark(G.check_sq);
	G.check_sq = in_check(&G.pos) ? G.pos.king[G.pos.side >> 3] : -1;
	mark(G.check_sq);
}

static void clear_selection(void)
{
	mark(V.selected);
	for (int i = 0; i < V.ntargets; i++)
		mark(M_TO(V.targets[i]));
	V.selected = -1;
	V.ntargets = 0;
}

static void clear_hint(void)
{
	if (V.hint_move) {
		mark(M_FROM(V.hint_move));
		mark(M_TO(V.hint_move));
		V.hint_move = 0;
	}
}

static void set_cursor(int sq)
{
	mark(V.cursor);
	V.cursor = sq;
	mark(V.cursor);
}

void maybe_ai(void)
{
	if (G.vs_ai && !G.result && G.pos.side != G.player && !(job_busy() && job_purpose() == P_MOVE))
		job_start(P_MOVE);
}

static void after_change(void)
{
	G.result = game_state(&G.pos);
	if (!G.result && G.pos.nhist >= MAX_HIST - MAX_PLY - 20)
		G.result = GS_DRAW_FIFTY;
	G.last_move = G.pos.nhist ? G.pos.hist[G.pos.nhist - 1].m : 0;
	update_check();
	V.dirty_board = V.dirty_panel = 1;
}

/* the side to move sits at the bottom (two players, "turn the board" on) */
static int wanted_flip(void)
{
	return !G.vs_ai && G.rotate ? G.pos.side == BLACK : V.flipped;
}

void start_spin(void)
{
	V.flipped ^= 1;
	set_cursor(mirror(V.cursor));
	V.spin.on = 1;
	V.spin.t0 = now_ms();
	V.dirty_board = V.dirty_panel = 1;
}

static void do_move(move_t m, int animate)
{
	int from = M_FROM(m), to = M_TO(m);
	char san[12];
	if (job_busy() && job_purpose() == P_HINT)
		job_cancel();
	move_to_san(&G.pos, m, san);
	if (!make_move(&G.pos, m))
		return;
	snprintf(G.sans[G.pos.nhist - 1], sizeof(G.sans[0]), "%s", san);
	clear_selection();
	clear_hint();
	after_change();
	V.over_open = G.result != 0;
	if (animate) {
		V.mv.on = 1;
		V.mv.n = 1;
		V.mv.hide[0] = to;
		V.mv.sprite[0] = pidx(G.pos.sq[to]);
		sq_xy(from, &V.mv.sx[0], &V.mv.sy[0]);
		sq_xy(to, &V.mv.ex[0], &V.mv.ey[0]);
		if (m & MF_CASTLE) {
			int rf = to > from ? from + 3 : from - 4, rt = to > from ? from + 1 : from - 1;
			V.mv.n = 2;
			V.mv.hide[1] = rt;
			V.mv.sprite[1] = pidx(G.pos.sq[rt]);
			sq_xy(rf, &V.mv.sx[1], &V.mv.sy[1]);
			sq_xy(rt, &V.mv.ex[1], &V.mv.ey[1]);
		}
		for (int i = 0; i < V.mv.n; i++)
			V.mv.x[i] = V.mv.sx[i], V.mv.y[i] = V.mv.sy[i];
		V.mv.t0 = now_ms();
	}
	if (!G.result && wanted_flip() != V.flipped) {
		if (animate)
			V.spin.pending = 1; /* after the slide */
		else
			start_spin();
	}
	save_state();
	maybe_ai();
}

static void begin_game(void)
{
	job_cancel();
	jobs_newgame();
	V.selected = -1;
	V.ntargets = 0;
	V.hint_move = 0;
	V.over_open = V.promo.open = V.mv.on = V.spin.on = V.spin.pending = 0;
	after_change();
	V.cursor = V.flipped ? SQ(4, 6) : SQ(4, 1);
	V.dirty_all = 1;
}

static void new_game(void)
{
	pos_start(&G.pos);
	G.vs_ai = NG.ai;
	G.level = NG.level;
	G.rotate = NG.rotate;
	G.player = NG.side == 2 ? (jobs_random() >> 16 & 1 ? BLACK : WHITE)
			      : NG.side ? BLACK : WHITE;
	V.flipped = G.vs_ai ? G.player == BLACK : 0;
	begin_game();
	save_state();
	maybe_ai();
}

static void undo(void)
{
	if (!G.pos.nhist)
		return;
	job_cancel();
	if (G.vs_ai) {
		int removed_player = 0;
		while (G.pos.nhist && !(removed_player && G.pos.side == G.player)) {
			if ((G.pos.side ^ 8) == G.player)
				removed_player = 1;
			unmake_move(&G.pos);
		}
	} else {
		unmake_move(&G.pos);
	}
	clear_selection();
	clear_hint();
	V.over_open = V.promo.open = V.mv.on = V.spin.pending = 0;
	after_change();
	if (wanted_flip() != V.flipped)
		start_spin();
	save_state();
	maybe_ai();
}

static void hint(void)
{
	if (human_turn() && !job_busy()) {
		clear_hint();
		job_start(P_HINT);
	}
}

static void select_sq(int sq)
{
	move_t l[256];
	clear_selection();
	int n = legal_moves(&G.pos, l);
	for (int i = 0; i < n && V.ntargets < 64; i++)
		if (M_FROM(l[i]) == sq)
			V.targets[V.ntargets++] = l[i];
	if (!V.ntargets)
		return;
	V.selected = sq;
	mark(sq);
	for (int i = 0; i < V.ntargets; i++)
		mark(M_TO(V.targets[i]));
}

void deliver(int purpose, move_t m)
{
	if (!m)
		return;
	if (purpose == P_MOVE && G.vs_ai && G.pos.side != G.player && !G.result) {
		do_move(m, 1);
	} else if (purpose == P_HINT && human_turn()) {
		/* the piece is picked up and the frame waits on its square: OK plays the hint */
		clear_hint();
		V.hint_move = m;
		mark(M_FROM(m));
		mark(M_TO(m));
		select_sq(M_FROM(m));
		set_cursor(M_TO(m));
	}
}

/* returns 0 when there is no saved game (or it cannot be read) */
int load_state(void)
{
	char path[300], *line = NULL;
	size_t cap = 0;
	int version = 1, have_moves = 0;
	snprintf(path, sizeof(path), "%s/state", data_dir);
	FILE *f = fopen(path, "r");
	pos_start(&G.pos);
	if (!f) {
		after_change();
		return 0;
	}
	while (getline(&line, &cap, f) > 0) {
		char *v = strchr(line, ' ');
		if (!v)
			continue;
		*v++ = 0;
		v[strcspn(v, "\n")] = 0;
		if (!strcmp(line, "luxchess"))
			version = atoi(v);
		else if (!strcmp(line, "opponent"))
			G.vs_ai = strcmp(v, "human") != 0;
		else if (!strcmp(line, "player"))
			G.player = *v == 'b' ? BLACK : WHITE;
		else if (!strcmp(line, "level"))
			G.level = atoi(v) < 1 ? 1 : atoi(v) > NLEVELS ? NLEVELS : atoi(v); /* version-1 files (6 levels) load unchanged */
		else if (!strcmp(line, "flip"))
			V.flipped = atoi(v) != 0;
		else if (!strcmp(line, "rotate"))
			G.rotate = atoi(v) != 0;
		else if (!strcmp(line, "theme"))
			V.theme = atoi(v) < 0 || atoi(v) >= NTHEMES ? 0 : atoi(v);
		else if (!strcmp(line, "next-side"))
			NG.side = atoi(v) % 3;
		else if (!strcmp(line, "moves")) {
			have_moves = 1;
			for (char *t = strtok(v, " "); t; t = strtok(NULL, " ")) {
				move_t m = parse_uci(&G.pos, t);
				if (!m || G.pos.nhist >= MAX_HIST - MAX_PLY - 20)
					break;
				move_to_san(&G.pos, m, G.sans[G.pos.nhist]);
				make_move(&G.pos, m);
			}
		}
	}
	free(line);
	fclose(f);
	(void)version;
	NG.ai = G.vs_ai;
	NG.level = G.level;
	NG.rotate = G.rotate;
	after_change();
	if (!G.vs_ai && G.rotate)
		V.flipped = G.pos.side == BLACK;
	V.over_open = G.result != 0;
	V.cursor = V.flipped ? SQ(4, 6) : SQ(4, 1);
	return have_moves;
}

void open_newgame(void)
{
	NG.ai = G.vs_ai;
	NG.level = G.level;
	NG.rotate = G.rotate;
	V.nd_open = 1;
	V.menu_open = 0;
	build_nd();
	V.nd_row = V.n_nd_rows - 1; /* "Start" first: OK OK = a rematch */
	V.dirty_all = 1;
}

static void nd_change(int d)
{
	int row = V.nd_rows[V.nd_row];
	if (row == ND_OPP)
		NG.ai ^= 1;
	else if (row == ND_LEVEL)
		NG.level = NG.level + d < 1 ? 1 : NG.level + d > NLEVELS ? NLEVELS : NG.level + d;
	else if (row == ND_SIDE)
		NG.side = (NG.side + 3 + d) % 3;
	else if (row == ND_ROTATE)
		NG.rotate ^= 1;
	if (row == ND_OPP) {
		build_nd();
		V.nd_row = 0;
	}
	V.dirty_nd = 1;
}

static void menu_change(int d)
{
	int row = V.menu_rows[V.menu_row];
	if (row == MR_LEVEL)
		G.level = G.level + d < 1 ? 1 : G.level + d > NLEVELS ? NLEVELS : G.level + d;
	else if (row == MR_ROTATE) {
		G.rotate ^= 1;
		if (wanted_flip() != V.flipped && !G.result)
			start_spin();
	} else if (row == MR_THEME) {
		V.theme = (V.theme + NTHEMES + d) % NTHEMES;
		V.dirty_board = 1;
	} else
		return;
	V.dirty_panel = 1;
	save_state();
}

static void menu_ok(void)
{
	int row = V.menu_rows[V.menu_row];
	if (row == MR_LEVEL || row == MR_ROTATE || row == MR_THEME) {
		menu_change(1);
		return;
	}
	V.menu_open = 0;
	V.dirty_panel = 1;
	if (row == MR_NEW)
		open_newgame();
	else if (row == MR_UNDO)
		undo();
	else if (row == MR_HINT)
		hint();
	else if (row == MR_FLIP) {
		start_spin();
		if (!G.vs_ai && G.rotate) {
			G.rotate = 0; /* turning by hand switches the automatic turning off */
			V.dirty_panel = 1;
		}
		save_state();
	} else if (row == MR_EXIT)
		quit = 1;
}

static void act_ok(void)
{
	static const int kinds[4] = { QUEEN, KNIGHT, ROOK, BISHOP };
	if (V.promo.open) {
		for (int i = 0; i < V.ntargets; i++)
			if (M_TO(V.targets[i]) == V.promo.to && M_PROMO(V.targets[i]) == kinds[V.promo.row]) {
				V.promo.open = 0;
				do_move(V.targets[i], 1);
				return;
			}
		V.promo.open = 0;
		V.dirty_board = 1;
		return;
	}
	if (V.over_open) {
		open_newgame();
		return;
	}
	if (G.result) {
		V.over_open = 1;
		V.dirty_board = 1;
		return;
	}
	if (!human_turn() || V.spin.on)
		return;
	int sq = V.cursor, pc = G.pos.sq[sq];
	if (V.selected >= 0) {
		if (sq == V.selected) {
			clear_selection();
			return;
		}
		for (int i = 0; i < V.ntargets; i++)
			if (M_TO(V.targets[i]) == sq) {
				if (M_PROMO(V.targets[i])) {
					V.promo.open = 1;
					V.promo.to = sq;
					V.promo.row = 0;
					V.dirty_board = 1;
				} else {
					do_move(V.targets[i], 1);
				}
				return;
			}
		if (pc && COLOR(pc) == G.pos.side)
			select_sq(sq);
		else
			clear_selection();
		return;
	}
	if (pc && COLOR(pc) == G.pos.side)
		select_sq(sq);
}

static void act_back(void)
{
	if (V.nd_open)
		V.nd_open = 0, V.dirty_all = 1;
	else if (V.menu_open)
		V.menu_open = 0, V.dirty_panel = 1;
	else if (V.promo.open)
		V.promo.open = 0, V.dirty_board = 1;
	else if (V.over_open)
		V.over_open = 0, V.dirty_board = 1;
	else if (V.selected >= 0)
		clear_selection(), clear_hint();
	else if (V.hint_move)
		clear_hint();
}

static void act_dir(int dx, int dy)
{
	if (V.nd_open) {
		if (dy)
			V.nd_row = (V.nd_row + dy + V.n_nd_rows) % V.n_nd_rows;
		if (dx && V.nd_rows[V.nd_row] != ND_START)
			nd_change(dx);
		V.dirty_nd = 1;
		return;
	}
	if (V.menu_open) {
		if (dy)
			V.menu_row = (V.menu_row + dy + V.n_menu_rows) % V.n_menu_rows;
		if (dx)
			menu_change(dx);
		V.dirty_menu = 1;
		return;
	}
	if (V.promo.open) {
		int x, y;
		sq_xy(V.promo.to, &x, &y);
		int step = y == BY ? 1 : -1;
		V.promo.row += dy * step;
		V.promo.row = V.promo.row < 0 ? 0 : V.promo.row > 3 ? 3 : V.promo.row;
		V.dirty_board = 1;
		return;
	}
	if (V.over_open || V.spin.on)
		return;
	int x, y;
	sq_xy(V.cursor, &x, &y);
	int col = ((x - BX) / SQS + dx + 8) % 8, row = ((y - BY) / SQS + dy + 8) % 8;
	set_cursor(xy_sq(BX + col * SQS, BY + row * SQS));
}

void dispatch(int a)
{
	switch (a) {
	case A_UP: act_dir(0, -1); break;
	case A_DOWN: act_dir(0, 1); break;
	case A_LEFT: act_dir(-1, 0); break;
	case A_RIGHT: act_dir(1, 0); break;
	case A_OK:
		if (V.nd_open) {
			if (V.nd_rows[V.nd_row] == ND_START) {
				V.nd_open = 0;
				new_game();
			} else {
				nd_change(1);
			}
		} else if (V.menu_open) {
			menu_ok();
		} else {
			act_ok();
		}
		break;
	case A_BACK: act_back(); break;
	case A_MENU:
		if (V.promo.open || V.nd_open)
			break;
		V.menu_open = !V.menu_open;
		V.menu_row = 0;
		build_menu();
		V.dirty_panel = 1; /* opening: the panel under it is saved; closing: drawn again */
		break;
	case A_UNDO:
		if (!V.menu_open && !V.nd_open)
			undo();
		break;
	case A_HINT:
		if (!V.menu_open && !V.nd_open)
			hint();
		break;
	}
}

/* the phone's touchpad: the frame follows the pointer; a click first puts it under the pointer */
void pointer_event(int x, int y, int click)
{
	int sq = xy_sq(x, y);
	if (sq < 0 || V.menu_open || V.nd_open || V.promo.open || V.spin.on)
		return;
	if (click || (sq != V.cursor && !V.over_open))
		set_cursor(sq);
}
