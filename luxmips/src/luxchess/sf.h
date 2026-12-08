/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxchess: Stockfish as a child process, spoken to over UCI. Nonblocking: the caller polls
 * sf.out and calls sf_read(); every "go" gets exactly one "bestmove", and a cancelled search's
 * answer is recognised by its number and dropped. */
#ifndef LUXCHESS_SF_H
#define LUXCHESS_SF_H
#include <sys/types.h>
#include "engine.h"

struct sf {
	pid_t pid;
	int in, out;              /* our ends: write to its stdin, read its stdout; -1 = not running */
	int ready;                /* "readyok" seen */
	unsigned sent, done, want; /* go commands sent / answered; want = the one whose answer counts */
	char best[8];             /* answer to "want", once it arrives */
	int score, mate, depth;   /* last "info" of the current search (score in centipawns, side to move) */
	char line[1024];
	int len;
};

int sf_start(struct sf *s, const char *path);   /* 0 = started (it initialises for ~1 s on the projector) */
void sf_kill(struct sf *s);
int sf_alive(const struct sf *s);
/* skill 0..20; nodes/ms 0 = no limit (one of them must be set) */
void sf_go(struct sf *s, const pos_t *p, int skill, int nodes, int ms);
void sf_cancel(struct sf *s);                   /* "stop"; the answer will be dropped */
void sf_newgame(struct sf *s);
/* reads what is there; 1 = the wanted answer arrived (in best), -1 = the process has gone */
int sf_read(struct sf *s);
int sf_busy(const struct sf *s);
#endif
