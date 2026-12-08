/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxarcade: three small games for the LuxMIPS projector in one program, chosen by its first
 * argument (blocks, mines, snake; one .app each in LuxMenu's Games).
 *
 *   main.c      start-up, the main loop (input, timers), the pause card and the end card, best scores
 *   blocks.c    falling blocks: a 10 x 20 well, seven shapes, rotation with wall kicks
 *   mines.c     minesweeper: three fields, a safe first square, flags, opening around a number
 *   snake.c     snake: a growing snake, food, a bonus that does not wait
 *   look.c      what the three share on screen: the background, the title, the panels, the cards
 *   input.c     remote, gamepads, keyboards, touchpad -> actions (from luxchess)
 *   display.c   fb0 and tty1, or PPM screenshots on the laptop (from luxchess)
 *   gfx.c       drawing, text and tiles (from luxchess); font.c the glyphs (mkfont.py)
 *
 * The games draw from tiles painted once at start (memcpy per row): a whole 10 x 20 well costs a
 * few ms on the 74Kc, a step of the snake a handful of cells. Texts are English, or Russian when that
 * is the system language (games keep to these two). */
#ifndef LUXARCADE_H
#define LUXARCADE_H
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include "gfx.h"

/* actions: what a key means (input.c); the games decide what they do */
enum { A_NONE, A_UP, A_DOWN, A_LEFT, A_RIGHT, A_OK, A_BACK, A_MENU, A_ALT, A_ALT2 };

/* colours of the games */
#define C_CYAN RGB(0, 214, 255)
#define C_BOARD RGB(17, 15, 14)
#define C_GRID RGB(27, 25, 23)
#define C_PANEL RGB(30, 27, 24)
#define C_GOLD RGB(255, 196, 64)
#define C_MINT RGB(60, 220, 170)

/* texts */
enum {
	T_BLOCKS, T_MINES, T_SNAKE, T_PAUSE, T_CONTINUE, T_NEW, T_EXIT, T_OVER, T_SCORE, T_BEST, T_LINES,
	T_LEVEL, T_NEXT, T_RECORD, T_AGAIN, T_FIELD, T_EASY, T_MEDIUM, T_HARD, T_LEFT_MINES, T_TIME, T_LENGTH,
	T_CLEARED, T_BOOM, T_CRASH, T_K_MOVE, T_K_ROTATE, T_K_DROP, T_K_FASTER, T_K_PAUSE, T_K_OPEN,
	T_K_FLAG, T_K_TURN, T_K_CHOOSE, T_K_EXIT, T_DOUBLE, T_TRIPLE, T_QUAD, T_SPEED, T_FIRST_OPEN, T_K_CONTINUE,
	T_LEVEL_UP, T_WALLS, T_WALLS_SOLID, T_WALLS_WRAP, T_N
};
const char *T(int id);
int lang_ru(void);

/* main.c */
extern volatile sig_atomic_t quit;
uint64_t now_ms(void);
uint32_t rnd(void);                    /* xorshift, seeded at start */
void dirty(int x, int y, int w, int h); /* this rectangle goes to the screen after this round */
void redraw_all(void);                 /* everything: the game, then the open card over it */
void game_over(int won, long score, long best, int record, const char *big, const char *line);
void pause_open(void);
const char *data_dir(void);
long best_get(const char *key);
void best_put(const char *key, long v);

/* the game a .app starts */
struct game {
	const char *id;
	int title;                         /* T_* */
	void (*init)(void);                /* once: tiles */
	void (*start)(void);               /* a new game */
	void (*draw)(void);                /* the whole screen (the card, if open, is drawn by main.c over it) */
	void (*action)(int a);             /* a key while the game runs */
	long (*tick)(uint64_t now);        /* timers; ms to the next call, -1 none */
	void (*paused)(int on);            /* the pause card opens or closes (clocks stop) */
	int option;                        /* mines: the field, snake: the walls; a row of the pause card */
	int option_label;                  /* T_* of that row (when option_names != NULL); kept in the best file */
	const int *option_names;
	int n_options;
	void (*pointer)(int x, int y, int click); /* the phone's touchpad or a mouse; NULL: a click is OK */
};
extern struct game blocks_game, mines_game, snake_game, *game;

/* look.c: the shared screen */
void look_init(void);
void look_static(int key, void (*paint)(void)); /* back()'s layer: the background + paint() (once per key) */
void back(int x, int y, int w, int h);  /* that layer (the background and the static parts) into a rectangle */
void title_bar(int title, const char *right); /* the lens and the game's name, top left; right: top right */
void panel_card(int x, int y, int w, int h);
void stat_box(int x, int y, int label, const char *value, uint32_t c); /* a small label and a big number */
void hints(int x, int y, const int *kl, int n); /* key chips, one under the other: {key text id, label id} */
const char *key_name(int t);
void fmt_num(char *out, int cap, long v); /* 12 345 */
void fmt_time(char *out, int cap, long ms); /* 1:05 */

/* input.c */
extern int rep_delay, rep_rate;
void input_open(void);
int input_fds(struct pollfd *pf);
void input_poll(const struct pollfd *pf, int n);
long input_timeout(uint64_t now, long timeout);
void input_tick(uint64_t now);
void dispatch(int a);
void pointer_event(int x, int y, int click);

/* display.c */
void display_close(void);
int display_open(void);
void present(int x, int y, int w, int h);
void shot(const char *name);
#endif
