/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxchess engine.
 * Board: 0x88 mailbox. Moves: pseudo-legal generation, legality by "is my king attacked after
 * the move". Search: iterative deepening, principal variation search with a transposition table,
 * null move, reverse futility and futility pruning, late move reductions, killer and history
 * ordering, check extension, quiescence over captures. Evaluation: material and tapered
 * piece-square tables, mobility, pawn structure, passed pawns, rooks on open files, bishop pair,
 * king shelter. Integer arithmetic only. */
#include "engine.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const int N_DIRS[8] = { 33, 31, 18, 14, -33, -31, -18, -14 };
static const int K_DIRS[8] = { 1, -1, 16, -16, 15, 17, -15, -17 };
static const int B_DIRS[4] = { 15, 17, -15, -17 };
static const int R_DIRS[4] = { 1, -1, 16, -16 };

static uint64_t z_piece[16][128], z_side, z_castle[16], z_ep[8];
static uint8_t castle_mask[128];
uint64_t eng_nodes, eng_max_nodes;

static uint64_t rnd_state = 0x9e3779b97f4a7c15ULL;
static uint64_t rnd64(void)
{
	uint64_t x = rnd_state;
	x ^= x << 13;
	x ^= x >> 7;
	x ^= x << 17;
	return rnd_state = x;
}

static uint32_t rnd32(uint32_t *s)
{
	uint32_t x = *s ? *s : 0x12345678u;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return *s = x;
}

/* ---------------------------------------------------------------- transposition table */
enum { TT_NONE, TT_EXACT, TT_LOWER, TT_UPPER };
typedef struct {
	uint32_t key;
	move_t move;
	int16_t score;
	int8_t depth;
	uint8_t flag;
} tt_entry;
#define TT_BITS 18 /* 256 Ki entries, 3 MiB */
static tt_entry *tt;
static uint32_t tt_mask;

void eng_init(void)
{
	for (int p = 0; p < 16; p++)
		for (int s = 0; s < 128; s++)
			z_piece[p][s] = rnd64();
	z_side = rnd64();
	for (int i = 0; i < 16; i++)
		z_castle[i] = rnd64();
	for (int i = 0; i < 8; i++)
		z_ep[i] = rnd64();
	memset(castle_mask, 15, sizeof(castle_mask));
	castle_mask[0x00] &= ~2;
	castle_mask[0x04] &= ~3;
	castle_mask[0x07] &= ~1;
	castle_mask[0x70] &= ~8;
	castle_mask[0x74] &= ~12;
	castle_mask[0x77] &= ~4;
	if (!tt) {
		tt_mask = (1u << TT_BITS) - 1;
		tt = calloc((size_t)tt_mask + 1, sizeof(*tt));
		if (!tt) {
			tt_mask = (1u << 14) - 1;
			tt = calloc((size_t)tt_mask + 1, sizeof(*tt));
		}
	}
}

uint64_t pos_full_hash(const pos_t *p);
static uint64_t full_hash(const pos_t *p)
{
	uint64_t h = 0;
	for (int sq = 0; sq < 128; sq++)
		if (!OFFBOARD(sq) && p->sq[sq])
			h ^= z_piece[p->sq[sq]][sq];
	if (p->side == BLACK)
		h ^= z_side;
	h ^= z_castle[p->castle];
	if (p->ep >= 0)
		h ^= z_ep[p->ep & 7];
	return h;
}

uint64_t pos_full_hash(const pos_t *p)
{
	return full_hash(p);
}

/* ---------------------------------------------------------------- positions */
int pos_fen(pos_t *p, const char *f)
{
	static const char pcs[] = "PNBRQK";
	int rank = 7, file = 0;
	memset(p, 0, sizeof(*p) - sizeof(p->hist));
	p->nhist = 0;
	p->ep = -1;
	p->king[0] = p->king[1] = -1;
	for (; *f && *f != ' '; f++) {
		if (*f == '/') {
			rank--;
			file = 0;
		} else if (*f >= '1' && *f <= '8') {
			file += *f - '0';
		} else {
			const char *c = strchr(pcs, *f >= 'a' ? *f - 32 : *f);
			if (!c || !*c || file > 7 || rank < 0)
				return -1;
			int pc = (int)(c - pcs) + 1 + (*f >= 'a' ? BLACK : WHITE);
			p->sq[SQ(file, rank)] = (uint8_t)pc;
			if (TYPE(pc) == KING)
				p->king[COLOR(pc) >> 3] = SQ(file, rank);
			file++;
		}
	}
	if (p->king[0] < 0 || p->king[1] < 0)
		return -1;
	while (*f == ' ')
		f++;
	p->side = *f == 'b' ? BLACK : WHITE;
	if (*f)
		f++;
	while (*f == ' ')
		f++;
	for (; *f && *f != ' '; f++)
		p->castle |= *f == 'K' ? 1 : *f == 'Q' ? 2 : *f == 'k' ? 4 : *f == 'q' ? 8 : 0;
	while (*f == ' ')
		f++;
	if (f[0] >= 'a' && f[0] <= 'h' && f[1] >= '1' && f[1] <= '8') {
		p->ep = SQ(f[0] - 'a', f[1] - '1');
		f += 2;
	} else if (*f) {
		f++;
	}
	p->fullmove = 1;
	sscanf(f, "%d %d", &p->halfmove, &p->fullmove);
	if (p->fullmove < 1)
		p->fullmove = 1;
	p->hash = full_hash(p);
	return 0;
}

void pos_to_fen(const pos_t *p, char *o)
{
	for (int r = 7; r >= 0; r--) {
		int empty = 0;
		for (int f = 0; f < 8; f++) {
			int pc = p->sq[SQ(f, r)];
			if (!pc) {
				empty++;
				continue;
			}
			if (empty)
				*o++ = (char)('0' + empty);
			empty = 0;
			char c = " PNBRQK"[TYPE(pc)];
			*o++ = COLOR(pc) ? (char)(c + 32) : c;
		}
		if (empty)
			*o++ = (char)('0' + empty);
		if (r)
			*o++ = '/';
	}
	*o++ = ' ';
	*o++ = p->side == WHITE ? 'w' : 'b';
	*o++ = ' ';
	if (!p->castle)
		*o++ = '-';
	if (p->castle & 1)
		*o++ = 'K';
	if (p->castle & 2)
		*o++ = 'Q';
	if (p->castle & 4)
		*o++ = 'k';
	if (p->castle & 8)
		*o++ = 'q';
	*o++ = ' ';
	if (p->ep >= 0) {
		*o++ = (char)('a' + (p->ep & 7));
		*o++ = (char)('1' + (p->ep >> 4));
	} else {
		*o++ = '-';
	}
	sprintf(o, " %d %d", p->halfmove, p->fullmove);
}

