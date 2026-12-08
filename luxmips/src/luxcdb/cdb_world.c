/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb: installed games, worlds, the content lock and the TSV scan. */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/random.h>
#endif
#include "cdb_api.h"
#include "cdb_world.h"
#include "ltconf.h"
#include "luxcdb_proto.h"

#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE (1 << 0)
#endif

/* ---------------------------------------------------------------- installed games */
static void norm_list(const char *in, char *out, size_t cap)	/* "a_game, b" -> "a,b" */
{
	char tmp[400], *save = NULL, *t;

	out[0] = 0;
	cdb_strlcpy(tmp, in, sizeof(tmp));
	for (t = strtok_r(tmp, ",", &save); t; t = strtok_r(NULL, ",", &save)) {
		char id[80];

		while (*t == ' ') t++;
		for (char *e = t + strlen(t); e > t && e[-1] == ' '; ) *--e = 0;
		if (!*t)
			continue;
		cdb_normalize_game_id(t, id, sizeof(id));
		if (strlen(out) + strlen(id) + 2 >= cap)
			break;
		if (out[0])
			strcat(out, ",");
		strcat(out, id);
	}
}

static void manifest_head(int gfd, struct cdb_inst_item *g)
{
	char buf[1024];
	int fd = openat(gfd, ".luxcdb.manifest", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	ssize_t r;
	char *save = NULL, *line;

	if (fd < 0)
		return;
	r = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (r <= 0)
		return;
	buf[r] = 0;
	for (line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		if (!strncmp(line, "key=", 4) && cdb_valid_key(line + 4))
			cdb_strlcpy(g->key, line + 4, sizeof(g->key));
		else if (!strncmp(line, "fixes=", 6))
			cdb_sanitize(line + 6, strlen(line + 6), g->fixes, sizeof(g->fixes) - 1);
		else if (!strncmp(line, "release=", 8) && !g->release)
			g->release = atol(line + 8);
		else if (line[0] == 'f' && line[1] == ' ')
			break;
	}
}

static void scan_games_dir(struct cdb_installed *in, int dirfd, const char *type)
{
	DIR *d;
	struct dirent *de;
	int dup_fd = dup(dirfd);

	if (dup_fd < 0 || !(d = cdb_fdopendir(dup_fd))) {
		if (dup_fd >= 0)
			close(dup_fd);
		return;
	}
	while ((de = readdir(d)) && in->n < 512) {
		struct cdb_inst_item *g;
		struct ltconf *c, *mc;
		const char *v;
		int gfd;

		if (de->d_name[0] == '.' || strlen(de->d_name) >= sizeof(g->folder))
			continue;
		gfd = openat(dirfd, de->d_name, O_RDONLY | O_DIRECTORY | O_CLOEXEC);	/* the built-in lite game links */
		if (gfd < 0)
			continue;
		if (!(c = ltconf_read_at(gfd, "game.conf", NULL, NULL)) || cdb_exists_at(gfd, "game.conf") != 1) {
			ltconf_free(c);
			close(gfd);
			continue;	/* as Luanti: no game.conf, no game */
		}
		if (!(in->n & 15)) {
			struct cdb_inst_item *ni = realloc(in->it, (size_t)(in->n + 16) * sizeof(*ni));

			if (!ni) {
				ltconf_free(c);
				close(gfd);
				break;
			}
			in->it = ni;
		}
		g = &in->it[in->n++];
		memset(g, 0, sizeof(*g));
		cdb_strlcpy(g->type, type, sizeof(g->type));
		cdb_strlcpy(g->folder, de->d_name, sizeof(g->folder));
		cdb_normalize_game_id(de->d_name, g->gameid, sizeof(g->gameid));
		v = ltconf_get(c, "title");
		if (!v)
			v = ltconf_get(c, "name");
		cdb_sanitize(v ? v : g->gameid, strlen(v ? v : g->gameid), g->title, sizeof(g->title) - 1);
		if ((v = ltconf_get(c, "aliases")))
			norm_list(v, g->aliases, sizeof(g->aliases));
		if ((v = ltconf_get(c, "allowed_mapgens")))
			norm_list(v, g->allowed, sizeof(g->allowed));
		if ((v = ltconf_get(c, "disallowed_mapgens")))
			norm_list(v, g->disallowed, sizeof(g->disallowed));
		g->map_persistent = ltconf_get_bool(c, "map_persistent", 1);
		g->force_creative = g->force_damage = -1;
		if ((v = ltconf_get(c, "disabled_settings"))) {	/* hidden, and false ("!": true) */
			char tmp[200], *save = NULL, *t;

			cdb_strlcpy(tmp, v, sizeof(tmp));
			for (t = strtok_r(tmp, ", ", &save); t; t = strtok_r(NULL, ", ", &save)) {
				int on = *t == '!';

				if (!strcmp(t + on, "creative_mode"))
					g->force_creative = on;
				else if (!strcmp(t + on, "enable_damage"))
					g->force_damage = on;
			}
		}
		if ((v = ltconf_get(c, "release")))
			g->release = atol(v);
		if (!strcmp(type, "game")) {
			const char *author = ltconf_get(c, "author");

			manifest_head(gfd, g);
			if (!g->key[0] && author && g->release) {	/* installed by Luanti's own browser */
				char k[400];

				snprintf(k, sizeof(k), "%s/%s", author, de->d_name);
				if (cdb_valid_key(k))
					cdb_strlcpy(g->key, k, sizeof(g->key));
			}
			g->broken = g->key[0] && cdb_mark_get(g->key, "broken");
		} else if (!strcmp(g->gameid, "minetest") || !strcmp(g->gameid, "minetest_lite")) {
			cdb_strlcpy(g->key, "Luanti/minetest_game", sizeof(g->key));
		}
		mc = ltconf_read_at(gfd, "minetest.conf", NULL, NULL);
		if (mc && (v = ltconf_get(mc, "mg_name")))
			cdb_sanitize(v, strlen(v), g->mg_name, sizeof(g->mg_name) - 1);
		ltconf_free(mc);
		ltconf_free(c);
		close(gfd);
	}
	closedir(d);
}

int cdb_installed_scan(struct cdb_installed *in)
{
	int fd;

	memset(in, 0, sizeof(*in));
	if ((fd = open(P.games_share, O_RDONLY | O_DIRECTORY | O_CLOEXEC)) >= 0) {
		scan_games_dir(in, fd, "builtin");
		close(fd);
	}
	if ((fd = cdb_user_dir("games")) >= 0) {
		scan_games_dir(in, fd, "game");
		close(fd);
	}
	return 0;
}

void cdb_installed_free(struct cdb_installed *in)
{
	free(in->it);
	in->it = NULL;
	in->n = 0;
}

const struct cdb_inst_item *cdb_installed_find(const struct cdb_installed *in, const char *key, const char *name)
{
	for (int i = 0; i < in->n; i++)
		if (!strcmp(in->it[i].type, "game") && in->it[i].key[0] && key && !strcmp(in->it[i].key, key))
			return &in->it[i];
	for (int i = 0; name && i < in->n; i++)
		if (!strcmp(in->it[i].type, "game") && !in->it[i].key[0] && !strcmp(in->it[i].folder, name))
			return &in->it[i];
	return NULL;
}

int cdb_installed_builtin(const struct cdb_installed *in, const char *gameid)
{
	for (int i = 0; i < in->n; i++)
		if (!strcmp(in->it[i].type, "builtin") && !strcmp(in->it[i].gameid, gameid))
			return 1;
	return 0;
}

static int in_list(const char *list, const char *id)
{
	size_t n = strlen(id);

	for (const char *p = list; p && *p; ) {
		const char *c = strchr(p, ',');
		size_t l = c ? (size_t)(c - p) : strlen(p);

		if (l == n && !strncmp(p, id, n))
			return 1;
		p = c ? c + 1 : NULL;
	}
	return 0;
}

const struct cdb_inst_item *cdb_installed_game(const struct cdb_installed *in, const char *gameid)
{
	char id[80];

	cdb_normalize_game_id(gameid, id, sizeof(id));
	for (int pass = 0; pass < 2; pass++)	/* share first, as getAvailableGamePaths' try_emplace */
		for (int i = 0; i < in->n; i++)
			if (!strcmp(in->it[i].type, pass ? "game" : "builtin") && !strcmp(in->it[i].gameid, id))
				return &in->it[i];
	for (int i = 0; i < in->n; i++)
		if (in_list(in->it[i].aliases, id))
			return &in->it[i];
	return NULL;
}

/* ---------------------------------------------------------------- local marks */
int cdb_mark_get(const char *key, const char *mark)
{
	int fd = cdb_user_dir(".luxcdb"), hit = 0;
	char *buf, *save = NULL, *line;

	if (fd < 0)
		return 0;
	buf = cdb_read_at(fd, "local.tsv", 256 * 1024, NULL);
	close(fd);
	if (!buf)
		return 0;
	for (line = strtok_r(buf, "\n", &save); line && !hit; line = strtok_r(NULL, "\n", &save)) {
		char *tab = strchr(line, '\t');

		if (tab && (size_t)(tab - line) == strlen(key) && !strncmp(line, key, strlen(key)) && !strcmp(tab + 1, mark))
			hit = 1;
	}
	free(buf);
	return hit;
}

int cdb_mark_set(const char *key, const char *mark, int on)
{
	int fd = cdb_user_dir(".luxcdb"), r;
	char *buf, *save = NULL, *line, *out;
	size_t o = 0, cap;

	if (fd < 0 || !cdb_valid_key(key))
		return fd >= 0 ? close(fd), -1 : -1;
	buf = cdb_read_at(fd, "local.tsv", 256 * 1024, NULL);
	cap = (buf ? strlen(buf) : 0) + strlen(key) + strlen(mark) + 4;
	out = malloc(cap);
	if (!out) {
		free(buf);
		close(fd);
		return -1;
	}
	for (line = buf ? strtok_r(buf, "\n", &save) : NULL; line; line = strtok_r(NULL, "\n", &save)) {
		char *tab = strchr(line, '\t');

		if (tab && (size_t)(tab - line) == strlen(key) && !strncmp(line, key, strlen(key)) && !strcmp(tab + 1, mark))
			continue;
		o += (size_t)snprintf(out + o, cap - o, "%s\n", line);
	}
	if (on)
		o += (size_t)snprintf(out + o, cap - o, "%s\t%s\n", key, mark);
	r = cdb_write_at(fd, "local.tsv", out, o, 0);
	free(out);
	free(buf);
	close(fd);
	return r;
}

/* ---------------------------------------------------------------- content lock */
int cdb_lock_content(void)
{
	int dfd = cdb_user_dir(".luxcdb"), fd;

	if (dfd < 0)
		return -1;
	fd = openat(dfd, "lock", O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0644);
	close(dfd);
	if (fd < 0)
		return -1;
	if (flock(fd, LOCK_EX | LOCK_NB)) {
		close(fd);
		errno = EWOULDBLOCK;
		return -1;
	}
	return fd;
}

void cdb_unlock_content(int fd)
{
	if (fd >= 0) {
		flock(fd, LOCK_UN);
		close(fd);
	}
}

/* ---------------------------------------------------------------- map generators */
static const char *const mg_pref[] = { "v7", "flat", "v6", "valleys", "carpathian", "singlenode", "fractal", "v5" };

int cdb_mapgen_candidates(const struct cdb_inst_item *g, char out[][16], int max)
{
	int n = 0;

	for (size_t i = 0; i < sizeof(mg_pref) / sizeof(mg_pref[0]) && n < max; i++) {
		if (g && g->allowed[0] && !in_list(g->allowed, mg_pref[i]))
			continue;
		if (g && in_list(g->disallowed, mg_pref[i]))
			continue;
		cdb_strlcpy(out[n++], mg_pref[i], 16);
	}
	if (!n && max)	/* everything refused: Luanti would still need one */
		cdb_strlcpy(out[n++], "singlenode", 16);
	return n;
}

void cdb_mapgen_default(const struct cdb_inst_item *g, const char *catalog, char *out, size_t cap)
{
	char cand[8][16];
	int n = cdb_mapgen_candidates(g, cand, 8);

	for (int pass = 0; pass < 2; pass++) {
		const char *want = pass ? (g ? g->mg_name : "") : catalog;

		for (int i = 0; want && want[0] && i < n; i++)
			if (!strcmp(cand[i], want)) {
				cdb_strlcpy(out, want, cap);
				return;
			}
	}
	cdb_strlcpy(out, cand[0], cap);
}

/* ---------------------------------------------------------------- worlds */
void cdb_world_folder(const char *title, char *out, size_t cap)
{
	static const struct { unsigned cp; const char *s; } tr[] = {
		{ 0x430, "a" }, { 0x431, "b" }, { 0x432, "v" }, { 0x433, "g" }, { 0x434, "d" }, { 0x435, "e" },
		{ 0x451, "e" }, { 0x436, "zh" }, { 0x437, "z" }, { 0x438, "i" }, { 0x439, "y" }, { 0x43A, "k" },
		{ 0x43B, "l" }, { 0x43C, "m" }, { 0x43D, "n" }, { 0x43E, "o" }, { 0x43F, "p" }, { 0x440, "r" },
		{ 0x441, "s" }, { 0x442, "t" }, { 0x443, "u" }, { 0x444, "f" }, { 0x445, "kh" }, { 0x446, "ts" },
		{ 0x447, "ch" }, { 0x448, "sh" }, { 0x449, "shch" }, { 0x44A, "" }, { 0x44B, "y" }, { 0x44C, "" },
		{ 0x44D, "e" }, { 0x44E, "yu" }, { 0x44F, "ya" }, { 0x456, "i" }, { 0x457, "yi" }, { 0x454, "ye" },
		{ 0x491, "g" },
	};
	const unsigned char *p = (const unsigned char *)title;
	size_t o = 0;
	size_t lim = cap - 1 < 32 ? cap - 1 : 32;

	while (*p && o < lim) {
		unsigned cp = *p;
		const char *rep = NULL;
		char one[2] = { 0, 0 };

		if (cp >= 0xC0 && (p[1] & 0xC0) == 0x80 && cp < 0xE0) {
			cp = ((cp & 0x1F) << 6) | (p[1] & 0x3F);
			p += 2;
			if (cp >= 0x410 && cp <= 0x42F)
				cp += 0x20;
			else if (cp >= 0x400 && cp <= 0x40F)
				cp += 0x50;
			else if (cp == 0x490)
				cp = 0x491;
			for (size_t i = 0; i < sizeof(tr) / sizeof(tr[0]); i++)
				if (tr[i].cp == cp)
					rep = tr[i].s;
			if (!rep)
				rep = "_";
		} else if (cp >= 0x80) {
			p++;
			while ((*p & 0xC0) == 0x80)
				p++;
			rep = "_";
		} else {
			p++;
			one[0] = (char)(isalnum((int)cp) ? tolower((int)cp) : cp == '-' ? '-' : '_');
			rep = one;
		}
		for (; *rep && o < lim; rep++) {
			if (*rep == '_' && (!o || out[o - 1] == '_'))
				continue;
			out[o++] = *rep;
		}
	}
	while (o && (out[o - 1] == '_' || out[o - 1] == '-'))
		o--;
	out[o] = 0;
}

static unsigned long long random_u64(void)
{
	unsigned long long v = 0;

	if (getrandom(&v, sizeof(v), 0) != (ssize_t)sizeof(v)) {
		int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);

		if (fd < 0 || read(fd, &v, sizeof(v)) != (ssize_t)sizeof(v))
			v = (unsigned long long)time(NULL) * 6364136223846793005ULL + (unsigned long long)getpid();
		if (fd >= 0)
			close(fd);
	}
	return v ? v : 1;
}

