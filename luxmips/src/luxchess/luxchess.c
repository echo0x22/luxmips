/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxchess: chess on the LuxMIPS projector (see ui.h for the modules, README.md for the rest).
 * This file: start-up, the main loop (engines, input, timers) and deciding what to draw: the
 * whole screen, the board or the panel, single squares, one card. While a card (new game, menu)
 * is open the screen under it is kept in `scene`, so keys inside the card redraw only the card. */
#define _GNU_SOURCE
#include "ui.h"
#include "../luxi18n.h"
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

volatile sig_atomic_t quit, resumed;
static uint32_t *scene;

static void scene_save(int x, int y, int w, int h)
{
	for (int yy = y; yy < y + h; yy++)
		copy_px(scene + yy * SW + x, buf + yy * SW + x, w);
}

static void scene_restore(int x, int y, int w, int h)
{
	for (int yy = y; yy < y + h; yy++)
		copy_px(buf + yy * SW + x, scene + yy * SW + x, w);
}

static void render_all(void)
{
	uint64_t t0 = now_ms();
	no_clip();
	background();
	draw_board();
	draw_panel();
	if (V.menu_open) {
		scene_save(PANEL_X, 0, SW - PANEL_X, SH);
		draw_menu();
	}
	if (V.nd_open) {
		blend(0, 0, SW, SH, C_BLACK, 160);
		scene_save(0, 0, SW, SH);
		draw_newgame_card();
	}
	present(0, 0, SW, SH);
	V.dirty_all = V.dirty_board = V.dirty_panel = V.dirty_nd = V.dirty_menu = V.dirty_card = 0;
	memset(V.dirty_sq, 0, sizeof(V.dirty_sq));
	if (getenv("LUXCHESS_STATS"))
		fprintf(stderr, "luxchess: full screen in %d ms\n", (int)(now_ms() - t0));
}

static void render_inner(void);

static void render(void)
{
	static int stats = -1;
	if (stats < 0)
		stats = getenv("LUXCHESS_STATS") != NULL;
	uint64_t t0 = stats ? now_ms() : 0;
	render_inner();
	if (stats && !V.spin.on && now_ms() - t0 >= 4)
		fprintf(stderr, "luxchess: frame %d ms\n", (int)(now_ms() - t0));
}

/* Redraw the panel (and the open menu over it, keeping the panel under it in `scene`). The
 * caller clears the dirty flags it has handled. */
static void redraw_panel(void)
{
	draw_panel();
	if (V.menu_open) {
		scene_save(PANEL_X, 0, SW - PANEL_X, SH);
		draw_menu();
	}
	present(PX - 40, 0, SW - (PX - 40), SH);
}

/* One frame of the animated half turn of the board. Returns 0 when the turn has ended and the
 * normal redraw should run, 1 when this frame is done. */
static int render_spin(uint64_t now)
{
	static int frames;
	int dur = 520, t = (int)(now - V.spin.t0);
	if (t >= dur) {
		V.spin.on = 0;
		V.dirty_board = 1;
		if (getenv("LUXCHESS_STATS"))
			fprintf(stderr, "luxchess: board turn %d frames in %d ms\n", frames, t);
		frames = 0;
		return 0;
	}
	frames++;
	int k = t * 128 / dur;
	int e = (16384 - cos_k(k)) / 2; /* ease in and out */
	draw_board_spin(e * 128 / 16384);
	present(BX - 18, BY - 18, BW + 36, BW + 36);
	memset(V.dirty_sq, 0, sizeof(V.dirty_sq));
	V.dirty_board = 0;
	if (V.dirty_panel || V.dirty_all) {
		redraw_panel();
		V.dirty_panel = V.dirty_all = V.dirty_menu = V.dirty_card = 0;
	}
	return 1;
}

/* The new-game card is open: everything under it is in `scene`, so a change inside the card
 * redraws only the card. */