void pos_start(pos_t *p)
{
	pos_fen(p, "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1");
}

int attacked(const pos_t *p, int sq, int by)
{
	int t;
	if (by == WHITE) {
		t = sq - 15;
		if (!OFFBOARD(t) && p->sq[t] == (WHITE | PAWN))
			return 1;
		t = sq - 17;
		if (!OFFBOARD(t) && p->sq[t] == (WHITE | PAWN))
			return 1;
	} else {
		t = sq + 15;
		if (!OFFBOARD(t) && p->sq[t] == (BLACK | PAWN))
			return 1;
		t = sq + 17;
		if (!OFFBOARD(t) && p->sq[t] == (BLACK | PAWN))
			return 1;
	}
	for (int i = 0; i < 8; i++) {
		t = sq + N_DIRS[i];
		if (!OFFBOARD(t) && p->sq[t] == (by | KNIGHT))
			return 1;
		t = sq + K_DIRS[i];
		if (!OFFBOARD(t) && p->sq[t] == (by | KING))
			return 1;
	}
	for (int i = 0; i < 4; i++) {
		int d = B_DIRS[i];
		for (t = sq + d; !OFFBOARD(t); t += d) {
			int pc = p->sq[t];
			if (pc) {
				if (pc == (by | BISHOP) || pc == (by | QUEEN))
					return 1;
				break;
			}
		}
		d = R_DIRS[i];
		for (t = sq + d; !OFFBOARD(t); t += d) {
			int pc = p->sq[t];
			if (pc) {
				if (pc == (by | ROOK) || pc == (by | QUEEN))
					return 1;
				break;
			}
		}
	}
	return 0;
}

int in_check(const pos_t *p)
{
	return attacked(p, p->king[p->side >> 3], p->side ^ 8);
}

/* ---------------------------------------------------------------- moves */
#define ADD(f, t, pr, fl) (list[n++] = (move_t)((unsigned)(f) | ((unsigned)(t) << 7) | ((unsigned)(pr) << 14) | (fl)))

int gen_moves(const pos_t *p, move_t *list, int caps)
{
	int n = 0, us = p->side, them = us ^ 8;
	for (int sq = 0; sq < 128; sq++) {
		if (OFFBOARD(sq)) {
			sq += 7;
			continue;
		}
		int pc = p->sq[sq];
		if (!pc || COLOR(pc) != us)
			continue;
		int type = TYPE(pc), t;
		if (type == PAWN) {
			int fwd = us == WHITE ? 16 : -16;
			int start = us == WHITE ? 1 : 6, last = us == WHITE ? 7 : 0;
			t = sq + fwd;
			if (!OFFBOARD(t) && !p->sq[t]) {
				if ((t >> 4) == last) {
					ADD(sq, t, QUEEN, 0);
					if (!caps) {
						ADD(sq, t, KNIGHT, 0);
						ADD(sq, t, ROOK, 0);
						ADD(sq, t, BISHOP, 0);
					}
				} else if (!caps) {
					ADD(sq, t, 0, 0);
					if ((sq >> 4) == start && !p->sq[t + fwd])
						ADD(sq, t + fwd, 0, MF_DOUBLE);
				}
			}
			for (int k = -1; k <= 1; k += 2) {
				t = sq + fwd + k;
				if (OFFBOARD(t))
					continue;
				if (p->sq[t] && COLOR(p->sq[t]) == them) {
					if ((t >> 4) == last) {
						ADD(sq, t, QUEEN, MF_CAPTURE);
						ADD(sq, t, KNIGHT, MF_CAPTURE);
						if (!caps) {
							ADD(sq, t, ROOK, MF_CAPTURE);
							ADD(sq, t, BISHOP, MF_CAPTURE);
						}
					} else {
						ADD(sq, t, 0, MF_CAPTURE);
					}
				} else if (t == p->ep) {
					ADD(sq, t, 0, MF_CAPTURE | MF_EP);
				}
			}
		} else if (type == KNIGHT || type == KING) {
			const int *d = type == KNIGHT ? N_DIRS : K_DIRS;
			for (int i = 0; i < 8; i++) {
				t = sq + d[i];
				if (OFFBOARD(t))
					continue;
				int tp = p->sq[t];
				if (!tp) {
					if (!caps)
						ADD(sq, t, 0, 0);
				} else if (COLOR(tp) == them) {
					ADD(sq, t, 0, MF_CAPTURE);
				}
			}
			if (type == KING && !caps) {
				if (us == WHITE && sq == 0x04) {
					if ((p->castle & 1) && !p->sq[0x05] && !p->sq[0x06] && p->sq[0x07] == (WHITE | ROOK) &&
					    !attacked(p, 0x04, BLACK) && !attacked(p, 0x05, BLACK) && !attacked(p, 0x06, BLACK))
						ADD(0x04, 0x06, 0, MF_CASTLE);
					if ((p->castle & 2) && !p->sq[0x03] && !p->sq[0x02] && !p->sq[0x01] && p->sq[0x00] == (WHITE | ROOK) &&
					    !attacked(p, 0x04, BLACK) && !attacked(p, 0x03, BLACK) && !attacked(p, 0x02, BLACK))
						ADD(0x04, 0x02, 0, MF_CASTLE);
				} else if (us == BLACK && sq == 0x74) {
					if ((p->castle & 4) && !p->sq[0x75] && !p->sq[0x76] && p->sq[0x77] == (BLACK | ROOK) &&
					    !attacked(p, 0x74, WHITE) && !attacked(p, 0x75, WHITE) && !attacked(p, 0x76, WHITE))
						ADD(0x74, 0x76, 0, MF_CASTLE);
					if ((p->castle & 8) && !p->sq[0x73] && !p->sq[0x72] && !p->sq[0x71] && p->sq[0x70] == (BLACK | ROOK) &&
					    !attacked(p, 0x74, WHITE) && !attacked(p, 0x73, WHITE) && !attacked(p, 0x72, WHITE))
						ADD(0x74, 0x72, 0, MF_CASTLE);
				}
			}
		} else {
			const int *d = type == BISHOP ? B_DIRS : type == ROOK ? R_DIRS : K_DIRS;
			int nd = type == QUEEN ? 8 : 4;
			for (int i = 0; i < nd; i++) {
				for (t = sq + d[i]; !OFFBOARD(t); t += d[i]) {
					int tp = p->sq[t];
					if (!tp) {
						if (!caps)
							ADD(sq, t, 0, 0);
					} else {
						if (COLOR(tp) == them)
							ADD(sq, t, 0, MF_CAPTURE);
						break;
					}
				}
			}
		}
	}
	return n;
}