static int rename_noreplace(int from_dir, const char *from, int to_dir, const char *to)
{
	return (int)syscall(SYS_renameat2, from_dir, from, to_dir, to, RENAME_NOREPLACE);
}

int cdb_world_new(const char *gameid, const char *title, const char *mapgen, const char *mode, const char *key,
		  char *folder, size_t fcap, struct cdb_error *e)
{
	struct cdb_installed in;
	const struct cdb_inst_item *g;
	struct ltconf *c = NULL, *mm = NULL;
	char base[40], tmp[64], name[100], mg[16], seed[32];
	int wfd = -1, nfd = -1, lock = -1, r = -1, survival = mode && !strcmp(mode, "survival");

	cdb_installed_scan(&in);
	g = cdb_installed_game(&in, gameid);
	if (!g || g->broken) {
		cdb_fail(e, "nogame", "game %s is not installed", gameid);
		goto out;
	}
	cdb_sanitize(title, strlen(title), name, 64);
	for (char *s = name; *s; s++)	/* Luanti trims values; '"""' and '=' are harmless after the first */
		if (*s == '\r' || *s == '\n')
			*s = ' ';
	while (name[0] == ' ')
		memmove(name, name + 1, strlen(name));
	for (size_t l = strlen(name); l && name[l - 1] == ' '; l--)
		name[l - 1] = 0;
	if (!name[0])
		cdb_strlcpy(name, g->title, sizeof(name));
	cdb_world_folder(name, base, sizeof(base));
	if (!base[0])
		snprintf(base, sizeof(base), "world");
	if ((wfd = cdb_user_dir("worlds")) < 0) {
		cdb_fail(e, "io", "worlds folder");
		goto out;
	}
	snprintf(tmp, sizeof(tmp), ".new-%08llx", random_u64() & 0xFFFFFFFFULL);
	if (mkdirat(wfd, tmp, 0755) || (nfd = openat(wfd, tmp, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)) < 0) {
		cdb_fail(e, errno == ENOSPC ? "space" : "io", "cannot make the world: %s", strerror(errno));
		goto out;
	}
	c = ltconf_parse("", 0, NULL);
	if (!c) {
		cdb_fail(e, "memory", "world.mt");
		goto out;
	}
	/* what loadGameConfAndInitWorld writes, plus our key */
	ltconf_set(c, "world_name", name);
	ltconf_set(c, "gameid", g->gameid);
	ltconf_set(c, "backend", g->map_persistent ? "sqlite3" : "dummy");
	ltconf_set(c, "player_backend", "sqlite3");
	ltconf_set(c, "auth_backend", "sqlite3");
	ltconf_set(c, "mod_storage_backend", "sqlite3");
	{	/* the game's disabled_settings win, as in the main menu (tab_local.lua) */
		int creative = g->force_creative >= 0 ? g->force_creative : !survival;
		int damage = g->force_damage >= 0 ? g->force_damage : !creative;

		ltconf_set(c, "creative_mode", creative ? "true" : "false");
		ltconf_set(c, "enable_damage", damage ? "true" : "false");
		/* luxanti applies these two only to worlds that carry this key (patch 0007) */
		ltconf_set(c, "luxcdb_mode", creative ? "creative" : "survival");
	}
	if (key && key[0] && cdb_valid_key(key))
		ltconf_set(c, "luxcdb_game_key", key);
	else if (g->key[0] && strcmp(g->type, "builtin"))
		ltconf_set(c, "luxcdb_game_key", g->key);
	if (ltconf_write_at(c, nfd, "world.mt")) {
		cdb_fail(e, "io", "cannot write world.mt");
		goto out;
	}
	if (strcmp(g->type, "builtin")) {	/* Minetest Game keeps luxanti's v6 default */
		char cand[8][16];
		int n = cdb_mapgen_candidates(g, cand, 8), ok = 0;
		struct cat cat;
		const struct cat_row *cr;

		cdb_catalog_load(&cat);
		cr = g->key[0] ? cdb_catalog_find(&cat, g->key) : NULL;
		cdb_mapgen_default(g, cr ? cr->mapgen : "", mg, sizeof(mg));
		cdb_catalog_free(&cat);
		for (int i = 0; mapgen && mapgen[0] && i < n; i++)
			if (!strcmp(cand[i], mapgen)) {
				cdb_strlcpy(mg, mapgen, sizeof(mg));
				ok = 1;
			}
		if (mapgen && mapgen[0] && !ok)
			cdb_log("map generator %s not allowed by %s: %s", mapgen, g->gameid, mg);
		mm = ltconf_parse("", 0, "[end_of_params]");
		snprintf(seed, sizeof(seed), "%llu", random_u64());
		if (!mm || ltconf_set(mm, "mg_name", mg) || ltconf_set(mm, "seed", seed) || ltconf_write_at(mm, nfd, "map_meta.txt")) {
			cdb_fail(e, "io", "cannot write map_meta.txt");
			goto out;
		}
	}
	if ((lock = cdb_lock_content()) < 0) {
		cdb_fail(e, "busy", "a game is running");
		goto out;
	}
	for (int k = 1; k < 1000; k++) {
		char f[48];

		if (k == 1)
			snprintf(f, sizeof(f), "%s", base);
		else
			snprintf(f, sizeof(f), "%.29s_%d", base, k);
		if (!rename_noreplace(wfd, tmp, wfd, f)) {
			cdb_strlcpy(folder, f, fcap);
			r = 0;
			break;
		}
		if (errno != EEXIST && errno != ENOTEMPTY) {
			cdb_fail(e, "io", "cannot name the world: %s", strerror(errno));
			break;
		}
	}
	if (r && !e->code[0])
		cdb_fail(e, "io", "too many worlds with that name");
out:
	if (r && nfd >= 0)
		cdb_rmtree_at(wfd, tmp, NULL);
	cdb_unlock_content(lock);
	ltconf_free(c);
	ltconf_free(mm);
	if (nfd >= 0)
		close(nfd);
	if (wfd >= 0)
		close(wfd);
	cdb_installed_free(&in);
	return r;
}

