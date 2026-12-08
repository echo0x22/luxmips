/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxarcade: start-up, the main loop (input, the game's timers, the screen), the two cards every game
 * shares (pause; the end of a game) and the best scores. Which game: argv[1] (blocks, mines, snake).
 * Laptop build: LUXARCADE_KEYS="ok,left,sleep:500,shot:NAME,quit" drives it on a simulated clock and
 * writes NAME.ppm; LUXARCADE_SEED fixes the random numbers, LUXARCADE_DATA the best-score folder. */
#define _GNU_SOURCE
#include "arcade.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

volatile sig_atomic_t quit;
struct game *game;

/* ---------------------------------------------------------------- texts */
static int ru = -1;

int lang_ru(void)
{
	if (ru < 0) {
		char code[16] = "";
		const char *e = getenv("LUXARCADE_LANG");
		if (!e)
			e = getenv("LUXMIPS_LANG");
		if (e) {
			snprintf(code, sizeof(code), "%s", e);
		} else {
			FILE *f = fopen("/var/lib/luxmips/lang", "r");
			if (f) {
				if (!fgets(code, sizeof(code), f))
					code[0] = 0;
				fclose(f);
			}
		}
		ru = !strncmp(code, "ru", 2);
	}
	return ru;
}

static const char *const TEXT[T_N][2] = {
	[T_BLOCKS] = { "Blocks", "Блоки" },
	[T_MINES] = { "Mines", "Сапёр" },
	[T_SNAKE] = { "Snake", "Змейка" },
	[T_PAUSE] = { "Pause", "Пауза" },
	[T_CONTINUE] = { "Continue", "Продолжить" },
	[T_NEW] = { "New game", "Новая игра" },
	[T_EXIT] = { "Exit", "Выйти" },
	[T_OVER] = { "Game over", "Игра окончена" },
	[T_SCORE] = { "Score", "Очки" },
	[T_BEST] = { "Best", "Рекорд" },
	[T_LINES] = { "Lines", "Линии" },
	[T_LEVEL] = { "Level", "Уровень" },
	[T_NEXT] = { "Next", "Дальше" },
	[T_RECORD] = { "New record!", "Новый рекорд!" },
	[T_AGAIN] = { "Play again", "Ещё раз" },
	[T_FIELD] = { "Field", "Поле" },
	[T_EASY] = { "Easy · 9×9", "Лёгкое · 9×9" },
	[T_MEDIUM] = { "Medium · 16×16", "Среднее · 16×16" },
	[T_HARD] = { "Hard · 30×16", "Сложное · 30×16" },
	[T_LEFT_MINES] = { "Mines left", "Осталось мин" },
	[T_TIME] = { "Time", "Время" },
	[T_LENGTH] = { "Length", "Длина" },
	[T_CLEARED] = { "Field cleared!", "Поле разминировано!" },
	[T_BOOM] = { "Boom!", "Бабах!" },
	[T_CRASH] = { "Crashed", "Врезалась" },
	[T_K_MOVE] = { "move", "двигать" },
	[T_K_ROTATE] = { "turn", "повернуть" },
	[T_K_DROP] = { "drop", "бросить" },
	[T_K_FASTER] = { "faster", "быстрее" },
	[T_K_PAUSE] = { "pause", "пауза" },
	[T_K_OPEN] = { "open", "открыть" },
	[T_K_FLAG] = { "flag", "флажок" },
	[T_K_TURN] = { "steer", "рулить" },
	[T_K_CHOOSE] = { "choose", "выбрать" },
	[T_K_EXIT] = { "exit", "выйти" },
	[T_DOUBLE] = { "Two lines", "Две линии" },
	[T_TRIPLE] = { "Three lines", "Три линии" },
	[T_QUAD] = { "Four lines!", "Четыре линии!" },
	[T_SPEED] = { "Speed", "Скорость" },
	[T_FIRST_OPEN] = { "The first square is always safe", "Первая клетка всегда без мины" },
	[T_K_CONTINUE] = { "continue", "продолжить" },
	[T_LEVEL_UP] = { "Level %ld", "Уровень %ld" },
	[T_WALLS] = { "Walls", "Стены" },
	[T_WALLS_SOLID] = { "Solid", "Убивают" },
	[T_WALLS_WRAP] = { "Wrap around", "Переносят" },
};

const char *T(int id)
{
	return TEXT[id][lang_ru()];
}

/* ---------------------------------------------------------------- time, random numbers */
#ifdef LUXARCADE_HOST
static uint64_t sim_now = 1000;
uint64_t now_ms(void)
{
	return sim_now;
}
#else
uint64_t now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}
#endif

