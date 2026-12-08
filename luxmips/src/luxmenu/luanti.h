/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMenu: Games > Luanti and its store (luxmips/src/luxanti/DESIGN-content.md, section 11).
 * luanti.c reads what luxcdb writes (user/cache/luxcdb/<name>.tsv, /run/luxcdb/state and done/),
 * queues jobs and starts "luxcdb serve"; luanti_ui.c draws the category card, the New-world box,
 * the store, Details and Downloads, and takes their keys. ui.c and games.c call the hooks below. */
#ifndef LUX_LUANTI_H
#define LUX_LUANTI_H
#include <stdint.h>
#include "lm.h"

struct game_entry;

/* ---------------------------------------------------------------- data (luanti.c) */
#define LX_MAX_GAMES 320
#define LX_MAX_INST 64
#define LX_MAX_WORLDS 96
#define LX_MAX_DL 16

struct lx_game {
	char key[96], title[96], author[64], desc[208], cls[4], delta[12], zip[12], mapgen[16], fixes[48],
		flags[48], note[160];
	long live, pin, installed;
	int thumb;
};
struct lx_inst {
	char type[12], key[96], folder[64], title[96], gameid[64], cls[4], mapgens[150], modes[12], fixes[48];
	long release;
	int broken;
};
struct lx_world {
	char folder[64], name[96], gameid[64], game_title[96], game_key[96], cls[4], mode[12], mapgen[16];
	int present, mods;
};
struct lx_dl {
	char key[96], title[96];
	long release;
	long long have, size;
};
struct lx_state {
	int running, pid, queued;
	char job[96], op[16], key[96], title[96], phase[16], paused[16];
	long long done, total, rate, eta;
};

extern struct lx_game *lx_games;	/* the store list (games.tsv), loaded while the store is open */
extern int lx_n_games;
extern struct lx_inst lx_inst[LX_MAX_INST];
extern int lx_n_inst;
extern struct lx_world lx_worlds[LX_MAX_WORLDS];
extern int lx_n_worlds;
extern struct lx_dl lx_dls[LX_MAX_DL];
extern int lx_n_dls;
extern struct lx_state lx_st;

int lx_available(void);			/* /usr/local/bin/luxanti exists */
int lx_store_available(void);		/* and luxcdb */
/* installed.tsv, worlds.tsv, downloads.tsv; "luxcdb scan" first when they are missing or older than
 * the games/ and worlds/ folders; without them, the built-in games and world folders as they are */
void lx_load_local(void);
int lx_load_games(void);		/* games.tsv into lx_games; -1 when there is none */
void lx_free_games(void);
long lx_list_age(void);			/* seconds since games.tsv was written, -1 when missing */
const struct lx_inst *lx_installed(const char *key);	/* a downloaded game by key */
/* a job: op and key (may be NULL), extra "k=v\n" lines; starts luxcdb serve. The job's name or NULL */
const char *lx_queue(const char *op, const char *key, const char *extra);
/* done/<job>: 1 ok, 0 not yet, -1 failed (code, text filled); the file is removed when read */
int lx_done(const char *job, char *code, size_t ccap, char *text, size_t tcap);
void lx_read_state(void);		/* /run/luxcdb/state into lx_st */
int lx_queue_count(void);		/* job files waiting */
void lx_keep_serving(void);		/* jobs wait and nothing serves them: start it */
/* synchronous luxcdb calls (world new/rename/delete, scan): exit status, output in out */
int lx_run(const char *const *args, char *out, size_t cap);
/* the focused game's thumbnail: mapped .argb, or NULL (asked for after 300 ms at rest) */
const struct sprite *lx_thumb(const char *key, uint32_t now);
void lx_thumb_drop(void);
/* the store needs a redraw for the thumbnail: it is due to be asked for, or its file arrived */
int lx_thumb_due(uint32_t now);
/* the message for an error code of a job (op: install, update, remove, list...; DESIGN-content.md 11.4) */
const char *lx_err_text(const char *op, const char *code, const char *text);

/* ---------------------------------------------------------------- the hooks (luanti_ui.c) */
int luanti_store_open(void);		/* the store (or Details) has the screen */
void luanti_store_draw(void);
void luanti_store_key(int k);
void luanti_store_hover(int x, int y);
/* the card of Games > Luanti for the focused row (a world or an action row) */
void luanti_card_draw(const struct game_entry *g, int list_focused);
/* keys while the Luanti category's list (or its card) has the focus: 1 = taken */
int luanti_list_key(int k, const struct game_entry *cur);
int luanti_card_hover(int x, int y, const struct game_entry *cur);
int luanti_back(void);			/* BACK: 1 = taken (closes a box, a card, the store) */
int luanti_menu_key(void);		/* MENU (pad OPTIONS): to the card's buttons; 1 = taken */
/* OK held 2 s: the focused button wants it; press/release go to luanti_hold */
int luanti_hold_wanted(void);
void luanti_hold(int value, uint32_t now);
/* the on-screen keyboard: what it is for, and its result */
void luanti_edit_texts(const char **context, const char **title, const char **submit);
int luanti_edit_submit(const char *value, char *err, size_t cap);	/* 1 = close the keyboard */
/* every screen: the progress line of a running job; every tick: polls and toasts */
void luanti_overlay(void);
int luanti_tick(uint32_t now, int *redraw);	/* ms to the next poll, -1 none */
uint32_t luanti_sig(void);		/* changes when the Luanti views change (navigation sounds) */

/* ---------------------------------------------------------------- what ui.c lends (ui.c) */
void ui_header(const char *title, uint32_t accent, const char *sub);
void ui_hints(const char *const *items, int n);
void ui_caps(int x, int y, const char *s, uint32_t c, int flags);
void ui_say(const char *msg, uint32_t col, int ms);
void ui_games_rescan(void);
void ui_launch_game(const struct game_entry *g);
void ui_edit_open(unsigned limit, const char *initial);
void ui_games_focus(const char *id);	/* the Luanti row with this id gets the focus */
int ui_luanti_row(void);		/* the focused row of Games > Luanti */

#endif