static int world_dir(const char *folder, struct cdb_error *e)
{
	int wfd, fd;

	if (!folder[0] || folder[0] == '.' || strchr(folder, '/') || strlen(folder) > 64)
		return cdb_fail(e, "internal", "bad world folder");
	if ((wfd = cdb_user_dir("worlds")) < 0)
		return cdb_fail(e, "io", "worlds folder");
	fd = openat(wfd, folder, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	close(wfd);
	if (fd < 0)
		return cdb_fail(e, "404", "no such world");
	return fd;
}

int cdb_world_rename(const char *folder, const char *title, struct cdb_error *e)
{
	int fd = world_dir(folder, e), lock, r = -1;
	struct ltconf *c;
	char name[100];

	if (fd < 0)
		return -1;
	cdb_sanitize(title, strlen(title), name, 64);
	if (!name[0] || !(c = ltconf_read_at(fd, "world.mt", NULL, NULL))) {
		close(fd);
		return cdb_fail(e, "internal", "bad name or world.mt");
	}
	if ((lock = cdb_lock_content()) < 0)
		cdb_fail(e, "busy", "a game is running");
	else if (ltconf_set(c, "world_name", name) || ltconf_write_at(c, fd, "world.mt"))
		cdb_fail(e, "io", "cannot write world.mt");
	else
		r = 0;
	cdb_unlock_content(lock);
	ltconf_free(c);
	close(fd);
	return r;
}

int cdb_world_delete(const char *folder, struct cdb_error *e)
{
	int fd = world_dir(folder, e), wfd, tfd, lock, r = -1;
	char t[120];

	if (fd < 0)
		return -1;
	close(fd);
	wfd = cdb_user_dir("worlds");
	tfd = cdb_user_dir(".luxcdb/trash");
	snprintf(t, sizeof(t), "world-%s-%08llx", folder, random_u64() & 0xFFFFFFFFULL);
	if ((lock = cdb_lock_content()) < 0)
		cdb_fail(e, "busy", "a game is running");
	else if (wfd < 0 || tfd < 0 || renameat(wfd, folder, tfd, t))
		cdb_fail(e, "io", "cannot remove the world: %s", strerror(errno));
	else
		r = 0;
	cdb_unlock_content(lock);
	if (!r)
		cdb_rmtree_at(tfd, t, NULL);	/* worlds are a few big files: quick */
	if (wfd >= 0) close(wfd);
	if (tfd >= 0) close(tfd);
	return r;
}

/* ---------------------------------------------------------------- the scan */
static int write_mem(int dfd, const char *name, char *buf, size_t len)
{
	int r = cdb_write_at(dfd, name, buf, len, 0);

	free(buf);
	return r;
}

static void scan_worlds(FILE *o, const struct cdb_installed *in, const struct cat *cat)
{
	int wfd = cdb_user_dir("worlds");
	DIR *d;
	struct dirent *de;

	if (wfd < 0 || !(d = cdb_fdopendir(dup(wfd)))) {
		if (wfd >= 0)
			close(wfd);
		return;
	}
	while ((de = readdir(d))) {
		struct ltconf *c, *mm;
		const struct cdb_inst_item *g;
		const char *v, *k, *val;
		char key[160] = "", mg[16] = "", mods[16], gid[80];
		int fd, nmods = 0, missing;

		if (de->d_name[0] == '.')
			continue;
		if ((fd = openat(wfd, de->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)) < 0)
			continue;
		c = ltconf_read_at(fd, "world.mt", NULL, &missing);
		if (!c || missing) {
			ltconf_free(c);
			close(fd);
			continue;
		}
		v = ltconf_get(c, "gameid");
		cdb_sanitize(v ? v : "", v ? strlen(v) : 0, gid, 64);
		g = gid[0] ? cdb_installed_game(in, gid) : NULL;
		if ((v = ltconf_get(c, "luxcdb_game_key")) && cdb_valid_key(v))
			cdb_strlcpy(key, v, sizeof(key));
		else if (g && g->key[0])
			cdb_strlcpy(key, g->key, sizeof(key));
		for (int i = 0; ltconf_item(c, i, &k, &val); i++)
			if (!strncmp(k, "load_mod_", 9) && (!strcmp(val, "true") || !strcmp(val, "1")))
				nmods++;
		mm = ltconf_read_at(fd, "map_meta.txt", "[end_of_params]", NULL);
		if (mm && (v = ltconf_get(mm, "mg_name")))
			cdb_sanitize(v, strlen(v), mg, sizeof(mg) - 1);
		ltconf_free(mm);
		v = ltconf_get(c, "world_name");
		cdb_tsv_put(o, de->d_name, 64, 0);
		cdb_tsv_put(o, v && v[0] ? v : de->d_name, 96, 0);
		cdb_tsv_put(o, gid, 64, 0);
		cdb_tsv_put(o, g ? g->title : gid, 96, 0);
		cdb_tsv_put(o, key, 150, 0);
		cdb_tsv_put(o, g && !g->broken ? "1" : "0", 2, 0);
		{
			const struct cat_row *cr = key[0] ? cdb_catalog_find(cat, key) : NULL;

			cdb_tsv_put(o, g && !strcmp(g->type, "builtin") ? "I" : cr ? cr->cls : "?", 4, 0);
		}
		cdb_tsv_put(o, ltconf_get_bool(c, "creative_mode", 0) ? "creative" : "survival", 12, 0);
		cdb_tsv_put(o, mg[0] ? mg : (g && !strcmp(g->type, "builtin") ? "v6" : ""), 16, 0);
		snprintf(mods, sizeof(mods), "%d", nmods);
		cdb_tsv_put(o, mods, 8, 1);
		ltconf_free(c);
		close(fd);
	}
	closedir(d);
	close(wfd);
}

static void scan_downloads(FILE *o)
{
	int dfd = cdb_user_dir(".luxcdb/dl");
	DIR *d;
	struct dirent *de;

	if (dfd < 0 || !(d = cdb_fdopendir(dup(dfd)))) {
		if (dfd >= 0)
			close(dfd);
		return;
	}
	while ((de = readdir(d))) {
		size_t l = strlen(de->d_name);
		char rec[200], *buf, key[160] = "", title[120] = "", have[24], size[24] = "", rel[24] = "";
		struct stat st;

		if (l < 10 || strcmp(de->d_name + l - 9, ".zip.part") || l - 9 + 5 >= sizeof(rec))
			continue;
		snprintf(rec, sizeof(rec), "%.*s.rec", (int)(l - 9), de->d_name);
		if (fstatat(dfd, de->d_name, &st, AT_SYMLINK_NOFOLLOW) || !(buf = cdb_read_at(dfd, rec, 4096, NULL)))
			continue;
		for (char *s = buf, *e; s && *s; s = e ? e + 1 : NULL) {
			e = strchr(s, '\n');
			if (e)
				*e = 0;
			if (!strncmp(s, "key=", 4))
				cdb_strlcpy(key, s + 4, sizeof(key));
			else if (!strncmp(s, "size=", 5))
				cdb_strlcpy(size, s + 5, sizeof(size));
			else if (!strncmp(s, "release=", 8))
				cdb_strlcpy(rel, s + 8, sizeof(rel));
		}
		free(buf);
		if (!cdb_valid_key(key))
			continue;
		cdb_list_lookup(key, title, sizeof(title), NULL, NULL, 0);
		snprintf(have, sizeof(have), "%lld", (long long)st.st_size);
		cdb_tsv_put(o, key, 150, 0);
		cdb_tsv_put(o, rel, 20, 0);
		cdb_tsv_put(o, title[0] ? title : key, 96, 0);
		cdb_tsv_put(o, have, 20, 0);
		cdb_tsv_put(o, size, 20, 1);
	}
	closedir(d);
	close(dfd);
}

int cdb_scan_write(struct cdb_error *e)
{
	struct cdb_installed in;
	struct cat cat;
	char *ib = NULL, *wb = NULL, *db = NULL;
	size_t il = 0, wl = 0, dl = 0;
	FILE *io, *wo, *dlo;
	int dfd = cdb_user_dir(LUXCDB_CACHE), r = 0;

	if (dfd < 0)
		return cdb_fail(e, "io", "cache folder");
	cdb_installed_scan(&in);
	cdb_catalog_load(&cat);
	io = open_memstream(&ib, &il);
	wo = open_memstream(&wb, &wl);
	dlo = open_memstream(&db, &dl);
	if (!io || !wo || !dlo) {
		if (io) fclose(io);
		if (wo) fclose(wo);
		if (dlo) fclose(dlo);
		free(ib); free(wb); free(db);
		close(dfd);
		cdb_installed_free(&in);
		cdb_catalog_free(&cat);
		return cdb_fail(e, "memory", "scan");
	}
	fprintf(io, "%s %s\n", LUXCDB_TSV_MAGIC, IT_HEADER);
	for (int i = 0; i < in.n; i++) {
		const struct cdb_inst_item *g = &in.it[i];
		char rel[24];

		const struct cat_row *cr = g->key[0] ? cdb_catalog_find(&cat, g->key) : NULL;
		char cand[8][16], mg[160] = "", def[16];
		int nc = cdb_mapgen_candidates(g, cand, 8);
		int builtin = !strcmp(g->type, "builtin");

		snprintf(rel, sizeof(rel), "%ld", g->release);
		if (!builtin) {	/* the default first, then the other candidates */
			cdb_mapgen_default(g, cr ? cr->mapgen : "", def, sizeof(def));
			cdb_strlcpy(mg, def, sizeof(mg));
			for (int k = 0; k < nc; k++)
				if (strcmp(cand[k], def) && strlen(mg) + strlen(cand[k]) + 2 < sizeof(mg)) {
					strcat(mg, ",");
					strcat(mg, cand[k]);
				}
		}
		cdb_tsv_put(io, g->type, 12, 0);
		cdb_tsv_put(io, g->key, 150, 0);
		cdb_tsv_put(io, g->folder, 64, 0);
		cdb_tsv_put(io, g->title, 96, 0);
		cdb_tsv_put(io, g->release ? rel : "", 20, 0);
		cdb_tsv_put(io, g->fixes, 48, 0);
		cdb_tsv_put(io, g->broken ? "1" : "0", 2, 0);
		cdb_tsv_put(io, g->gameid, 64, 0);
		cdb_tsv_put(io, builtin ? "I" : cr ? cr->cls : "?", 4, 0);
		cdb_tsv_put(io, mg, 150, 0);
		cdb_tsv_put(io, g->force_creative == 1 ? "creative" : g->force_creative == 0 && g->force_damage != 0 ? "survival" :
			    "both", 10, 1);
	}
	fprintf(wo, "%s %s\n", LUXCDB_TSV_MAGIC, WT_HEADER);
	scan_worlds(wo, &in, &cat);
	fprintf(dlo, "%s %s\n", LUXCDB_TSV_MAGIC, DT_HEADER);
	scan_downloads(dlo);
	fclose(io);
	fclose(wo);
	fclose(dlo);
	r |= write_mem(dfd, "installed.tsv", ib, il);
	r |= write_mem(dfd, "worlds.tsv", wb, wl);
	r |= write_mem(dfd, "downloads.tsv", db, dl);
	close(dfd);
	cdb_installed_free(&in);
	cdb_catalog_free(&cat);
	return r ? cdb_fail(e, "io", "cannot write the scan") : 0;
}
