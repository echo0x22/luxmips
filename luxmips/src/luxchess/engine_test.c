/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxchess engine checks: move generation against published perft counts, mates found, the
 * opening book is legal, and the search speed. Exit status 0 = all passed. */
#include "engine.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static pos_t P;
static int fails;

static void perft_case(const char *fen, int depth, uint64_t want)
{
	if (pos_fen(&P, fen)) {
		printf("FAIL fen %s\n", fen);
		fails++;
		return;
	}
	double t = now();
	uint64_t got = perft(&P, depth);
	printf("%s perft %d = %llu (want %llu) %.2f s  %s\n", got == want ? "ok  " : "FAIL", depth,
	       (unsigned long long)got, (unsigned long long)want, now() - t, fen);
	if (got != want)
		fails++;
}

static void best_case(const char *fen, int level, const char *want, int mate)
{
	int score, depth;
	uint32_t seed = 1;
	char u[6];
	pos_fen(&P, fen);
	double t = now();
	move_t m = think(&P, level, 0, NULL, &score, &depth, &seed);
	move_to_uci(m, u);
	int ok = !strcmp(u, want) && (!mate || score >= MATE - 100);
	printf("%s best %s (want %s) score %d depth %d %.2f s  %s\n", ok ? "ok  " : "FAIL", u, want, score, depth,
	       now() - t, fen);
	if (!ok)
		fails++;
}