static void render_newgame(void)
{
	int w = 660 + 28, h = 452 + 30, x = (SW - 660) / 2 - 14, y = (SH - 452) / 2 - 4;
	if (V.dirty_all || V.dirty_board || V.dirty_panel) {
		render_all();
	} else if (V.dirty_nd) {
		scene_restore(x, y, w, h);
		draw_newgame_card();
		present(x, y, w, h);
	}
	V.dirty_nd = V.dirty_card = V.dirty_menu = 0;
}

/* One frame of the sliding piece(s) of the last move: only the squares the sprites crossed are
 * drawn again. Returns 1 when the slide ended and started the board's half turn (nothing else
 * may be drawn in this frame), else 0. */
static int render_slide(uint64_t now)
{
	int dur = 190, t = (int)(now - V.mv.t0);
	int k = t >= dur ? 1024 : t * 1024 / dur, inv = 1024 - k;
	int e = 1024 - (int)((long long)inv * inv / 1024 * inv / 1024);
	int x0 = SW, y0 = SH, x1 = 0, y1 = 0;
	for (int i = 0; i < V.mv.n; i++) {
		int nx = V.mv.sx[i] + (V.mv.ex[i] - V.mv.sx[i]) * e / 1024, ny = V.mv.sy[i] + (V.mv.ey[i] - V.mv.sy[i]) * e / 1024;
		int a0 = nx < V.mv.x[i] ? nx : V.mv.x[i], b0 = ny < V.mv.y[i] ? ny : V.mv.y[i];
		int a1 = (nx > V.mv.x[i] ? nx : V.mv.x[i]) + SQS, b1 = (ny > V.mv.y[i] ? ny : V.mv.y[i]) + SQS;
		x0 = a0 < x0 ? a0 : x0, y0 = b0 < y0 ? b0 : y0, x1 = a1 > x1 ? a1 : x1, y1 = b1 > y1 ? b1 : y1;
		V.mv.x[i] = nx;
		V.mv.y[i] = ny;
	}
	if (k >= 1024) {
		V.mv.on = 0;
		if (V.over_open)
			V.dirty_board = 1;
		if (V.spin.pending) {
			V.spin.pending = 0;
			start_spin();
			return 1;
		}
	}
	if (!V.dirty_board) {
		set_clip(x0, y0, x1 - x0, y1 - y0);
		for (int sq = 0; sq < 128; sq++) {
			int x, y;
			if (OFFBOARD(sq))
				continue;
			sq_xy(sq, &x, &y);
			if (x + SQS > x0 && x < x1 && y + SQS > y0 && y < y1)
				draw_square(sq);
		}
		for (int i = 0; V.mv.on && i < V.mv.n; i++)
			blit(piece80[V.mv.sprite[i]], 80, V.mv.x[i], V.mv.y[i]);
		no_clip();
		present(x0, y0, x1 - x0, y1 - y0);
	}
	return 0;
}

/* The whole board, or only the squares marked in V.dirty_sq (with the sliding sprites over
 * them). The promotion choice and the result card cover several squares, so a square change
 * under them redraws the whole board. */
static void render_board(void)
{
	int any_sq = 0;
	for (int sq = 0; sq < 128; sq++)
		any_sq |= V.dirty_sq[sq];
	if (any_sq && (V.promo.open || (V.over_open && !V.mv.on)))
		V.dirty_board = 1;
	if (V.dirty_board) {
		draw_board();
		present(BX - 18, BY - 18, BW + 36, BW + 36);
		V.dirty_board = 0;
		memset(V.dirty_sq, 0, sizeof(V.dirty_sq));
	} else if (any_sq) {
		for (int sq = 0; sq < 128; sq++) {
			int x, y;
			if (!V.dirty_sq[sq])
				continue;
			V.dirty_sq[sq] = 0;
			sq_xy(sq, &x, &y);
			set_clip(x, y, SQS, SQS);
			draw_square(sq);
			for (int i = 0; V.mv.on && i < V.mv.n; i++)
				blit(piece80[V.mv.sprite[i]], 80, V.mv.x[i], V.mv.y[i]);
			no_clip();
			present(x, y, SQS, SQS);
		}
	}
}

