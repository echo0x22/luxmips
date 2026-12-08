/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb: paths, errors, files under fixed directory fds, strings. */
#ifndef CDB_UTIL_H
#define CDB_UTIL_H
#include <dirent.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define LUXCDB_VERSION "1"

/* Where things are. The user path follows LUANTI_USER_PATH as luxanti does; the others can be
 * moved for tests (LUXCDB_RUN, LUXCDB_SHARE, LUXANTI_SHARE, LUXMENU_FRONT). */
struct cdb_paths {
	char user[256];		/* /root/.local/share/luxanti */
	char run[200];		/* /run/luxcdb */
	char share[200];	/* /usr/share/luxcdb: catalog.tsv, cacert.pem */
	char games_share[220];	/* /usr/share/games/luxanti/games: the built-in games */
	char front[200];	/* /run/luxmenu.front */
};
extern struct cdb_paths P;
void cdb_paths_init(void);

/* A job's error: code is one of the words of DESIGN-content.md 11.4 (net clock tls nohash hash
 * space memory zip type conflict busy 404 http io cancel paused internal ...). */
struct cdb_error {
	char code[24];
	char text[200];
	int user;		/* text is meant for the user, in the menu's language (cdb_fail_user) */
};
int cdb_fail(struct cdb_error *e, const char *code, const char *fmt, ...)
	__attribute__((format(printf, 3, 4)));	/* returns -1 */
/* the same with the text of key in the menu's language (en: the English format, also the one
 * used without catalogs); for the errors LuxMenu shows as they are (space, type, exists) */
int cdb_fail_user(struct cdb_error *e, const char *code, const char *key, const char *en, ...);

/* The menu's language (luxmips/src/luxi18n.h, catalogs /usr/share/luxmips/lang/luxcdb/<code>.lang):
 * cdb_lang_init() once at start-up, before any thread; cdb_tr() returns key's text, else en.
 * cdb_note() translates a catalogue note (key "note." + the note as a slug, see lang/en.lang). */
void cdb_lang_init(void);
const char *cdb_tr(const char *key, const char *en);
const char *cdb_note(const char *note);

extern int cdb_verbose;
void cdb_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
uint64_t cdb_now_ms(void);	/* monotonic */

/* Directories: every component is opened with O_NOFOLLOW|O_DIRECTORY from the fd given (never by
 * joining strings into a path that a symlink could redirect). create: mkdirat 0755 when missing. */
int cdb_dir_at(int at, const char *rel, int create);
/* the user path's subdirectory (created): "games", ".luxcdb/dl", "cache/luxcdb/thumb", ... */
int cdb_user_dir(const char *rel);

/* Whole small files. read: NULL when missing or larger than cap; the buffer is NUL-terminated. */
char *cdb_read_at(int dirfd, const char *name, size_t cap, size_t *len);
/* write name.tmp, then rename over name (fsync_it: fsync before the rename). 0 or -1 */
int cdb_write_at(int dirfd, const char *name, const void *data, size_t len, int fsync_it);
/* Remove a tree (or a file) without following symlinks. yield: called every 500 entries. */
int cdb_rmtree_at(int dirfd, const char *name, void (*yield)(void));
/* fdopendir + rewinddir: a dup()ed fd shares its offset with the original, which an earlier
 * readdir may have left at the end */
DIR *cdb_fdopendir(int fd);
/* Exists (lstat) at dirfd: 1 file, 2 directory, 3 other, 0 missing */
int cdb_exists_at(int dirfd, const char *name);

/* Strings */
size_t cdb_strlcpy(char *dst, const char *src, size_t cap);
int cdb_utf8_valid(const char *s, size_t n);
/* TSV field: tabs, newlines and control characters become spaces, invalid UTF-8 becomes U+FFFD,
 * at most cap bytes (cut on a character boundary). out has room for cap + 1. */
void cdb_sanitize(const char *in, size_t n, char *out, size_t cap);
/* one sanitized TSV field (cdb_sanitize, at most cap bytes) and a tab, or a newline when last */
void cdb_tsv_put(FILE *o, const char *s, size_t cap, int last);
/* ContentDB keys: author/name, author [A-Za-z0-9_.-]+ not starting with '.', name [a-z0-9_]+ */
int cdb_valid_key(const char *key);
int cdb_valid_name(const char *name);	/* [a-z0-9_]{1,64} (mods, games, texture packs) */
/* "Wuzzy/tutorial" -> "Wuzzy__tutorial" (file names in the cache) */
void cdb_key_file(const char *key, char *out, size_t cap);
/* Luanti's normalizeGameId: drop one trailing "_game" unless that leaves nothing */
void cdb_normalize_game_id(const char *in, char *out, size_t cap);
/* split a line on tabs in place: at most max fields, returns the count */
int cdb_split_tabs(char *line, char **f, int max);

/* Free space of the file system of the user path, in bytes (-1 on error) */
long long cdb_free_bytes(void);

/* Memory: MemAvailable in KiB and the swap-in counter (pswpin), read with read(2) */
int cdb_meminfo(long *avail_kb, unsigned long long *pswpin);

#endif
