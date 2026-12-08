/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxchess: chess on the LuxMIPS projector — what the modules share.
 *
 *   luxchess.c  main loop, what to draw when (whole screen, a rectangle, one card)
 *   game.c      the game: moves, new game, take back, saving, the keys' actions
 *   board.c     the board: squares, frame, picked piece, promotion, result card, the half turn
 *   panel.c     the right side: players' cards, moves, game menu, new-game card
 *   jobs.c      questions to the engines (engine.c in a thread, Stockfish over UCI via sf.c)
 *   input.c     remote, gamepads, keyboards, touchpad -> actions
 *   display.c   fb0 and tty1 (or PPM screenshots on the laptop)
 *   gfx.c       drawing primitives and text (glyph packs, fitting); strings.c the texts in the
 *               system language (lang/<code>.lang via ../luxi18n.h)
 *
 * State is three structs: G (the game), V (what the screen shows and what must be drawn again)
 * and NG (the new-game card's choices). */
#ifndef LUXCHESS_UI_H
#define LUXCHESS_UI_H
#include <signal.h>
#include <stdint.h>
#include <time.h>
#include "engine.h"
#include "gfx.h"
#include "levels.h"

/* layout: the board on the left, the panel on the right */
#define SQS 80
#define BX 80
#define BY 40
#define BW (8 * SQS)
#define PX 776
#define PW 440
#define PANEL_X (PX - 40)

/* board colours that mean something */
#define C_CURSOR RGB(0, 214, 255)  /* the frame: cyan, on no board colour */
#define C_PICK RGB(255, 132, 0)    /* the picked-up piece's square: orange */
#define C_HINT RGB(196, 112, 255)
#define C_LAST RGB(200, 210, 60)   /* last move: a quiet yellow-green */
#define C_DOT RGB(10, 24, 44)

struct theme {
	uint32_t light, dark;             /* the name is S(S_THEME_0 + index) */
};
#define NTHEMES 3
extern const struct theme THEMES[NTHEMES];

/* ---------------------------------------------------------------- texts (strings.c) */
enum {
	S_TITLE, S_VS_AI, S_PVP, S_YOU, S_COMPUTER, S_WHITE, S_BLACK, S_YOUR_MOVE, S_TO_MOVE, S_THINKING,
	S_HINTING, S_CHECK, S_MATE, S_STALEMATE, S_DRAW, S_WINS_WHITE, S_WINS_BLACK, S_YOU_WIN, S_AI_WINS,
	S_REPETITION, S_FIFTY, S_MATERIAL, S_WINNER, S_KEY_MOVE, S_KEY_CANCEL, S_KEY_MENU, S_KEY_CHANGE,
	S_KEY_CHOOSE, S_KEY_CLOSE, S_KEY_START, S_MENU, S_RESUME, S_NEW, S_UNDO, S_HINT, S_LEVEL, S_ROTATE,
	S_AUTO, S_OFF, S_FLIP, S_THEME, S_EXIT, S_NEWGAME, S_OPP, S_OPP_AI, S_OPP_FRIEND, S_MY_COLOR, S_RANDOM,
	S_START_GAME, S_ROTATE_NOTE, S_TO_BOARD, S_LOST,
	S_LEVEL_1, S_LEVEL_2, S_LEVEL_3, S_LEVEL_4, S_LEVEL_5, S_LEVEL_6, S_LEVEL_7, S_LEVEL_8,
	S_THEME_0, S_THEME_1, S_THEME_2, S_N
};
extern const char *STR[S_N];
extern int rtl;                       /* the language is written right to left (texts in visual order) */
#define S(i) (STR[i])
void strings_init(void);
/* "a · b" in reading order: b · a when right to left */
void join(char *out, int cap, const char *a, const char *b);

/* ---------------------------------------------------------------- state */
enum { P_MOVE = 1, P_HINT = 2 };     /* what an engine job is for */
enum { A_NONE, A_UP, A_DOWN, A_LEFT, A_RIGHT, A_OK, A_BACK, A_MENU, A_UNDO, A_HINT };
enum { MR_RESUME, MR_NEW, MR_UNDO, MR_HINT, MR_LEVEL, MR_ROTATE, MR_FLIP, MR_THEME, MR_EXIT, MR_N };
enum { ND_OPP, ND_LEVEL, ND_SIDE, ND_ROTATE, ND_START };

struct game {
	pos_t pos;
	char sans[MAX_HIST][12];          /* the moves in SAN, for the panel */
	int vs_ai, player, level, rotate; /* against the computer (player = our colour), 1-8, turn the board for two */
	int result, check_sq;             /* game_state(); the king in check or -1 */
	move_t last_move;
};

struct view {
	int flipped, theme;
	int cursor, selected, ntargets;   /* the frame, the picked-up piece (-1), its legal moves */
	move_t targets[64], hint_move;
	int over_open, menu_open, menu_row, nd_open, nd_row;
	int menu_rows[MR_N], n_menu_rows, nd_rows[5], n_nd_rows;
	struct { int open, to, row; } promo;
	struct {
		int on, n, hide[2], sprite[2], sx[2], sy[2], ex[2], ey[2], x[2], y[2];
		uint64_t t0;
	} mv;                             /* a move sliding: the piece, and the rook when castling */
	struct { int on, pending; uint64_t t0; } spin; /* the board turning half a circle */
	int dirty_board, dirty_panel, dirty_all, dirty_nd, dirty_menu, dirty_card;
	uint8_t dirty_sq[128];
};

struct choice {
	int ai, side, level, rotate;      /* side: 0 white, 1 black, 2 random */
};

extern struct game G;
extern struct view V;
extern struct choice NG;
extern char data_dir[256];
extern volatile sig_atomic_t quit, resumed;

static inline uint64_t now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)(t.tv_nsec / 1000000);
}

static inline int pidx(int pc) /* index into piece80/piece30 */
{
	return (COLOR(pc) ? 6 : 0) + TYPE(pc) - 1;
}

/* board.c */
void mark(int sq);
int mirror(int sq);
void sq_xy(int sq, int *x, int *y);
int xy_sq(int x, int y);
int human_turn(void);
int pulse_on(void);
void draw_square(int sq);
void draw_board_spin(int k);
void draw_board(void);

/* panel.c */
void build_menu(void);
void draw_menu(void);
void draw_card(int y0, int color);
void draw_panel(void);
void build_nd(void);
void draw_newgame_card(void);

/* game.c */
void game_init(void);
void save_state(void);
void maybe_ai(void);
void start_spin(void);
void deliver(int purpose, move_t m);
int load_state(void);
void open_newgame(void);
void dispatch(int a);
void pointer_event(int x, int y, int click);

/* jobs.c */
struct pollfd;
void job_cancel(void);
void job_start(int purpose);
int job_busy(void);
int job_purpose(void);
uint32_t jobs_random(void);
void jobs_newgame(void);
int jobs_init(const char *path);
int jobs_fds(struct pollfd *pf);
void jobs_poll(const struct pollfd *pf, int n);
long jobs_timeout(uint64_t now, long timeout);
void jobs_tick(uint64_t now);
void jobs_shutdown(void);
void jobs_warm(void);

/* input.c */
#define MAX_IN 24
#define MAX_FDS (MAX_IN + 2)
void input_open(void);
int input_fds(struct pollfd *pf);
void input_poll(const struct pollfd *pf, int n);
long input_timeout(uint64_t now, long timeout);
void input_tick(uint64_t now);

/* display.c */
void display_close(void);
int display_open(void);
void present(int x, int y, int w, int h);
void shot(const char *name);
#endif