/* Draw what the dirty flags in V ask for, as small as possible: one card, a few squares, the
 * board, the panel, or everything. */
static void render_inner(void)
{
	uint64_t now = now_ms();
	if (resumed) {
		resumed = 0;
		V.dirty_all = 1;
	}
	if (V.spin.on && render_spin(now))
		return;
	if (V.nd_open) {
		render_newgame();
		return;
	}
	if (V.dirty_all) {
		render_all();
		return;
	}
	if (V.menu_open && (V.dirty_menu || V.dirty_card) && !V.dirty_panel) {
		/* only the menu card changed; the cards under it are hidden anyway */
		if (V.dirty_menu) {
			scene_restore(PANEL_X, 0, SW - PANEL_X, SH);
			draw_menu();
			present(PANEL_X, 0, SW - PANEL_X, SH);
		}
		V.dirty_menu = V.dirty_card = 0;
	}
	if (V.dirty_card && !V.dirty_panel && !V.menu_open) {
		int bottom = V.flipped ? BLACK : WHITE, y0 = G.pos.side == bottom ? 546 : 130;
		set_clip(PX - 4, y0 - 4, PW + 8, 98 + 8);
		background();
		draw_card(y0, G.pos.side);
		no_clip();
		present(PX - 4, y0 - 4, PW + 8, 98 + 8);
		V.dirty_card = 0;
	}
	if (V.mv.on && render_slide(now))
		return;
	render_board();
	if (V.dirty_panel) {
		redraw_panel();
		V.dirty_panel = V.dirty_menu = V.dirty_card = 0;
	}
}

static void on_quit(int s)
{
	(void)s;
	quit = 1;
}

static void on_cont(int s)
{
	(void)s;
	resumed = 1;
}

/* language (texts and glyphs), where the state lives, which Stockfish: settings from the system
 * and the environment */
static const char *read_settings(void)
{
	const char *env, *sf_path = "/usr/local/bin/luxchess-sf";
	uint64_t t0 = now_ms();
	strings_init();
	if (getenv("LUXCHESS_STATS"))
		fprintf(stderr, "luxchess: texts and glyphs (%s) in %d ms\n", lx_lang(), (int)(now_ms() - t0));
	if ((env = getenv("LUXCHESS_DATA")))
		snprintf(data_dir, sizeof(data_dir), "%s", env);
#ifdef LUXCHESS_HOST
	sf_path = "./build/sf-host";
#endif
	if ((env = getenv("LUXCHESS_SF")))
		sf_path = env;
	return sf_path;
}

#ifdef LUXCHESS_HOST
/* the laptop build plays LUXCHESS_KEYS: up,down,left,right,ok,back,menu,undo,hint (keys), wait
 * (for the engine), sleep:MS, shot:NAME (NAME.ppm), result:N (the result card of game_state() N,
 * for screens of every result), quit. Steps wait for animations to end, except shot:spin* which is
 * taken in the middle of a board turn. Returns the next step, NULL at the end. */
static char *script_step(char *pending, uint64_t now)
{
	static uint64_t sleep_until;
	if (pending && !V.mv.on && !V.spin.on) {
		if (!strcmp(pending, "wait")) {
			if (!job_busy())
				pending = strtok(NULL, ",");
		} else if (!strncmp(pending, "sleep:", 6)) {
			if (!sleep_until)
				sleep_until = now + (uint64_t)atoi(pending + 6);
			if (now >= sleep_until) {
				sleep_until = 0;
				pending = strtok(NULL, ",");
			}
		} else if (!strncmp(pending, "shot:", 5)) {
			render();
			shot(pending + 5);
			pending = strtok(NULL, ",");
		} else if (!strncmp(pending, "result:", 7)) {
			G.result = atoi(pending + 7);
			V.over_open = V.dirty_all = 1;
			pending = strtok(NULL, ",");
		} else {
			static const char *const names[] = { "", "up", "down", "left", "right", "ok", "back", "menu", "undo", "hint" };
			for (int a = 1; a < 10; a++)
				if (!strcmp(pending, names[a]))
					dispatch(a);
			if (!strcmp(pending, "quit"))
				quit = 1;
			pending = strtok(NULL, ",");
		}
		if (!pending && !quit)
			quit = 1;
	}
	if (V.spin.on && pending && !strncmp(pending, "shot:spin", 9) && now - V.spin.t0 > 200) {
		render();
		shot(pending + 5);
		pending = strtok(NULL, ",");
	}
	return pending;
}
#endif