static uint32_t rs = 0x9e3779b9u;
uint32_t rnd(void)
{
	rs ^= rs << 13;
	rs ^= rs >> 17;
	rs ^= rs << 5;
	return rs;
}

/* ---------------------------------------------------------------- best scores: "<key> <value>" lines */
const char *data_dir(void)
{
	const char *d = getenv("LUXARCADE_DATA");
	return d ? d : "/var/lib/luxmips/arcade";
}

static int best_read(char lines[][64], int max)
{
	char path[256];
	snprintf(path, sizeof(path), "%s/best", data_dir());
	FILE *f = fopen(path, "r");
	int n = 0;
	if (!f)
		return 0;
	while (n < max && fgets(lines[n], 64, f))
		if (strchr(lines[n], ' '))
			n++;
	fclose(f);
	return n;
}

long best_get(const char *key)
{
	char lines[32][64];
	int n = best_read(lines, 32);
	size_t kl = strlen(key);
	for (int i = 0; i < n; i++)
		if (!strncmp(lines[i], key, kl) && lines[i][kl] == ' ')
			return atol(lines[i] + kl + 1);
	return 0;
}

void best_put(const char *key, long v)
{
	char lines[32][64], path[256], tmp[272];
	int n = best_read(lines, 31), i;
	size_t kl = strlen(key);
	for (i = 0; i < n; i++)
		if (!strncmp(lines[i], key, kl) && lines[i][kl] == ' ')
			break;
	snprintf(lines[i], 64, "%s %ld\n", key, v);
	if (i == n)
		n++;
	mkdir(data_dir(), 0755);
	snprintf(path, sizeof(path), "%s/best", data_dir());
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	FILE *f = fopen(tmp, "w");
	if (!f)
		return;
	for (i = 0; i < n; i++)
		fputs(lines[i], f);
	if (fclose(f) == 0)
		rename(tmp, path);
}

/* ---------------------------------------------------------------- what goes to the screen */
#define MAX_DIRTY 48
static int nd, dr[MAX_DIRTY][4], full;

void dirty(int x, int y, int w, int h)
{
	if (full || w <= 0 || h <= 0)
		return;
	if (nd == MAX_DIRTY) {
		full = 1;
		return;
	}
	dr[nd][0] = x, dr[nd][1] = y, dr[nd][2] = w, dr[nd][3] = h;
	nd++;
}

static void flush(void)
{
	if (full)
		present(0, 0, SW, SH);
	else
		for (int i = 0; i < nd; i++)
			present(dr[i][0], dr[i][1], dr[i][2], dr[i][3]);
	nd = full = 0;
}

/* ---------------------------------------------------------------- the cards */
enum { CARD_NONE, CARD_PAUSE, CARD_OVER };
static int card, row;
static struct {
	int won, record;
	long score, best;
	char big[32], line[96];
} ov;
#define CW 560

static int pause_rows(int *ids)
{
	int n = 0;
	ids[n++] = T_CONTINUE;
	ids[n++] = T_NEW;
	if (game->option_names)
		ids[n++] = game->option_label;
	ids[n++] = T_EXIT;
	return n;
}

static void card_frame(int y, int h, const char *title, uint32_t tc)
{
	int x = (SW - CW) / 2;
	round_rect_under(x - 6, y - 6, CW + 12, h + 12, 30, C_BLACK, 110, x, y, CW, h, 26); /* the card covers the rest */
	round_rect(x, y, CW, h, 26, C_PANEL, 255);
	round_frame(x, y, CW, h, 26, 1, C_LINE, 255);
	text_c(&f44, SW / 2, y + 74, title, tc);
}

static void card_row(int y, const char *label, const char *value, int sel)
{
	int x = (SW - CW) / 2 + 40, w = CW - 80;
	if (sel) {
		round_rect(x, y, w, 56, 16, C_AMBER, 255);
		text(&f28, x + 26, y + 38, label, RGB(28, 20, 8), 255);
		if (value)
			text_r(&f24, x + w - 26, y + 37, value, RGB(60, 40, 10));
	} else {
		text(&f28, x + 26, y + 38, label, C_TEXT, 255);
		if (value)
			text_r(&f24, x + w - 26, y + 37, value, C_MUTE);
	}
}