static void castle_rook(int from, int to, int *rf, int *rt)
{
	if (to == from + 2) {
		*rf = from + 3;
		*rt = from + 1;
	} else {
		*rf = from - 4;
		*rt = from - 1;
	}
}

void unmake_move(pos_t *p)
{
	undo_t *u = &p->hist[--p->nhist];
	move_t m = u->m;
	int us = p->side ^ 8;
	p->side = us;
	p->castle = u->castle;
	p->ep = u->ep;
	p->halfmove = u->halfmove;
	p->hash = u->hash;
	if (us == BLACK)
		p->fullmove--;
	if (!m)
		return;
	int from = M_FROM(m), to = M_TO(m);
	int pc = M_PROMO(m) ? (us | PAWN) : p->sq[to];
	p->sq[from] = (uint8_t)pc;
	p->sq[to] = 0;
	if (m & MF_EP)
		p->sq[to + (us == WHITE ? -16 : 16)] = u->captured;
	else
		p->sq[to] = u->captured;
	if (m & MF_CASTLE) {
		int rf, rt;
		castle_rook(from, to, &rf, &rt);
		p->sq[rf] = p->sq[rt];
		p->sq[rt] = 0;
	}
	if (TYPE(pc) == KING)
		p->king[us >> 3] = from;
}

int make_move(pos_t *p, move_t m)
{
	int from = M_FROM(m), to = M_TO(m), us = p->side, them = us ^ 8;
	int pc = p->sq[from], promo = M_PROMO(m);
	undo_t *u = &p->hist[p->nhist++];
	uint64_t h = p->hash;
	u->m = m;
	u->castle = (uint8_t)p->castle;
	u->ep = (int8_t)p->ep;
	u->halfmove = (uint16_t)p->halfmove;
	u->hash = h;
	int cap_sq = (m & MF_EP) ? to + (us == WHITE ? -16 : 16) : to;
	int captured = p->sq[cap_sq];
	u->captured = (uint8_t)captured;
	if (captured) {
		h ^= z_piece[captured][cap_sq];
		p->sq[cap_sq] = 0;
	}
	h ^= z_piece[pc][from];
	p->sq[from] = 0;
	int placed = promo ? (us | promo) : pc;
	h ^= z_piece[placed][to];
	p->sq[to] = (uint8_t)placed;
	if (m & MF_CASTLE) {
		int rf, rt;
		castle_rook(from, to, &rf, &rt);
		int rook = p->sq[rf];
		p->sq[rf] = 0;
		p->sq[rt] = (uint8_t)rook;
		h ^= z_piece[rook][rf] ^ z_piece[rook][rt];
	}
	if (TYPE(pc) == KING)
		p->king[us >> 3] = to;
	h ^= z_castle[p->castle];
	p->castle &= castle_mask[from] & castle_mask[to];
	h ^= z_castle[p->castle];
	if (p->ep >= 0)
		h ^= z_ep[p->ep & 7];
	p->ep = -1;
	if (m & MF_DOUBLE) {
		p->ep = (from + to) / 2;
		h ^= z_ep[p->ep & 7];
	}
	p->halfmove = (TYPE(pc) == PAWN || captured) ? 0 : p->halfmove + 1;
	if (us == BLACK)
		p->fullmove++;
	p->side = them;
	h ^= z_side;
	p->hash = h;
	if (attacked(p, p->king[us >> 3], them)) {
		unmake_move(p);
		return 0;
	}
	return 1;
}

static void make_null(pos_t *p)
{
	undo_t *u = &p->hist[p->nhist++];
	u->m = 0;
	u->captured = 0;
	u->castle = (uint8_t)p->castle;
	u->ep = (int8_t)p->ep;
	u->halfmove = (uint16_t)p->halfmove;
	u->hash = p->hash;
	if (p->ep >= 0)
		p->hash ^= z_ep[p->ep & 7];
	p->ep = -1;
	p->halfmove = 0;
	if (p->side == BLACK)
		p->fullmove++;
	p->side ^= 8;
	p->hash ^= z_side;
}

int legal_moves(pos_t *p, move_t *list)
{
	move_t all[256];
	int n = gen_moves(p, all, 0), k = 0;
	for (int i = 0; i < n; i++)
		if (make_move(p, all[i])) {
			unmake_move(p);
			list[k++] = all[i];
		}
	return k;
}

static int has_legal(pos_t *p)
{
	move_t all[256];
	int n = gen_moves(p, all, 0);
	for (int i = 0; i < n; i++)
		if (make_move(p, all[i])) {
			unmake_move(p);
			return 1;
		}
	return 0;
}

uint64_t perft(pos_t *p, int depth)
{
	move_t l[256];
	uint64_t c = 0;
	if (!depth)
		return 1;
	int n = gen_moves(p, l, 0);
	for (int i = 0; i < n; i++)
		if (make_move(p, l[i])) {
			c += depth == 1 ? 1 : perft(p, depth - 1);
			unmake_move(p);
		}
	return c;
}

/* repetitions of the current position since the last irreversible move */
static int repetitions(const pos_t *p, int needed)
{
	int count = 0;
	for (int i = p->nhist - 2; i >= 0 && i >= p->nhist - p->halfmove; i -= 2) {
		if (!p->hist[i].m || !p->hist[i + 1].m)
			break;
		if (p->hist[i].hash == p->hash && ++count >= needed)
			return 1;
	}
	return 0;
}

static int insufficient(const pos_t *p)
{
	int minors = 0, bishops[2] = { 0, 0 };
	for (int sq = 0; sq < 128; sq++) {
		if (OFFBOARD(sq)) {
			sq += 7;
			continue;
		}
		int t = TYPE(p->sq[sq]);
		if (t == PAWN || t == ROOK || t == QUEEN)
			return 0;
		if (t == KNIGHT || t == BISHOP) {
			minors++;
			if (t == BISHOP)
				bishops[((sq >> 4) + (sq & 7)) & 1]++;
		}
	}
	if (minors <= 1)
		return 1;
	/* only bishops, all on squares of one colour */
	int knights = minors - bishops[0] - bishops[1];
	return !knights && (!bishops[0] || !bishops[1]);
}

int game_state(pos_t *p)
{
	if (!has_legal(p))
		return in_check(p) ? GS_CHECKMATE : GS_STALEMATE;
	if (insufficient(p))
		return GS_DRAW_MATERIAL;
	if (p->halfmove >= 100)
		return GS_DRAW_FIFTY;
	if (repetitions(p, 2))
		return GS_DRAW_REPETITION;
	return GS_PLAYING;
}

