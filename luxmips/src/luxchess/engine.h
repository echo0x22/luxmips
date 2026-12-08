/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxchess engine: rules, search and evaluation. Integer only: the projector's CPU has no FPU. */
#ifndef LUXCHESS_ENGINE_H
#define LUXCHESS_ENGINE_H
#include <stdint.h>

enum { WHITE = 0, BLACK = 8 };
enum { EMPTY = 0, PAWN = 1, KNIGHT, BISHOP, ROOK, QUEEN, KING };
#define COLOR(p) ((p) & 8)
#define TYPE(p) ((p) & 7)
#define OFFBOARD(sq) ((sq) & 0x88)
#define SQ(file, rank) ((rank) * 16 + (file))

/* move: from | to << 7 | promotion piece type << 14 | flags; 0 = no move */
typedef uint32_t move_t;
#define M_FROM(m) ((int)((m) & 127))
#define M_TO(m) ((int)(((m) >> 7) & 127))
#define M_PROMO(m) ((int)(((m) >> 14) & 7))
#define MF_CAPTURE (1u << 17)
#define MF_EP (1u << 18)
#define MF_CASTLE (1u << 19)
#define MF_DOUBLE (1u << 20)

#define MAX_PLY 96
#define MAX_HIST 1400 /* moves of a game plus the search's own */
#define MATE 30000

typedef struct {
	move_t m;             /* 0: a null move (search only) */
	uint8_t captured;
	uint8_t castle;
	int8_t ep;
	uint16_t halfmove;
	uint64_t hash;        /* of the position before the move */
} undo_t;

typedef struct {
	uint8_t sq[128];      /* 0x88 board: rank * 16 + file, a1 = 0 */
	int side;             /* WHITE or BLACK to move */
	int castle;           /* 1 K, 2 Q, 4 k, 8 q */
	int ep;               /* en passant target square or -1 */
	int halfmove, fullmove;
	int king[2];          /* [color >> 3] */
	uint64_t hash;
	int nhist;            /* moves made since the start position */
	undo_t hist[MAX_HIST];
} pos_t;

enum { GS_PLAYING, GS_CHECKMATE, GS_STALEMATE, GS_DRAW_REPETITION, GS_DRAW_FIFTY, GS_DRAW_MATERIAL };

void eng_init(void);                         /* once: hash keys, transposition table */
void pos_start(pos_t *p);
int pos_fen(pos_t *p, const char *fen);       /* 0 = ok */
int gen_moves(const pos_t *p, move_t *list, int captures_only); /* pseudo-legal */
int legal_moves(pos_t *p, move_t *list);
int make_move(pos_t *p, move_t m);            /* 0 = illegal, nothing changed */
void unmake_move(pos_t *p);
int attacked(const pos_t *p, int sq, int by);
int in_check(const pos_t *p);
int game_state(pos_t *p);
uint64_t perft(pos_t *p, int depth);
void move_to_uci(move_t m, char *out);        /* "e2e4", "e7e8q" */
move_t parse_uci(pos_t *p, const char *s);    /* a legal move or 0 */
void pos_to_fen(const pos_t *p, char *out);   /* out: at least 100 bytes */
uint64_t pos_full_hash(const pos_t *p);       /* recomputed from scratch (checks) */
void move_to_san(pos_t *p, move_t m, char *out); /* "Nf3", "exd5", "O-O", "e8=Q+" */
move_t book_move(pos_t *p, uint32_t *seed);   /* from the start position only; 0 = out of book */
/* level 1..6; ms > 0 overrides the level's time; *stop (another thread) ends the search early */
move_t think(pos_t *p, int level, int ms, volatile int *stop, int *score, int *depth, uint32_t *seed);
extern uint64_t eng_nodes;
extern uint64_t eng_max_nodes;                /* > 0: think() stops after this many nodes (tests, matches) */
#endif