static void draw_card(void)
{
	if (card == CARD_PAUSE) {
		int ids[6], n = pause_rows(ids), h = 130 + n * 64 + 70, y = (SH - h) / 2;
		card_frame(y, h, T(T_PAUSE), C_INK);
		for (int i = 0; i < n; i++) {
			const char *v = NULL;
			char tmp[64];
			if (game->option_names && ids[i] == game->option_label) {
				snprintf(tmp, sizeof(tmp), "←  %s  →", T(game->option_names[game->option]));
				v = tmp;
			}
			card_row(y + 116 + i * 64, T(ids[i]), v, i == row);
		}
		int cx = (SW - CW) / 2 + 66;
		cx = chip(cx, y + h - 30, "OK", T(T_K_CHOOSE));
		chip(cx, y + h - 30, key_name(A_BACK), T(T_K_CONTINUE));
		dirty((SW - CW) / 2 - 6, y - 6, CW + 12, h + 12);
	} else if (card == CARD_OVER) {
		int h = 470, y = (SH - h) / 2;
		char best[64];
		card_frame(y, h, ov.won ? ov.line : T(T_OVER), ov.won ? C_MINT : C_INK);
		if (!ov.won && ov.line[0])
			text_c(&f24, SW / 2, y + 112, ov.line, C_MUTE);
		text_c(&f72, SW / 2, y + 210, ov.big, ov.record ? C_GOLD : C_INK);
		if (ov.record) {
			text_c(&f28, SW / 2, y + 262, T(T_RECORD), C_GOLD);
		} else {
			snprintf(best, sizeof(best), "%s: ", T(T_BEST));
			int w = text_w(&f24, best), bx;
			char num[32];
			if (game == &mines_game)
				fmt_time(num, sizeof(num), ov.best);
			else
				fmt_num(num, sizeof(num), ov.best);
			bx = SW / 2 - (w + text_w(&f24, num)) / 2;
			bx = text(&f24, bx, y + 260, best, C_MUTE, 255);
			text(&f24, bx, y + 260, num, C_TEXT, 255);
		}
		card_row(y + 300, T(T_AGAIN), NULL, row == 0);
		card_row(y + 364, T(T_EXIT), NULL, row == 1);
		dirty((SW - CW) / 2 - 6, y - 6, CW + 12, h + 12);
	}
}

void redraw_all(void)
{
	static int stats = -1;
	uint64_t t0 = now_ms();
	if (stats < 0)
		stats = getenv("LUXARCADE_STATS") != NULL;
	no_clip();
	game->draw();
	if (card)
		draw_card();
	full = 1;
	if (stats)
		fprintf(stderr, "luxarcade: whole screen drawn in %d ms\n", (int)(now_ms() - t0));
}

static void card_close(void)
{
	card = CARD_NONE;
	redraw_all();
}

void pause_open(void)
{
	if (card)
		return;
	card = CARD_PAUSE;
	row = 0;
	if (game->paused)
		game->paused(1);
	draw_card();
}

void game_over(int won, long score, long best, int record, const char *big, const char *line)
{
	ov.won = won;
	ov.score = score;
	ov.best = best;
	ov.record = record;
	snprintf(ov.big, sizeof(ov.big), "%s", big);
	snprintf(ov.line, sizeof(ov.line), "%s", line ? line : "");
	card = CARD_OVER;
	row = 0;
	draw_card();
}

/* the option (field, walls) is remembered between runs, in the best file */
static void option_key(char *k, int cap)
{
	snprintf(k, (size_t)cap, "%s.option", game->id);
}

static void new_game(void)
{
	if (game->option_names) {
		char k[32];
		option_key(k, sizeof(k));
		if (best_get(k) != game->option)
			best_put(k, game->option);
	}
	card = CARD_NONE;
	game->start();
	redraw_all();
}

void dispatch(int a)
{
	if (card == CARD_PAUSE) {
		int ids[6], n = pause_rows(ids);
		if (a == A_UP || a == A_DOWN) {
			row = (row + (a == A_DOWN ? 1 : n - 1)) % n;
			draw_card();
		} else if ((a == A_LEFT || a == A_RIGHT) && game->option_names && ids[row] == game->option_label) {
			game->option = (game->option + (a == A_RIGHT ? 1 : game->n_options - 1)) % game->n_options;
			draw_card();
		} else if (a == A_BACK || a == A_MENU || a == A_ALT || (a == A_OK && ids[row] == T_CONTINUE)) {
			if (game->paused)
				game->paused(0);
			card_close();
		} else if (a == A_OK && (ids[row] == T_NEW || (game->option_names && ids[row] == game->option_label))) {
			new_game();
		} else if (a == A_OK && ids[row] == T_EXIT) {
			quit = 1;
		}
		return;
	}
	if (card == CARD_OVER) {
		if (a == A_UP || a == A_DOWN) {
			row ^= 1;
			draw_card();
		} else if (a == A_OK) {
			if (row == 0)
				new_game();
			else
				quit = 1;
		} else if (a == A_BACK) {
			quit = 1;
		}
		return;
	}
	if (a == A_MENU) {
		pause_open();
		return;
	}
	game->action(a);
}