void move_to_uci(move_t m, char *o)
{
	int f = M_FROM(m), t = M_TO(m);
	o[0] = (char)('a' + (f & 7));
	o[1] = (char)('1' + (f >> 4));
	o[2] = (char)('a' + (t & 7));
	o[3] = (char)('1' + (t >> 4));
	o[4] = M_PROMO(m) ? " pnbrqk"[M_PROMO(m)] : 0;
	o[5] = 0;
}

move_t parse_uci(pos_t *p, const char *s)
{
	move_t l[256];
	char u[6];
	int n = legal_moves(p, l);
	for (int i = 0; i < n; i++) {
		move_to_uci(l[i], u);
		if (!strncmp(u, s, strlen(u)) && (s[strlen(u)] == 0 || s[strlen(u)] == ' '))
			return l[i];
	}
	return 0;
}

void move_to_san(pos_t *p, move_t m, char *out)
{
	char *o = out;
	int from = M_FROM(m), to = M_TO(m), pc = p->sq[from], type = TYPE(pc);
	if (m & MF_CASTLE) {
		strcpy(o, to > from ? "O-O" : "O-O-O");
		o += strlen(o);
	} else {
		if (type == PAWN) {
			if (m & MF_CAPTURE) {
				*o++ = (char)('a' + (from & 7));
				*o++ = 'x';
			}
		} else {
			move_t l[256];
			int n = gen_moves(p, l, 0), amb = 0, same_file = 0, same_rank = 0;
			*o++ = "  NBRQK"[type];
			for (int i = 0; i < n; i++) {
				int f2 = M_FROM(l[i]);
				if (M_TO(l[i]) != to || f2 == from || p->sq[f2] != pc || !make_move(p, l[i]))
					continue;
				unmake_move(p);
				amb = 1;
				same_file |= (f2 & 7) == (from & 7);
				same_rank |= (f2 >> 4) == (from >> 4);
			}
			if (amb) {
				if (!same_file) {
					*o++ = (char)('a' + (from & 7));
				} else if (!same_rank) {
					*o++ = (char)('1' + (from >> 4));
				} else {
					*o++ = (char)('a' + (from & 7));
					*o++ = (char)('1' + (from >> 4));
				}
			}
			if (m & MF_CAPTURE)
				*o++ = 'x';
		}
		*o++ = (char)('a' + (to & 7));
		*o++ = (char)('1' + (to >> 4));
		if (M_PROMO(m)) {
			*o++ = '=';
			*o++ = "  NBRQK"[M_PROMO(m)];
		}
	}
	if (make_move(p, m)) {
		if (in_check(p))
			*o++ = has_legal(p) ? '+' : '#';
		unmake_move(p);
	}
	*o = 0;
}

/* ---------------------------------------------------------------- evaluation */
/* Tables are written as the board is seen from White: the first row is rank 8. */
static const int16_t PST[7][2][64] = {
	[PAWN] = { {
		  0,   0,   0,   0,   0,   0,   0,   0,
		 55,  60,  60,  65,  65,  60,  60,  55,
		 12,  15,  22,  32,  32,  22,  15,  12,
		  4,   6,  10,  24,  24,  10,   6,   4,
		  0,   0,   6,  20,  20,   6,   0,   0,
		  4,  -4,   0,   6,   6,  -2,  -4,   4,
		  4,   8,   8, -14, -14,   8,   8,   4,
		  0,   0,   0,   0,   0,   0,   0,   0 }, {
		  0,   0,   0,   0,   0,   0,   0,   0,
		 95,  90,  85,  80,  80,  85,  90,  95,
		 50,  48,  44,  40,  40,  44,  48,  50,
		 28,  26,  22,  18,  18,  22,  26,  28,
		 14,  12,  10,   8,   8,  10,  12,  14,
		  5,   5,   3,   2,   2,   3,   5,   5,
		  0,   0,   0,   0,   0,   0,   0,   0,
		  0,   0,   0,   0,   0,   0,   0,   0 } },
	[KNIGHT] = { {
		-55, -38, -28, -26, -26, -28, -38, -55,
		-36, -18,   0,   6,   6,   0, -18, -36,
		-26,   6,  16,  22,  22,  16,   6, -26,
		-24,   8,  20,  26,  26,  20,   8, -24,
		-26,   2,  16,  24,  24,  16,   2, -26,
		-28,   4,  14,  14,  14,  14,   4, -28,
		-38, -20,   0,   4,   4,   0, -20, -38,
		-50, -32, -28, -26, -26, -28, -32, -50 }, {
		-46, -32, -22, -18, -18, -22, -32, -46,
		-30, -14,  -4,   4,   4,  -4, -14, -30,
		-20,  -2,  10,  14,  14,  10,  -2, -20,
		-18,   4,  14,  20,  20,  14,   4, -18,
		-18,   4,  14,  20,  20,  14,   4, -18,
		-20,  -2,  10,  12,  12,  10,  -2, -20,
		-30, -14,  -4,   2,   2,  -4, -14, -30,
		-46, -32, -22, -18, -18, -22, -32, -46 } },
	[BISHOP] = { {
		-18, -10, -10, -10, -10, -10, -10, -18,
		-10,   0,   2,   0,   0,   2,   0, -10,
		-10,   2,   6,  10,  10,   6,   2, -10,
		-10,   6,   6,  12,  12,   6,   6, -10,
		-10,   2,  12,  12,  12,  12,   2, -10,
		 -8,  10,  10,  10,  10,  10,  10,  -8,
		 -8,  14,   2,   6,   6,   2,  14,  -8,
		-18,  -8, -12,  -8,  -8, -12,  -8, -18 }, {
		-14,  -8,  -6,  -4,  -4,  -6,  -8, -14,
		 -8,   0,   2,   4,   4,   2,   0,  -8,
		 -6,   2,   6,   8,   8,   6,   2,  -6,
		 -4,   4,   8,  10,  10,   8,   4,  -4,
		 -4,   4,   8,  10,  10,   8,   4,  -4,
		 -6,   2,   6,   8,   8,   6,   2,  -6,
		 -8,   0,   2,   4,   4,   2,   0,  -8,
		-14,  -8,  -6,  -4,  -4,  -6,  -8, -14 } },
	[ROOK] = { {
		  2,   4,   6,   8,   8,   6,   4,   2,
		 14,  18,  18,  18,  18,  18,  18,  14,
		 -4,   0,   0,   2,   2,   0,   0,  -4,
		 -6,   0,   0,   0,   0,   0,   0,  -6,
		 -6,   0,   0,   0,   0,   0,   0,  -6,
		 -6,   0,   0,   0,   0,   0,   0,  -6,
		 -8,  -2,   0,   0,   0,   0,  -2,  -8,
		 -2,   0,   4,  10,  10,   6,   0,  -2 }, {
		  6,   6,   6,   6,   6,   6,   6,   6,
		  8,   8,   8,   8,   8,   8,   8,   8,
		  2,   2,   2,   2,   2,   2,   2,   2,
		  0,   0,   0,   0,   0,   0,   0,   0,
		  0,   0,   0,   0,   0,   0,   0,   0,
		 -2,  -2,  -2,  -2,  -2,  -2,  -2,  -2,
		 -4,  -4,  -4,  -4,  -4,  -4,  -4,  -4,
		 -4,  -2,   0,   0,   0,   0,  -2,  -4 } },
	[QUEEN] = { {
		-18, -10,  -8,  -4,  -4,  -8, -10, -18,
		-10,  -4,   0,   0,   0,   0,  -4, -10,
		 -8,   0,   4,   4,   4,   4,   0,  -8,
		 -4,   0,   4,   6,   6,   4,   0,  -4,
		 -4,   0,   4,   6,   6,   4,   0,  -4,
		 -8,   4,   4,   4,   4,   4,   2,  -8,
		-10,   0,   4,   2,   2,   0,   0, -10,
		-18, -10,  -8,  -2,  -6,  -8, -10, -18 }, {
		-16,  -8,  -6,  -4,  -4,  -6,  -8, -16,
		 -8,   0,   4,   6,   6,   4,   0,  -8,
		 -6,   4,   8,  10,  10,   8,   4,  -6,
		 -4,   6,  10,  14,  14,  10,   6,  -4,
		 -4,   6,  10,  14,  14,  10,   6,  -4,
		 -6,   4,   8,  10,  10,   8,   4,  -6,
		 -8,   0,   4,   6,   6,   4,   0,  -8,
		-16,  -8,  -6,  -4,  -4,  -6,  -8, -16 } },
	[KING] = { {
		-32, -42, -42, -52, -52, -42, -42, -32,
		-32, -42, -42, -52, -52, -42, -42, -32,
		-32, -42, -42, -52, -52, -42, -42, -32,
		-30, -40, -40, -50, -50, -40, -40, -30,
		-22, -32, -32, -42, -42, -32, -32, -22,
		-12, -22, -22, -26, -26, -22, -22, -12,
		 14,  14,  -6, -12, -12,  -6,  14,  14,
		 18,  34,  10,  -6,   0,   8,  34,  18 }, {
		-50, -34, -26, -20, -20, -26, -34, -50,
		-30, -14,   0,   6,   6,   0, -14, -30,
		-24,   2,  20,  28,  28,  20,   2, -24,
		-24,   6,  28,  38,  38,  28,   6, -24,
		-24,   6,  28,  38,  38,  28,   6, -24,
		-24,   0,  18,  26,  26,  18,   0, -24,
		-30, -14,   0,   2,   2,   0, -14, -30,
		-50, -34, -28, -24, -24, -28, -34, -50 } },
};
static const int MAT_MG[7] = { 0, 88, 320, 335, 480, 960, 0 };
static const int MAT_EG[7] = { 0, 118, 300, 320, 540, 990, 0 };
static const int PHASE_W[7] = { 0, 0, 1, 1, 2, 4, 0 };
static const int PASSED_MG[8] = { 0, 2, 5, 10, 20, 35, 60, 0 };
static const int PASSED_EG[8] = { 0, 8, 14, 26, 44, 72, 110, 0 };
static const int VAL[7] = { 0, 100, 320, 330, 500, 950, 2000 };

