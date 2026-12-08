/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb: installed games, worlds, the content lock and the TSV scan (DESIGN-content.md 8.9, 10). */
#ifndef CDB_WORLD_H
#define CDB_WORLD_H
#include "cdb_util.h"

struct cdb_inst_item {
	char type[12];		/* "game" (user path) or "builtin" (/usr/share/games/luxanti/games) */
	char key[160];		/* author/name when known (manifest, or game.conf author + folder) */
	char folder[80];
	char gameid[80];	/* normalizeGameId(folder) */
	char title[120];
	char aliases[200];	/* game.conf aliases, normalized, comma separated */
	char allowed[160], disallowed[160];	/* game.conf allowed_mapgens, disallowed_mapgens */
	char mg_name[16];	/* the game's own minetest.conf */
	char fixes[48];
	long release;
	int broken;
	int map_persistent;
	int force_creative, force_damage;	/* game.conf disabled_settings: -1 free, 0 off, 1 on */
};
struct cdb_installed {
	struct cdb_inst_item *it;
	int n;
};
int cdb_installed_scan(struct cdb_installed *in);
void cdb_installed_free(struct cdb_installed *in);
/* a user game by key (or, without one, by folder == name) */
const struct cdb_inst_item *cdb_installed_find(const struct cdb_installed *in, const char *key, const char *name);
int cdb_installed_builtin(const struct cdb_installed *in, const char *gameid);
/* the game Luanti would load for a gameid: share games first, then user games, then aliases */
const struct cdb_inst_item *cdb_installed_game(const struct cdb_installed *in, const char *gameid);

/* local marks in .luxcdb/local.tsv: "oom", "broken", "hidden" */
int cdb_mark_get(const char *key, const char *mark);
int cdb_mark_set(const char *key, const char *mark, int on);

/* the content lock (user/.luxcdb/lock): exclusive, not blocking; fd or -1 (a game holds it) */
int cdb_lock_content(void);
void cdb_unlock_content(int fd);

/* installed.tsv, worlds.tsv, downloads.tsv */
int cdb_scan_write(struct cdb_error *e);

/* map generators for a new world of this game (10.1): candidates in preference order, default */
int cdb_mapgen_candidates(const struct cdb_inst_item *g, char out[][16], int max);
void cdb_mapgen_default(const struct cdb_inst_item *g, const char *catalog, char *out, size_t cap);

/* worlds: new (folder chosen from the title, unique), rename (world_name), delete (to the trash) */
int cdb_world_new(const char *gameid, const char *title, const char *mapgen, const char *mode, const char *key,
		  char *folder, size_t fcap, struct cdb_error *e);
int cdb_world_rename(const char *folder, const char *title, struct cdb_error *e);
int cdb_world_delete(const char *folder, struct cdb_error *e);
/* world folder name from a title: [a-z0-9_-]{1,32}, Cyrillic transliterated */
void cdb_world_folder(const char *title, char *out, size_t cap);

#endif
