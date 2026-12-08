/* SPDX-License-Identifier: GPL-2.0-only */
/* Unified Game Launcher catalog: Native games, PS1 and libretro ROMs. */
#ifndef LUX_GAMES_H
#define LUX_GAMES_H
#include "lm.h"

#define MAX_GAMES 256

enum game_cat {
	GC_ALL = 0,
	GC_RECENT,
	GC_NATIVE,
	GC_PSX,
	GC_NES,
	GC_SNES,
	GC_GBA,
	GC_GB,
	GC_MD,
	GC_LUANTI,	/* worlds of luxanti, "Get games…" and "New world…" (luanti.c, luanti_ui.c) */
	GC_COUNT
};

struct game_entry {
	char id[96];
	char name[96];
	char comment[256];
	char rom[256];
	char exec[160];
	char core[160];
	char save_dir[256];
	char needs[160];
	int cat;          /* GC_NATIVE..GC_MD */
	int ready;        /* 1 = playable right now */
	int needs_missing;/* 0 ok, 1 missing data, 2 missing binary/core */
	int has_save;     /* 1 = resume.state or save.srm/card.srm present */
	int leave_hold;
	int remote;
	int pad;
	long long size;
	long last_played;
};

struct game_cat_info {
	const char *name;
	const char *short_tag;
	const char *icon;
	const char *rom_dir;
	const char *exts;
	const char *core_name;
	const char *core_file;
	uint32_t accent;
};

extern struct game_entry GAMES[MAX_GAMES];
extern int n_games;
extern int games_scanned;

const struct game_cat_info *game_cat_meta(int cat);
void games_scan(const char *lang);
int games_list_cat(int cat, int *out_idx, int max_out);
int games_cat_count(int cat);
int games_core_ready(int cat);
int games_cat_shown(void);	/* categories on the rail: GC_LUANTI only when luxanti is installed */
void games_mark_played(const struct game_entry *g);
void games_build_app(const struct game_entry *g, int fresh, int audio, int aspect,
                     struct app *out);

#endif