static int mobility(const pos_t *p, int sq, int type, int us)
{
	const int *d = type == BISHOP ? B_DIRS : type == ROOK ? R_DIRS : K_DIRS;
	int nd = type == QUEEN ? 8 : 4, cnt = 0;
	for (int i = 0; i < nd; i++)
		for (int t = sq + d[i]; !OFFBOARD(t); t += d[i]) {
			int tp = p->sq[t];
			if (!tp) {
				cnt++;
				continue;
			}
			if (COLOR(tp) != us)
				cnt++;
			break;
		}
	return cnt;
}

static int evaluate(const pos_t *p)
{
	int mg[2] = { 0, 0 }, eg[2] = { 0, 0 }, phase = 0, bishops[2] = { 0, 0 };
	uint8_t pawns[2][8];
	memset(pawns, 0, sizeof(pawns));
	for (int sq = 0; sq < 128; sq++) {
		if (OFFBOARD(sq)) {
			sq += 7;
			continue;
		}
		if (TYPE(p->sq[sq]) == PAWN)
			pawns[COLOR(p->sq[sq]) >> 3][sq & 7] |= (uint8_t)(1 << (sq >> 4));
	}
	for (int sq = 0; sq < 128; sq++) {
		if (OFFBOARD(sq)) {
			sq += 7;
			continue;
		}
		int pc = p->sq[sq];
		if (!pc)
			continue;
		int c = COLOR(pc) >> 3, type = TYPE(pc), r = sq >> 4, f = sq & 7;
		int vis = c ? r * 8 + f : (7 - r) * 8 + f;
		mg[c] += MAT_MG[type] + PST[type][0][vis];
		eg[c] += MAT_EG[type] + PST[type][1][vis];
		phase += PHASE_W[type];
		switch (type) {
		case PAWN: {
			int rel = c ? 7 - r : r, passed = 1;
			for (int ff = f - 1; ff <= f + 1; ff++) {
				if (ff < 0 || ff > 7)
					continue;
				uint8_t enemy = pawns[c ^ 1][ff];
				if (c == 0 ? (enemy >> (r + 1)) : (enemy & ((1 << r) - 1)))
					passed = 0;
			}
			if (passed) {
				mg[c] += PASSED_MG[rel];
				eg[c] += PASSED_EG[rel];
			}
			if ((f == 0 || !pawns[c][f - 1]) && (f == 7 || !pawns[c][f + 1])) {
				mg[c] -= 10;
				eg[c] -= 14;
			}
			break;
		}
		case KNIGHT: {
			int cnt = 0;
			for (int i = 0; i < 8; i++) {
				int t = sq + N_DIRS[i];
				if (!OFFBOARD(t) && (!p->sq[t] || COLOR(p->sq[t]) != (c << 3)))
					cnt++;
			}
			mg[c] += (cnt - 4) * 4;
			eg[c] += (cnt - 4) * 4;
			break;
		}
		case BISHOP: {
			int cnt = mobility(p, sq, BISHOP, c << 3);
			bishops[c]++;
			mg[c] += (cnt - 6) * 5;
			eg[c] += (cnt - 6) * 5;
			break;
		}
		case ROOK: {
			int cnt = mobility(p, sq, ROOK, c << 3);
			mg[c] += (cnt - 7) * 2;
			eg[c] += (cnt - 7) * 4;
			if (!pawns[c][f]) {
				int open = !pawns[c ^ 1][f];
				mg[c] += open ? 22 : 10;
				eg[c] += open ? 10 : 5;
			}
			break;
		}
		case QUEEN: {
			int cnt = mobility(p, sq, QUEEN, c << 3);
			mg[c] += (cnt - 14);
			eg[c] += (cnt - 14) * 2;
			break;
		}
		case KING: {
			int home = c ? 7 : 0, dir = c ? -1 : 1;
			if (r == home && (f <= 2 || f >= 5)) {
				for (int ff = f - 1; ff <= f + 1; ff++) {
					if (ff < 0 || ff > 7)
						continue;
					uint8_t own = pawns[c][ff];
					if (own & (1 << (home + dir)))
						mg[c] += 12;
					else if (own & (1 << (home + 2 * dir)))
						mg[c] += 6;
					else
						mg[c] -= 14;
				}
			}
			break;
		}
		}
	}
	for (int c = 0; c < 2; c++) {
		for (int f = 0; f < 8; f++) {
			int n = __builtin_popcount(pawns[c][f]);
			if (n > 1) {
				mg[c] -= 10 * (n - 1);
				eg[c] -= 20 * (n - 1);
			}
		}
		if (bishops[c] >= 2) {
			mg[c] += 28;
			eg[c] += 48;
		}
	}
	if (phase > 24)
		phase = 24;
	int s_mg = mg[0] - mg[1], s_eg = eg[0] - eg[1];
	int score = (s_mg * phase + s_eg * (24 - phase)) / 24;
	score += p->side == WHITE ? 10 : -10;
	return p->side == WHITE ? score : -score;
}