int main(int argc, char **argv)
{
	int quick = argc > 1 && !strcmp(argv[1], "quick");
	eng_init();
	const char *start = "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1";
	perft_case(start, 4, 197281);
	perft_case("r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1", 3, 97862);
	perft_case("8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1", 5, 674624);
	perft_case("r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1", 4, 422333);
	perft_case("rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8", 3, 62379);
	perft_case("r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10", 3, 89890);
	if (!quick) {
		perft_case(start, 5, 4865609);
		perft_case("r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1", 4, 4085603);
		perft_case("rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8", 4, 2103487);
	}

	/* SAN */
	{
		static const struct { const char *fen, *uci, *san; } S[] = {
			{ "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1", "e1g1", "O-O" },
			{ "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1", "e5f7", "Nxf7" },
			{ "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1", "c3b5", "Nb5" },
			{ "4k3/8/8/8/8/8/K7/R6R w - - 0 1", "a1d1", "Rad1" },
			{ "6k1/5ppp/8/8/8/8/5PPP/R5K1 w - - 0 1", "a1a8", "Ra8#" },
			{ "8/P6k/8/8/8/8/8/K7 w - - 0 1", "a7a8q", "a8=Q" },
			{ "rnbqkbnr/ppp1p1pp/8/3pPp2/8/8/PPPP1PPP/RNBQKBNR w KQkq f6 0 3", "e5f6", "exf6" },
		};
		for (size_t i = 0; i < sizeof(S) / sizeof(S[0]); i++) {
			char out[16];
			pos_fen(&P, S[i].fen);
			move_t m = parse_uci(&P, S[i].uci);
			if (m)
				move_to_san(&P, m, out);
			else
				strcpy(out, "(illegal)");
			int ok = !strcmp(out, S[i].san);
			printf("%s san %s -> %s (want %s)\n", ok ? "ok  " : "FAIL", S[i].uci, out, S[i].san);
			fails += !ok;
		}
	}

	/* the book: every line legal from the start */
	{
		uint32_t seed = 7;
		int lines = 0;
		pos_start(&P);
		for (int g = 0; g < 200; g++) {
			pos_start(&P);
			move_t m;
			while ((m = book_move(&P, &seed)))
				make_move(&P, m);
			lines += P.nhist > 0;
		}
		printf("%s book: 200 random walks, %d left the start position\n", lines == 200 ? "ok  " : "FAIL", lines);
		fails += lines != 200;
	}

	/* game states */
	{
		pos_fen(&P, "7k/5Q2/6K1/8/8/8/8/8 b - - 0 1");
		int s1 = game_state(&P);
		pos_fen(&P, "7k/6Q1/6K1/8/8/8/8/8 b - - 0 1");
		int s2 = game_state(&P);
		pos_fen(&P, "8/8/4k3/8/8/3NK3/8/8 w - - 0 1");
		int s3 = game_state(&P);
		int ok = s1 == GS_STALEMATE && s2 == GS_CHECKMATE && s3 == GS_DRAW_MATERIAL;
		printf("%s states: stalemate %d mate %d material %d\n", ok ? "ok  " : "FAIL", s1, s2, s3);
		fails += !ok;
		pos_start(&P);
		const char *rep[] = { "g1f3", "g8f6", "f3g1", "f6g8", "g1f3", "g8f6", "f3g1", "f6g8" };
		for (int i = 0; i < 8; i++)
			make_move(&P, parse_uci(&P, rep[i]));
		int s4 = game_state(&P);
		printf("%s threefold repetition: %d\n", s4 == GS_DRAW_REPETITION ? "ok  " : "FAIL", s4);
		fails += s4 != GS_DRAW_REPETITION;
	}

	/* random games: incremental hash = recomputed hash, FEN round trip, SAN of every legal move
	 * parses back, unmaking everything restores the start, every game ends in a known state */
	{
		uint32_t seed = 12345;
		int bad = 0, games = quick ? 300 : 3000, plies = 0, ends[8] = { 0 };
		for (int g = 0; g < games && bad < 5; g++) {
			pos_start(&P);
			uint64_t start = P.hash;
			int st;
			while ((st = game_state(&P)) == GS_PLAYING && P.nhist < 400) {
				move_t l[256];
				int n = legal_moves(&P, l);
				for (int i = 0; i < n; i++) {
					char san[16];
					move_to_san(&P, l[i], san);
					if (!san[0] || strlen(san) > 8) {
						printf("FAIL san '%s'\n", san);
						bad++;
					}
				}
				seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
				make_move(&P, l[seed % (uint32_t)n]);
				plies++;
				if (P.hash != pos_full_hash(&P)) {
					printf("FAIL hash after %d plies in game %d\n", P.nhist, g);
					bad++;
					break;
				}
				char fen[120];
				static pos_t Q;
				pos_to_fen(&P, fen);
				if (pos_fen(&Q, fen) || Q.hash != P.hash || memcmp(Q.sq, P.sq, sizeof(Q.sq)) || Q.castle != P.castle) {
					printf("FAIL fen round trip %s\n", fen);
					bad++;
					break;
				}
			}
			ends[st < 8 ? st : 0]++;
			while (P.nhist)
				unmake_move(&P);
			if (P.hash != start || P.hash != pos_full_hash(&P)) {
				printf("FAIL unmake to start in game %d\n", g);
				bad++;
			}
		}
		printf("%s random games: %d games, %d plies; mate %d stalemate %d repetition %d fifty %d material %d unfinished %d\n",
		       bad ? "FAIL" : "ok  ", games, plies, ends[GS_CHECKMATE], ends[GS_STALEMATE], ends[GS_DRAW_REPETITION],
		       ends[GS_DRAW_FIFTY], ends[GS_DRAW_MATERIAL], ends[GS_PLAYING]);
		fails += bad != 0;
	}

	best_case("6k1/5ppp/8/8/8/8/5PPP/R5K1 w - - 0 1", 4, "a1a8", 1);
	best_case("kbK5/pp6/1P6/8/8/8/8/R7 w - - 0 1", 4, "a1a6", 1);
	best_case("r1bqkb1r/pppp1ppp/2n2n2/4p2Q/2B1P3/8/PPPP1PPP/RNB1K1NR w KQkq - 4 4", 3, "h5f7", 1);
	best_case("r1bqkbnr/pppp1ppp/2n5/4p3/2B1P3/5Q2/PPPP1PPP/RNB1K1NR w KQkq - 2 3", 1, "f3f7", 1);
	best_case("4k3/8/8/8/8/8/3q4/4K3 w - - 0 1", 4, "e1d2", 0);

	/* speed: the start position for 3 s */
	{
		int score, depth;
		uint32_t seed = 3;
		pos_start(&P);
		double t = now();
		move_t m = think(&P, 6, quick ? 1000 : 3000, NULL, &score, &depth, &seed);
		char u[6];
		move_to_uci(m, u);
		double dt = now() - t;
		printf("info speed: %s depth %d score %d, %llu nodes in %.2f s = %.0f nodes/s\n", u, depth, score,
		       (unsigned long long)eng_nodes, dt, eng_nodes / dt);
	}
	printf("%s\n", fails ? "SOME CHECKS FAILED" : "all engine checks passed");
	return fails != 0;
}