void pointer_event(int x, int y, int click)
{
	if (!card && game->pointer)
		game->pointer(x, y, click);
	else if (click)
		dispatch(A_OK);
}

static void on_signal(int sig)
{
	(void)sig;
	quit = 1;
}

/* ---------------------------------------------------------------- the loop */
static long run_ticks(uint64_t now)
{
	return card ? -1 : game->tick(now); /* nothing moves under a card: a game ends its animation first */
}

#ifdef LUXARCADE_HOST
static int key_by_name(const char *k)
{
	static const char *const names[] = { "", "up", "down", "left", "right", "ok", "back", "menu", "alt", "alt2" };
	for (int i = 1; i < (int)(sizeof(names) / sizeof(names[0])); i++)
		if (!strcmp(k, names[i]))
			return i;
	return 0;
}

static void sim_sleep(long ms)
{
	uint64_t end = sim_now + (uint64_t)ms;
	while (sim_now < end && !quit) {
		long t = run_ticks(sim_now);
		uint64_t next = t < 0 ? end : sim_now + (uint64_t)(t < 1 ? 1 : t);
		sim_now = next < end ? next : end;
	}
	run_ticks(sim_now);
}

static void host_script(const char *s)
{
	char tok[128];
	while (*s && !quit) {
		size_t n = strcspn(s, ",");
		snprintf(tok, sizeof(tok), "%.*s", (int)n, s);
		s += n + (s[n] == ',');
		if (!strncmp(tok, "sleep:", 6)) {
			sim_sleep(atol(tok + 6));
		} else if (!strncmp(tok, "shot:", 5)) {
			flush();
			shot(tok + 5);
		} else if (!strcmp(tok, "quit")) {
			quit = 1;
		} else {
			char *x = strchr(tok, '*');
			int times = x ? atoi(x + 1) : 1;
			if (x)
				*x = 0;
			int a = key_by_name(tok);
			if (!a) {
				fprintf(stderr, "luxarcade: unknown key %s\n", tok);
				continue;
			}
			for (int i = 0; i < times; i++) {
				dispatch(a);
				sim_sleep(20);
			}
		}
	}
	flush();
}
#endif

int main(int argc, char **argv)
{
	const char *which = argc > 1 ? argv[1] : "blocks";
	game = !strcmp(which, "mines") ? &mines_game : !strcmp(which, "snake") ? &snake_game : &blocks_game;
	const char *seed = getenv("LUXARCADE_SEED");
	rs = seed ? (uint32_t)strtoul(seed, NULL, 0) | 1u : (((uint32_t)time(NULL) * 2654435761u) ^ (uint32_t)getpid()) | 1u;
	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	signal(SIGHUP, on_signal);
	buf = aligned_alloc(32, (size_t)SW * SH * 4); /* rows of whole cache lines (copy_px) */
	if (!buf)
		return 1;
	memset(buf, 0, (size_t)SW * SH * 4);
	look_init();
	if (game->option_names) {
		char k[32];
		option_key(k, sizeof(k));
		long o = best_get(k);
		game->option = o >= 0 && o < game->n_options ? (int)o : 0;
	}
	game->init();
	canvas_free();
	game->start();
#ifdef LUXARCADE_HOST
	redraw_all();
	const char *keys = getenv("LUXARCADE_KEYS");
	host_script(keys ? keys : "shot:luxarcade,quit");
	return 0;
#else
	if (display_open())
		return 1;
	input_open();
	redraw_all();
	flush();
	while (!quit) {
		struct pollfd pf[32];
		int n = input_fds(pf);
		uint64_t now = now_ms();
		long t = run_ticks(now);
		if (getenv("LUXARCADE_STATS") && (nd || full)) {
			uint64_t d = now_ms();
			flush();
			fprintf(stderr, "luxarcade: tick %d ms, to screen %d ms\n", (int)(d - now), (int)(now_ms() - d));
		}
		flush();
		long timeout = input_timeout(now, t < 0 ? 1000 : t);
		if (poll(pf, (nfds_t)n, (int)timeout) < 0 && errno != EINTR)
			break;
		input_poll(pf, n);
		input_tick(now_ms());
		flush();
	}
	display_close();
	return 0;
#endif
}