/* ---------------------------------------------------------------- search */
#define INF 32000
static struct {
	pos_t *p;
	volatile int *stop;
	int stopped;
	uint64_t end_us, nodes;
	move_t killers[MAX_PLY][2];
	int history[2][128][128];
} S;

static uint64_t now_us(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000u + (uint64_t)(t.tv_nsec / 1000);
}

static void check_time(void)
{
	if ((S.stop && *S.stop) || (S.end_us && now_us() >= S.end_us) || (eng_max_nodes && S.nodes >= eng_max_nodes))
		S.stopped = 1;
}

static int to_tt(int s, int ply)
{
	return s >= MATE - MAX_PLY ? s + ply : s <= -MATE + MAX_PLY ? s - ply : s;
}

static int from_tt(int s, int ply)
{
	return s >= MATE - MAX_PLY ? s - ply : s <= -MATE + MAX_PLY ? s + ply : s;
}

static int has_pieces(const pos_t *p, int side)
{
	for (int sq = 0; sq < 128; sq++) {
		if (OFFBOARD(sq)) {
			sq += 7;
			continue;
		}
		int pc = p->sq[sq];
		if (pc && COLOR(pc) == side && TYPE(pc) != PAWN && TYPE(pc) != KING)
			return 1;
	}
	return 0;
}

static void score_moves(const pos_t *p, const move_t *l, int *sc, int n, move_t ttm, int ply)
{
	int side = p->side >> 3;
	for (int i = 0; i < n; i++) {
		move_t m = l[i];
		if (m == ttm) {
			sc[i] = 2000000;
		} else if (m & MF_CAPTURE) {
			int victim = (m & MF_EP) ? PAWN : TYPE(p->sq[M_TO(m)]);
			sc[i] = 1000000 + VAL[victim] * 10 - TYPE(p->sq[M_FROM(m)]) + (M_PROMO(m) == QUEEN ? 5000 : 0);
		} else if (M_PROMO(m) == QUEEN) {
			sc[i] = 950000;
		} else if (ply < MAX_PLY && m == S.killers[ply][0]) {
			sc[i] = 900000;
		} else if (ply < MAX_PLY && m == S.killers[ply][1]) {
			sc[i] = 890000;
		} else {
			sc[i] = S.history[side][M_FROM(m)][M_TO(m)];
		}
	}
}

static void pick(move_t *l, int *sc, int n, int i)
{
	int best = i;
	for (int j = i + 1; j < n; j++)
		if (sc[j] > sc[best])
			best = j;
	if (best != i) {
		move_t m = l[i];
		int s = sc[i];
		l[i] = l[best];
		sc[i] = sc[best];
		l[best] = m;
		sc[best] = s;
	}
}

static int qsearch(int alpha, int beta, int ply)
{
	pos_t *p = S.p;
	if ((++S.nodes & 1023) == 0)
		check_time();
	if (S.stopped)
		return 0;
	int stand = evaluate(p);
	if (ply >= MAX_PLY - 2 || stand >= beta)
		return stand;
	if (stand > alpha)
		alpha = stand;
	move_t l[256];
	int sc[256];
	int n = gen_moves(p, l, 1), best = stand;
	score_moves(p, l, sc, n, 0, MAX_PLY);
	for (int i = 0; i < n; i++) {
		pick(l, sc, n, i);
		move_t m = l[i];
		if (!M_PROMO(m)) {
			int victim = (m & MF_EP) ? PAWN : TYPE(p->sq[M_TO(m)]);
			if (stand + VAL[victim] + 200 <= alpha)
				continue;
		}
		if (!make_move(p, m))
			continue;
		int s = -qsearch(-beta, -alpha, ply + 1);
		unmake_move(p);
		if (S.stopped)
			return 0;
		if (s > best) {
			best = s;
			if (s > alpha) {
				alpha = s;
				if (s >= beta)
					break;
			}
		}
	}
	return best;
}

