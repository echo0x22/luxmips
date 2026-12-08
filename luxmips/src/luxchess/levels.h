/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxchess difficulty levels, shared by the game and tools/match.c.
 * 1-3: our own engine (engine.c) at a fixed depth with noise; 4-8: Stockfish 10 with its Skill
 * Level and a node budget (the projector searches ~28 000 nodes/s with it, so the budget sets
 * the thinking time; ms is only a cap). Checked by matches on the laptop: tools/match.c. The
 * names are in the catalogs (lang/<code>.lang: level.1 ... level.8). */
#ifndef LUXCHESS_LEVELS_H
#define LUXCHESS_LEVELS_H
#define NLEVELS 8
struct lc_level {
	int sf;          /* 0 = own engine, 1 = Stockfish */
	int own;         /* own engine: think() level */
	int skill;       /* Stockfish: Skill Level 0..20 */
	int nodes, ms;   /* Stockfish: node budget, time cap */
};
static const struct lc_level LEVELS_TABLE[NLEVELS + 1] = {
	{ 0, 1, 0, 0, 0 },
	{ 0, 1, 0, 0, 0 },          /* Beginner */
	{ 0, 2, 0, 0, 0 },          /* Learner */
	{ 0, 3, 0, 0, 0 },          /* Casual */
	{ 1, 0, 5, 8000, 1500 },    /* Improver */
	{ 1, 0, 8, 12000, 2000 },   /* Club player */
	{ 1, 0, 12, 25000, 3000 },  /* Strong club */
	{ 1, 0, 18, 80000, 5500 },  /* Master */
	{ 1, 0, 20, 160000, 9000 }, /* Grandmaster */
};
#endif