int main(int argc, char **argv)
{
	(void)argc;
	(void)argv;
	game_init();
	const char *sf_path = read_settings();
	FILE *oom = fopen("/proc/self/oom_score_adj", "w");
	if (oom) {
		fputs("300", oom);
		fclose(oom);
	}
	buf = aligned_alloc(32, (size_t)SW * SH * 4); /* rows of whole cache lines (copy_px, fill) */
	scene = aligned_alloc(32, (size_t)SW * SH * 4);
	if (!buf || !scene)
		return 1;
	for (int y = 0; y < SH; y++) /* the menu's warm near-black, a little lighter at the top */
		bg_row[y] = RGB(24 - y * 11 / SH, 22 - y * 10 / SH, 20 - y * 9 / SH);
	eng_init();
	if (jobs_init(sf_path))
		return 1;
	signal(SIGTERM, on_quit);
	signal(SIGINT, on_quit);
	signal(SIGHUP, on_quit);
	signal(SIGCONT, on_cont);
	signal(SIGPIPE, SIG_IGN);
	jobs_warm(); /* Stockfish needs a second to start: start it now */
	if (!load_state())
		open_newgame(); /* first start: choose the opponent (a finished game shows its result card) */
#ifndef LUXCHESS_HOST
	if (display_open()) {
		display_close();
		jobs_shutdown();
		return 1;
	}
	input_open();
#endif
	render_all();
	if (!V.nd_open)
		maybe_ai();

#ifdef LUXCHESS_HOST
	char script[4096] = "";
	const char *keys = getenv("LUXCHESS_KEYS");
	if (keys)
		snprintf(script, sizeof(script), "%s", keys);
	char *pending = strtok(script, ",");
#endif
	uint64_t next_dots = 0, next_pulse = 0;
	while (!quit) {
		struct pollfd pf[MAX_FDS];
		int nj = jobs_fds(pf), ni = input_fds(pf + nj);
		uint64_t now = now_ms();
		long timeout = 1000;
		if (V.mv.on || V.spin.on)
			timeout = 10; /* animating */
		else if (pulse_on() && timeout > 70)
			timeout = 70; /* the breathing frame */
		if (job_busy()) {
			long d = next_dots > now ? (long)(next_dots - now) : 0;
			timeout = d < timeout ? d : timeout;
		}
		timeout = jobs_timeout(now, timeout);
		timeout = input_timeout(now, timeout);
#ifdef LUXCHESS_HOST
		if (pending && timeout > 30)
			timeout = 30;
#endif
		poll(pf, (nfds_t)(nj + ni), (int)timeout);
		jobs_poll(pf, nj);
		input_poll(pf + nj, ni);
		now = now_ms();
		jobs_tick(now);
		input_tick(now);
		if (pulse_on() && !V.mv.on && now >= next_pulse) {
			mark(V.cursor);
			next_pulse = now + 70;
		}
		if (job_busy() && now >= next_dots) {
			V.dirty_card = 1; /* the "Thinking..." dots */
			next_dots = now + 400;
		}
#ifdef LUXCHESS_HOST
		pending = script_step(pending, now);
#endif
		render();
	}
	jobs_shutdown();
	save_state();
#ifndef LUXCHESS_HOST
	display_close();
#endif
	return 0;
}