static int search(int alpha, int beta, int depth, int ply, int can_null)
{
	pos_t *p = S.p;
	int pv = beta - alpha > 1;
	if ((++S.nodes & 1023) == 0)
		check_time();
	if (S.stopped)
		return 0;
	if (ply) {
		if (p->halfmove >= 100 || repetitions(p, 1) || insufficient(p))
			return 0;
		if (alpha < -MATE + ply)
			alpha = -MATE + ply;
		if (beta > MATE - ply - 1)
			beta = MATE - ply - 1;
		if (alpha >= beta)
			return alpha;
	}
	if (ply >= MAX_PLY - 2)
		return evaluate(p);
	int check = in_check(p);
	if (check)
		depth++;
	if (depth <= 0)
		return qsearch(alpha, beta, ply);

	tt_entry *e = &tt[(uint32_t)p->hash & tt_mask];
	uint32_t key = (uint32_t)(p->hash >> 32);
	move_t ttm = 0;
	if (e->flag && e->key == key) {
		ttm = e->move;
		if (!pv && ply && e->depth >= depth) {
			int s = from_tt(e->score, ply);
			if (e->flag == TT_EXACT || (e->flag == TT_LOWER && s >= beta) || (e->flag == TT_UPPER && s <= alpha))
				return s;
		}
	}
	int eval = check ? -INF : evaluate(p);
	if (!pv && !check && beta < MATE - MAX_PLY && beta > -MATE + MAX_PLY) {
		if (depth <= 3 && eval - 110 * depth >= beta)
			return eval;
		if (can_null && depth >= 3 && eval >= beta && has_pieces(p, p->side)) {
			int r = depth > 6 ? 3 : 2;
			make_null(p);
			int s = -search(-beta, -beta + 1, depth - 1 - r, ply + 1, 0);
			unmake_move(p);
			if (S.stopped)
				return 0;
			if (s >= beta)
				return s >= MATE - MAX_PLY ? beta : s;
		}
	}
	int futile = !pv && !check && depth <= 2 && eval + 160 * depth <= alpha && alpha > -MATE + MAX_PLY;
	move_t l[256];
	int sc[256];
	int n = gen_moves(p, l, 0);
	score_moves(p, l, sc, n, ttm, ply);
	int best = -INF, legal = 0, flag = TT_UPPER;
	move_t best_move = 0;
	for (int i = 0; i < n; i++) {
		pick(l, sc, n, i);
		move_t m = l[i];
		int quiet = !(m & MF_CAPTURE) && !M_PROMO(m);
		if (!make_move(p, m))
			continue;
		legal++;
		int gives_check = in_check(p);
		if (futile && quiet && legal > 1 && !gives_check) {
			unmake_move(p);
			continue;
		}
		int s;
		if (legal == 1) {
			s = -search(-beta, -alpha, depth - 1, ply + 1, 1);
		} else {
			int r = 0;
			if (depth >= 3 && quiet && !check && !gives_check && legal > 3) {
				r = 1 + (legal > 10) + (depth > 6 && legal > 6);
				if (r > depth - 2)
					r = depth - 2;
			}
			s = -search(-alpha - 1, -alpha, depth - 1 - r, ply + 1, 1);
			if (s > alpha && r)
				s = -search(-alpha - 1, -alpha, depth - 1, ply + 1, 1);
			if (s > alpha && s < beta)
				s = -search(-beta, -alpha, depth - 1, ply + 1, 1);
		}
		unmake_move(p);
		if (S.stopped)
			return 0;
		if (s > best) {
			best = s;
			best_move = m;
			if (s > alpha) {
				alpha = s;
				flag = TT_EXACT;
				if (s >= beta) {
					flag = TT_LOWER;
					if (quiet) {
						if (S.killers[ply][0] != m) {
							S.killers[ply][1] = S.killers[ply][0];
							S.killers[ply][0] = m;
						}
						int *h = &S.history[p->side >> 3][M_FROM(m)][M_TO(m)];
						*h += depth * depth;
						if (*h > 800000)
							for (int a = 0; a < 2; a++)
								for (int b = 0; b < 128; b++)
									for (int c = 0; c < 128; c++)
										S.history[a][b][c] /= 2;
					}
					break;
				}
			}
		}
	}
	if (!legal)
		return check ? -MATE + ply : 0;
	if (e->key != key || depth >= e->depth || flag == TT_EXACT) {
		e->key = key;
		e->move = best_move;
		e->score = (int16_t)to_tt(best, ply);
		e->depth = (int8_t)depth;
		e->flag = (uint8_t)flag;
	}
	return best;
}

static const struct {
	int depth, ms, noise, blunder;
} LEVELS[7] = {
	{ 1, 0, 0, 0 },
	{ 1, 0, 240, 22 },     /* 1: a beginner: random slips, sees one move ahead */
	{ 2, 0, 120, 8 },
	{ 3, 0, 50, 0 },
	{ 64, 600, 0, 0 },
	{ 64, 1800, 0, 0 },
	{ 64, 5000, 0, 0 },   /* 6: as strong as it gets on this CPU */
};

move_t think(pos_t *p, int level, int ms, volatile int *stop, int *score, int *depth, uint32_t *seed)
{
	move_t root[256];
	int n = legal_moves(p, root), sc[256];
	if (level < 1)
		level = 1;
	if (level > 6)
		level = 6;
	if (score)
		*score = 0;
	if (depth)
		*depth = 0;
	if (!n)
		return 0;
	memset(S.killers, 0, sizeof(S.killers));
	for (int a = 0; a < 2; a++)
		for (int b = 0; b < 128; b++)
			for (int c = 0; c < 128; c++)
				S.history[a][b][c] /= 8;
	S.p = p;
	S.stop = stop;
	S.stopped = 0;
	S.nodes = 0;
	if (!ms)
		ms = LEVELS[level].ms;
	uint64_t t0 = now_us();
	S.end_us = ms ? t0 + (uint64_t)ms * 1000u : 0;
	int maxd = ms ? LEVELS[level].depth : LEVELS[level].depth;

	if (LEVELS[level].noise && !(ms && ms != LEVELS[level].ms)) {
		/* weak levels: every root move with a full window, plus noise; sometimes a plain slip */
		if (LEVELS[level].blunder && (int)(rnd32(seed) % 100) < LEVELS[level].blunder)
			return root[rnd32(seed) % (uint32_t)n];
		int best = -INF * 2;
		move_t bm = root[0];
		S.end_us = 0;
		for (int i = 0; i < n; i++) {
			make_move(p, root[i]);
			int s = -search(-INF, INF, maxd - 1, 1, 1);
			unmake_move(p);
			if (S.stopped)
				break;
			int noisy = s + (int)(rnd32(seed) % (uint32_t)(2 * LEVELS[level].noise + 1)) - LEVELS[level].noise;
			if (s >= MATE - MAX_PLY)
				noisy = s; /* even a beginner takes a mate in one */
			if (noisy > best) {
				best = noisy;
				bm = root[i];
				if (score)
					*score = s;
			}
		}
		if (depth)
			*depth = maxd;
		eng_nodes = S.nodes;
		return bm;
	}

	move_t best = root[0];
	int best_score = 0;
	score_moves(p, root, sc, n, 0, 0);
	for (int i = 0; i < n; i++)
		pick(root, sc, n, i);
	for (int d = 1; d <= maxd; d++) {
		int alpha = -INF, beta = INF;
		move_t iter_best = 0;
		for (int i = 0; i < n; i++) {
			make_move(p, root[i]);
			int s;
			if (i == 0) {
				s = -search(-beta, -alpha, d - 1, 1, 1);
			} else {
				s = -search(-alpha - 1, -alpha, d - 1, 1, 1);
				if (s > alpha && !S.stopped)
					s = -search(-beta, -alpha, d - 1, 1, 1);
			}
			unmake_move(p);
			if (S.stopped && d > 1)
				break;
			if (s > alpha) {
				alpha = s;
				iter_best = root[i];
				/* keep the best move first for the next iteration */
				for (int j = i; j > 0; j--) {
					move_t t = root[j];
					root[j] = root[j - 1];
					root[j - 1] = t;
				}
			}
		}
		if (iter_best && (!S.stopped || d == 1 || root[0] == iter_best)) {
			best = iter_best;
			best_score = alpha;
			if (depth)
				*depth = d;
		}
		if (S.stopped)
			break;
		if (best_score >= MATE - MAX_PLY || best_score <= -MATE + MAX_PLY)
			break;
		if (n == 1 && d >= 4)
			break;
		if (S.end_us && now_us() - t0 > (S.end_us - t0) / 2)
			break; /* the next iteration would not finish */
	}
	if (score)
		*score = best_score;
	eng_nodes = S.nodes;
	return best;
}

