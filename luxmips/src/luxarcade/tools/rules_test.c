/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxarcade rules on the laptop: each game checks itself (blocks_test() and the others, at the end of
 * its file); this provides what main.c would (a clock, random numbers, texts) and runs them. */
#include "../arcade.h"
#include <stdio.h>
#include <stdlib.h>

volatile sig_atomic_t quit;
struct game *game;
int rep_delay, rep_rate;
uint64_t test_clock = 1000;
static uint32_t rs = 12345;

uint64_t now_ms(void) { return test_clock; }
uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
void dirty(int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; }
void redraw_all(void) {}
void pause_open(void) {}
void game_over(int won, long score, long best, int record, const char *big, const char *line)
{
	(void)won; (void)score; (void)best; (void)record; (void)big; (void)line;
}
const char *data_dir(void) { return "/nonexistent"; }
long best_get(const char *key) { (void)key; return 0; }
void best_put(const char *key, long v) { (void)key; (void)v; }
int lang_ru(void) { return 0; }
const char *T(int id) { (void)id; return "x"; }

int blocks_test(void);
int mines_test(void);
int snake_test(void);

int main(void)
{
	buf = calloc((size_t)SW * SH, 4);
	look_init();
	blocks_game.init();
	mines_game.init();
	snake_game.init();
	int f = blocks_test() + mines_test() + snake_test();
	printf("rules: %s (%d failed)\n", f ? "FAILED" : "ok", f);
	return f != 0;
}
