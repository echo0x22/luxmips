/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxchess match runner (laptop): plays games between two players and prints the score.
 *   match A B GAMES [stockfish]      A, B: lv:N (a level of levels.h) | own:LEVEL:NODES | sf:SKILL:NODES
 * Node budgets make the result independent of the machine: the projector's speeds are ~147 000
 * nodes/s for our engine and ~28 000 for Stockfish (so own:6:735000 = our engine at think() level 6 for 5 s).
 * Games start with 2-6 random plies from the book; 300 plies without a result = draw. */
#include "../engine.h"
#include "../levels.h"
#include "../sf.h"
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct player { int sf, level, skill, nodes; char name[32]; };

static int parse(const char *s, struct player *p)
{
	memset(p, 0, sizeof(*p));
	snprintf(p->name, sizeof(p->name), "%s", s);
	if (!strncmp(s, "lv:", 3)) {
		int n = atoi(s + 3);
		if (n < 1 || n > NLEVELS)
			return -1;
		const struct lc_level *l = &LEVELS_TABLE[n];
		p->sf = l->sf, p->level = l->own, p->skill = l->skill, p->nodes = l->nodes;
		return 0;
	}
	if (!strncmp(s, "own:", 4))
		return sscanf(s + 4, "%d:%d", &p->level, &p->nodes) >= 1 ? 0 : -1;
	if (!strncmp(s, "sf:", 3)) {
		p->sf = 1;
		return sscanf(s + 3, "%d:%d", &p->skill, &p->nodes) == 2 ? 0 : -1;
	}
	return -1;
}

static pos_t P;
static struct sf SF;

static move_t ask(struct player *pl, uint32_t *seed)
{
	if (!pl->sf) {
		int score, depth;
		eng_max_nodes = (uint64_t)pl->nodes;
		return think(&P, pl->level, 0, NULL, &score, &depth, seed);
	}
	sf_go(&SF, &P, pl->skill, pl->nodes, 0);
	for (;;) {
		struct pollfd pf = { SF.out, POLLIN, 0 };
		poll(&pf, 1, 5000);
		int r = sf_read(&SF);
		if (r < 0) {
			fprintf(stderr, "stockfish died\n");
			exit(2);
		}
		if (r == 1)
			return parse_uci(&P, SF.best);
	}
}

int main(int argc, char **argv)
{
	struct player pl[2];
	if (argc < 4 || parse(argv[1], &pl[0]) || parse(argv[2], &pl[1])) {
		fprintf(stderr, "usage: match A B GAMES [stockfish]\n");
		return 1;
	}
	int games = atoi(argv[3]);
	eng_init();
	if ((pl[0].sf || pl[1].sf) && sf_start(&SF, argc > 4 ? argv[4] : "./build/sf-host")) {
		fprintf(stderr, "no stockfish\n");
		return 1;
	}
	uint32_t seed = 0x5eed1234u;
	double score_a = 0;
	int w = 0, d = 0, l = 0;
	for (int g = 0; g < games; g++) {
		int a_white = !(g & 1);
		pos_start(&P);
		sf_newgame(&SF);
		seed = seed * 1103515245u + 12345u;
		int opening = 2 + (int)((seed >> 16) % 5);
		for (int i = 0; i < opening; i++) {
			move_t m = book_move(&P, &seed);
			if (!m)
				break;
			make_move(&P, m);
		}
		int st;
		while ((st = game_state(&P)) == GS_PLAYING && P.nhist < 300) {
			int a_to_move = (P.side == WHITE) == a_white;
			move_t m = ask(&pl[a_to_move ? 0 : 1], &seed);
			if (!m || !make_move(&P, m)) {
				fprintf(stderr, "illegal move from %s\n", pl[a_to_move ? 0 : 1].name);
				return 2;
			}
		}
		double sa = 0.5;
		if (st == GS_CHECKMATE) {
			int winner_white = P.side == BLACK;
			sa = winner_white == a_white ? 1 : 0;
		}
		score_a += sa;
		if (sa == 1) w++; else if (sa == 0) l++; else d++;
		printf("game %2d: %s %s, %d plies, state %d -> %s\n", g + 1, a_white ? pl[0].name : pl[1].name,
		       "(white)", P.nhist, st, sa == 1 ? "A wins" : sa == 0 ? "B wins" : "draw");
		fflush(stdout);
	}
	printf("RESULT %s vs %s: +%d =%d -%d, A scores %.1f/%d\n", pl[0].name, pl[1].name, w, d, l, score_a, games);
	sf_kill(&SF);
	return 0;
}