/* ---------------------------------------------------------------- opening book */
static const char *const BOOK[] = {
	"e2e4 e7e5 g1f3 b8c6 f1b5 a7a6 b5a4 g8f6 e1g1 f8e7 f1e1 b7b5 a4b3 d7d6",
	"e2e4 e7e5 g1f3 b8c6 f1b5 g8f6 e1g1 f6e4 d2d4 e4d6",
	"e2e4 e7e5 g1f3 b8c6 f1c4 f8c5 c2c3 g8f6 d2d3 d7d6",
	"e2e4 e7e5 g1f3 b8c6 f1c4 g8f6 d2d3 f8e7 e1g1 e8g8",
	"e2e4 e7e5 g1f3 b8c6 d2d4 e5d4 f3d4 g8f6 d4c6 b7c6",
	"e2e4 e7e5 g1f3 g8f6 f3e5 d7d6 e5f3 f6e4 d2d4 d6d5",
	"e2e4 e7e5 b1c3 g8f6 g1f3 b8c6 d2d4 e5d4 f3d4",
	"e2e4 c7c5 g1f3 d7d6 d2d4 c5d4 f3d4 g8f6 b1c3 a7a6 c1e3 e7e5",
	"e2e4 c7c5 g1f3 b8c6 d2d4 c5d4 f3d4 g8f6 b1c3 e7e5 d4b5 d7d6",
	"e2e4 c7c5 g1f3 e7e6 d2d4 c5d4 f3d4 b8c6 b1c3 d8c7",
	"e2e4 c7c5 b1c3 b8c6 g2g3 g7g6 f1g2 f8g7 d2d3 d7d6",
	"e2e4 c7c5 c2c3 g8f6 e4e5 f6d5 d2d4 c5d4 g1f3",
	"e2e4 e7e6 d2d4 d7d5 b1c3 g8f6 c1g5 f8e7 e4e5 f6d7",
	"e2e4 e7e6 d2d4 d7d5 e4e5 c7c5 c2c3 b8c6 g1f3 d8b6",
	"e2e4 c7c6 d2d4 d7d5 b1c3 d5e4 c3e4 c8f5 e4g3 f5g6",
	"e2e4 c7c6 d2d4 d7d5 e4e5 c8f5 g1f3 e7e6 f1e2",
	"e2e4 d7d5 e4d5 d8d5 b1c3 d5a5 d2d4 g8f6 g1f3 c8f5",
	"e2e4 g7g6 d2d4 f8g7 b1c3 d7d6 g1f3 g8f6",
	"d2d4 d7d5 c2c4 e7e6 b1c3 g8f6 c1g5 f8e7 e2e3 e8g8 g1f3",
	"d2d4 d7d5 c2c4 c7c6 g1f3 g8f6 b1c3 d5c4 a2a4 c8f5",
	"d2d4 d7d5 c2c4 d5c4 g1f3 g8f6 e2e3 e7e6 f1c4 c7c5",
	"d2d4 g8f6 c2c4 e7e6 b1c3 f8b4 e2e3 e8g8 f1d3 d7d5",
	"d2d4 g8f6 c2c4 g7g6 b1c3 f8g7 e2e4 d7d6 g1f3 e8g8 f1e2 e7e5",
	"d2d4 g8f6 c2c4 e7e6 g1f3 b7b6 g2g3 c8b7 f1g2 f8e7",
	"d2d4 g8f6 c2c4 c7c5 d4d5 e7e6 b1c3 e6d5 c4d5 d7d6",
	"d2d4 g8f6 g1f3 g7g6 c1f4 f8g7 e2e3 d7d6 h2h3",
	"d2d4 d7d5 g1f3 g8f6 c1f4 e7e6 e2e3 c7c5 c2c3 b8c6",
	"d2d4 f7f5 g2g3 g8f6 f1g2 e7e6 g1f3 f8e7",
	"c2c4 e7e5 b1c3 g8f6 g1f3 b8c6 g2g3 d7d5 c4d5 f6d5",
	"c2c4 g8f6 b1c3 e7e6 g1f3 d7d5 d2d4 f8e7",
	"c2c4 c7c5 g1f3 g8f6 b1c3 b8c6 g2g3 g7g6 f1g2 f8g7",
	"g1f3 d7d5 g2g3 g8f6 f1g2 e7e6 e1g1 f8e7 d2d3 e8g8",
	"g1f3 g8f6 c2c4 g7g6 b1c3 f8g7 e2e4 d7d6 d2d4 e8g8",
};

move_t book_move(pos_t *p, uint32_t *seed)
{
	char played[MAX_HIST * 6], u[6], cand[40][6];
	int nc = 0, len = 0;
	if (p->nhist > 20)
		return 0;
	/* the game must have started from the initial position: the hashes are its own */
	pos_t start;
	pos_start(&start);
	if (p->nhist ? p->hist[0].hash != start.hash : p->hash != start.hash)
		return 0;
	played[0] = 0;
	for (int i = 0; i < p->nhist; i++) {
		move_to_uci(p->hist[i].m, u);
		len += sprintf(played + len, "%s%s", i ? " " : "", u);
	}
	for (size_t b = 0; b < sizeof(BOOK) / sizeof(BOOK[0]) && nc < 40; b++) {
		const char *line = BOOK[b];
		if (len && (strncmp(line, played, (size_t)len) || line[len] != ' '))
			continue;
		const char *next = line + len + (len ? 1 : 0);
		if (!*next)
			continue;
		int k = 0;
		while (next[k] && next[k] != ' ' && k < 5) {
			cand[nc][k] = next[k];
			k++;
		}
		cand[nc][k] = 0;
		nc++;
	}
	while (nc) {
		int i = (int)(rnd32(seed) % (uint32_t)nc);
		move_t m = parse_uci(p, cand[i]);
		if (m)
			return m;
		memmove(cand[i], cand[i + 1], (size_t)(nc - i - 1) * sizeof(cand[0]));
		nc--;
	}
	return 0;
}
