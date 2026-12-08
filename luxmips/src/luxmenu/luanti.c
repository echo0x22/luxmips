/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMenu: Luanti content, the data side. luxcdb (luxmips/src/luxcdb) does the network and the
 * installs; this file reads its TSV, state and done files, writes job files and starts
 * "luxcdb serve" when there is work (DESIGN-content.md 6 and 8.1). */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "lm.h"
#include "i18n.h"
#include "luanti.h"
#include "../luxcdb/luxcdb_proto.h"

#define LUXANTI_BIN "/usr/local/bin/luxanti"
#define LUXANTI_GAMES "/usr/share/games/luxanti/games"	/* the built-in games (luxcdb's LUXANTI_SHARE) */
#define CACHE LUXCDB_USER "/" LUXCDB_CACHE

struct lx_game *lx_games;
int lx_n_games;
struct lx_inst lx_inst[LX_MAX_INST];
int lx_n_inst;
struct lx_world lx_worlds[LX_MAX_WORLDS];
int lx_n_worlds;
struct lx_dl lx_dls[LX_MAX_DL];
int lx_n_dls;
struct lx_state lx_st;

int lx_available(void)
{
	return access(sys_path(LUXANTI_BIN), X_OK) == 0;
}

int lx_store_available(void)
{
	return lx_available() && access(sys_path(LUXCDB_BIN), X_OK) == 0;
}

/* one TSV file: calls row() for every data line with its fields (at most max) */
static int read_tsv(const char *name, int max, void (*row)(char **f, int n, void *ctx), void *ctx)
{
	char path[300], *line = NULL;
	size_t cap = 0;
	FILE *f;
	int rows = 0;

	snprintf(path, sizeof(path), "%s/%s", CACHE, name);
	if (!(f = fopen(sys_path(path), "r")))
		return -1;
	if (getline(&line, &cap, f) < 0 || strncmp(line, LUXCDB_TSV_MAGIC, strlen(LUXCDB_TSV_MAGIC))) {
		free(line);
		fclose(f);
		return -1;
	}
	while (getline(&line, &cap, f) > 0) {
		char *fl[24], *p = line;
		int n = 0;

		line[strcspn(line, "\r\n")] = 0;
		while (n < max && n < 24) {
			char *t = strchr(p, '\t');

			fl[n++] = p;
			if (!t)
				break;
			*t = 0;
			p = t + 1;
		}
		while (n < max)
			fl[n++] = "";
		row(fl, n, ctx);
		rows++;
	}
	free(line);
	fclose(f);
	return rows;
}

#define CP(dst, src) snprintf((dst), sizeof(dst), "%s", (src))

static void inst_row(char **f, int n, void *ctx)
{
	struct lx_inst *g;

	(void)n; (void)ctx;
	if (lx_n_inst >= LX_MAX_INST)
		return;
	g = &lx_inst[lx_n_inst++];
	memset(g, 0, sizeof(*g));
	CP(g->type, f[IT_TYPE]); CP(g->key, f[IT_KEY]); CP(g->folder, f[IT_FOLDER]); CP(g->title, f[IT_TITLE]);
	CP(g->gameid, f[IT_GAMEID]); CP(g->cls, f[IT_CLASS]); CP(g->mapgens, f[IT_MAPGENS]); CP(g->modes, f[IT_MODES]);
	CP(g->fixes, f[IT_FIXES]);
	g->release = atol(f[IT_RELEASE]);
	g->broken = atoi(f[IT_BROKEN]);
}

static void world_row(char **f, int n, void *ctx)
{
	struct lx_world *w;

	(void)n; (void)ctx;
	if (lx_n_worlds >= LX_MAX_WORLDS || !f[WT_FOLDER][0])
		return;
	w = &lx_worlds[lx_n_worlds++];
	memset(w, 0, sizeof(*w));
	CP(w->folder, f[WT_FOLDER]); CP(w->name, f[WT_NAME]); CP(w->gameid, f[WT_GAMEID]);
	CP(w->game_title, f[WT_GAMETITLE]); CP(w->game_key, f[WT_GAMEKEY]); CP(w->cls, f[WT_CLASS]);
	CP(w->mode, f[WT_MODE]); CP(w->mapgen, f[WT_MAPGEN]);
	w->present = atoi(f[WT_PRESENT]);
	w->mods = atoi(f[WT_MODS]);
}

static void dl_row(char **f, int n, void *ctx)
{
	struct lx_dl *d;

	(void)n; (void)ctx;
	if (lx_n_dls >= LX_MAX_DL)
		return;
	d = &lx_dls[lx_n_dls++];
	CP(d->key, f[DT_KEY]); CP(d->title, f[DT_TITLE]);
	d->release = atol(f[DT_RELEASE]);
	d->have = atoll(f[DT_HAVE]);
	d->size = atoll(f[DT_SIZE]);
}

/* "key = value" of a small settings file (world.mt, game.conf) */
static void conf_value(const char *path, const char *key, char *out, size_t cap)
{
	char line[256];
	size_t kl = strlen(key);
	FILE *f = fopen(sys_path(path), "r");

	while (f && fgets(line, sizeof(line), f)) {
		char *v = line + kl;

		if (strncmp(line, key, kl) || (*v != ' ' && *v != '='))
			continue;
		v += strspn(v, " =");
		v[strcspn(v, "\r\n")] = 0;
		snprintf(out, cap, "%s", v);
	}
	if (f)
		fclose(f);
}

/* luxcdb writes installed.tsv and worlds.tsv (serve, installs, world new/rename/delete). A world
 * luxanti-run made, a game copied by hand, or the first start after installing leaves them missing
 * or older than the folders: then one "luxcdb scan" (it stats and reads small files). Not again for
 * the same folder times (a clock that went back), and 30 s after a failed one. */
static void refresh_local(void)
{
	static time_t seen_games = -1, seen_worlds = -1;
	static uint32_t last_fail;
	const char *args[] = { "scan", NULL };
	struct stat ti, tw, g, w;
	int have = !stat(sys_path(CACHE "/installed.tsv"), &ti) && !stat(sys_path(CACHE "/worlds.tsv"), &tw);
	time_t gm = stat(sys_path(LUXCDB_USER "/games"), &g) ? 0 : g.st_mtime;
	time_t wm = stat(sys_path(LUXCDB_USER "/worlds"), &w) ? 0 : w.st_mtime;

	if (have && ((gm <= ti.st_mtime && wm <= tw.st_mtime) || (gm == seen_games && wm == seen_worlds)))
		return;
	if (!lx_store_available() || (last_fail && now_ms() - last_fail < 30000))
		return;
	if (lx_run(args, NULL, 0)) {
		last_fail = now_ms() | 1;
		return;
	}
	last_fail = 0;
	seen_games = gm;
	seen_worlds = wm;
}

/* without luxcdb's files: the built-in games and the world folders as they are */
static void local_fallback(int inst, int worlds)
{
	const char *dirs[2] = { LUXANTI_GAMES, LUXCDB_USER "/worlds" };

	for (int k = 0; k < 2; k++) {
		DIR *d;
		struct dirent *de;

		if (!(k ? worlds : inst) || !(d = opendir(sys_path(dirs[k]))))
			continue;
		while ((de = readdir(d))) {
			char path[400], v[96] = "";

			if (de->d_name[0] == '.' || strlen(de->d_name) >= 64)
				continue;
			snprintf(path, sizeof(path), "%s/%s/%s", dirs[k], de->d_name, k ? "world.mt" : "game.conf");
			if (access(sys_path(path), R_OK))
				continue;
			if (!k && lx_n_inst < LX_MAX_INST) {
				struct lx_inst *g = &lx_inst[lx_n_inst++];

				memset(g, 0, sizeof(*g));
				CP(g->type, "builtin"); CP(g->folder, de->d_name); CP(g->gameid, de->d_name);
				CP(g->cls, "I"); CP(g->modes, "both");
				conf_value(path, "title", v, sizeof(v));
				CP(g->title, v[0] ? v : de->d_name);
			} else if (k && lx_n_worlds < LX_MAX_WORLDS) {
				struct lx_world *wd = &lx_worlds[lx_n_worlds++];

				memset(wd, 0, sizeof(*wd));
				CP(wd->folder, de->d_name);
				conf_value(path, "world_name", v, sizeof(v));
				CP(wd->name, v[0] ? v : de->d_name);
				v[0] = 0;
				conf_value(path, "gameid", v, sizeof(v));
				CP(wd->gameid, v);
				CP(wd->game_title, v);
				wd->present = 1;
			}
		}
		closedir(d);
	}
}

void lx_load_local(void)
{
	int ri, rw;

	refresh_local();
	lx_n_inst = lx_n_worlds = lx_n_dls = 0;
	ri = read_tsv("installed.tsv", IT_NCOL, inst_row, NULL);
	rw = read_tsv("worlds.tsv", WT_NCOL, world_row, NULL);
	read_tsv("downloads.tsv", DT_NCOL, dl_row, NULL);
	if (ri < 0 || rw < 0)
		local_fallback(ri < 0, rw < 0);
}

static void game_row(char **f, int n, void *ctx)
{
	struct lx_game *g;

	(void)n; (void)ctx;
	if (lx_n_games >= LX_MAX_GAMES || !f[GT_KEY][0])
		return;
	g = &lx_games[lx_n_games++];
	memset(g, 0, sizeof(*g));
	CP(g->key, f[GT_KEY]); CP(g->title, f[GT_TITLE]); CP(g->author, f[GT_AUTHOR]); CP(g->desc, f[GT_DESC]);
	CP(g->cls, f[GT_CLASS]); CP(g->delta, f[GT_DELTA]); CP(g->zip, f[GT_ZIP]); CP(g->mapgen, f[GT_MAPGEN]);
	CP(g->fixes, f[GT_FIXES]); CP(g->flags, f[GT_FLAGS]); CP(g->note, f[GT_NOTE]);
	g->live = atol(f[GT_LIVE]);
	g->pin = atol(f[GT_PIN]);
	g->installed = atol(f[GT_INSTALLED]);
	g->thumb = atoi(f[GT_THUMB]);
}

int lx_load_games(void)
{
	if (!lx_games && !(lx_games = calloc(LX_MAX_GAMES, sizeof(*lx_games))))
		return -1;
	lx_n_games = 0;
	return read_tsv("games.tsv", GT_NCOL, game_row, NULL) < 0 ? -1 : 0;
}

void lx_free_games(void)
{
	free(lx_games);
	lx_games = NULL;
	lx_n_games = 0;
}

long lx_list_age(void)
{
	struct stat st;

	if (stat(sys_path(CACHE "/games.tsv"), &st))
		return -1;
	return (long)(time(NULL) - st.st_mtime);
}

const struct lx_inst *lx_installed(const char *key)
{
	for (int i = 0; i < lx_n_inst; i++)
		if (!strcmp(lx_inst[i].type, "game") && !strcmp(lx_inst[i].key, key))
			return &lx_inst[i];
	return NULL;
}

/* ---------------------------------------------------------------- jobs and the serve process */
static int serve_alive(void)
{
	char buf[32] = "";
	FILE *f = fopen(sys_path(LUXCDB_RUN "/pid"), "r");
	int pid = 0;

	if (f) {
		if (fgets(buf, sizeof(buf), f))
			pid = atoi(buf);
		fclose(f);
	}
	return pid > 0 && !kill(pid, 0);
}

static void spawn_serve(void)
{
	static uint32_t last;
	uint32_t now = now_ms();
	pid_t pid;

	if (serve_alive() || (last && now - last < 2000))
		return;
	last = now;
	pid = fork();
	if (pid < 0)
		return;
	if (!pid) {	/* (luxcdb --detach forks again and this child ends at once) */
		int nul = open("/dev/null", O_RDWR);

		setsid();
		if (nul >= 0) {
			dup2(nul, 0);
			dup2(nul, 1);
			dup2(nul, 2);
		}
		execl(sys_path(LUXCDB_BIN), "luxcdb", "serve", "--detach", (char *)NULL);
		_exit(127);
	}
	for (int i = 0; i < 200; i++) {	/* at most 2 s */
		if (waitpid(pid, NULL, WNOHANG) != 0)
			return;
		usleep(10000);
	}
}

const char *lx_queue(const char *op, const char *key, const char *extra)
{
	static char name[96];
	static unsigned seq;
	char dir[200], tmp[300], path[300], body[1024];
	struct timespec ts;
	FILE *f;

	snprintf(dir, sizeof(dir), "%s", sys_path(LUXCDB_RUN "/queue"));
	mkdir(sys_path(LUXCDB_RUN), 0755);
	mkdir(dir, 0755);
	clock_gettime(CLOCK_REALTIME, &ts);
	snprintf(name, sizeof(name), "%d-%013llu-%05u.job",
		 (!strcmp(op, "install") || !strcmp(op, "update") || !strcmp(op, "remove") || !strcmp(op, "gc"))
			 ? LUXCDB_PRIO_BG : LUXCDB_PRIO_UI,
		 (unsigned long long)ts.tv_sec * 1000 + (unsigned long long)ts.tv_nsec / 1000000,
		 (unsigned)(getpid() * 31u + ++seq) % 100000u);
	snprintf(body, sizeof(body), "op=%s\n%s%s%s%s", op, key ? "key=" : "", key ? key : "", key ? "\n" : "",
		 extra ? extra : "");
	snprintf(tmp, sizeof(tmp), "%s/.%s.tmp", dir, name);
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	if (!(f = fopen(tmp, "w")))
		return NULL;
	fputs(body, f);
	if (fclose(f) || rename(tmp, path)) {
		unlink(tmp);
		return NULL;
	}
	spawn_serve();
	return name;
}

int lx_done(const char *job, char *code, size_t ccap, char *text, size_t tcap)
{
	char path[300], buf[300] = "";
	FILE *f;

	snprintf(path, sizeof(path), "%s/%s", LUXCDB_RUN "/done", job);
	if (!(f = fopen(sys_path(path), "r"))) {
		/* no done file and the job is not queued any more and nothing serves it: it stopped */
		return 0;
	}
	if (!fgets(buf, sizeof(buf), f))
		buf[0] = 0;
	fclose(f);
	unlink(sys_path(path));
	buf[strcspn(buf, "\r\n")] = 0;
	if (!strcmp(buf, "ok"))
		return 1;
	if (code && ccap)
		code[0] = 0;
	if (text && tcap)
		text[0] = 0;
	if (!strncmp(buf, "err ", 4)) {
		char *sp = strchr(buf + 4, ' ');

		if (sp)
			*sp++ = 0;
		if (code)
			snprintf(code, ccap, "%s", buf + 4);
		if (text && sp)
			snprintf(text, tcap, "%s", sp);
	}
	return -1;
}

/* the state file (running: a serve is alive and works on a job) */
void lx_read_state(void)
{
	char line[256];
	FILE *f = fopen(sys_path(LUXCDB_RUN "/state"), "r");

	memset(&lx_st, 0, sizeof(lx_st));
	if (!f)
		return;
	while (fgets(line, sizeof(line), f)) {
		char *eq = strchr(line, '=');

		if (!eq)
			continue;
		*eq++ = 0;
		eq[strcspn(eq, "\r\n")] = 0;
		if (!strcmp(line, "pid")) lx_st.pid = atoi(eq);
		else if (!strcmp(line, "job")) CP(lx_st.job, eq);
		else if (!strcmp(line, "op")) CP(lx_st.op, eq);
		else if (!strcmp(line, "key")) CP(lx_st.key, eq);
		else if (!strcmp(line, "title")) CP(lx_st.title, eq);
		else if (!strcmp(line, "phase")) CP(lx_st.phase, eq);
		else if (!strcmp(line, "paused")) CP(lx_st.paused, eq);
		else if (!strcmp(line, "done")) lx_st.done = atoll(eq);
		else if (!strcmp(line, "total")) lx_st.total = atoll(eq);
		else if (!strcmp(line, "rate")) lx_st.rate = atoll(eq);
		else if (!strcmp(line, "eta")) lx_st.eta = atoll(eq);
		else if (!strcmp(line, "queued")) lx_st.queued = atoi(eq);
	}
	fclose(f);
	lx_st.running = lx_st.job[0] && strcmp(lx_st.phase, "idle") && lx_st.pid > 0 && !kill(lx_st.pid, 0);
}

int lx_queue_count(void)
{
	DIR *d = opendir(sys_path(LUXCDB_RUN "/queue"));
	struct dirent *de;
	int n = 0;

	while (d && (de = readdir(d))) {
		size_t l = strlen(de->d_name);

		n += l > 4 && !strcmp(de->d_name + l - 4, ".job");
	}
	if (d)
		closedir(d);
	return n;
}

void lx_keep_serving(void)	/* LuxMenu is back in front with work queued: serve again */
{
	if (lx_queue_count() > 0)
		spawn_serve();
}

int lx_run(const char *const *args, char *out, size_t cap)
{
	const char *argv[12];
	int n = 0;

	argv[n++] = sys_path(LUXCDB_BIN);
	while (*args && n < 11)
		argv[n++] = *args++;
	argv[n] = NULL;
	return sys_run(argv, out, cap);
}

/* ---------------------------------------------------------------- thumbnails */
#define RING 16
static struct sprite spr_ring[RING];
static int spr_k;
static void *map;
static size_t map_len;
static char thumb_key[96];
static uint32_t thumb_t0;
static int thumb_asked, thumb_bad;	/* bad: the file is there but not a thumbnail */

static int thumb_path(const char *key, char *path, size_t cap)
{
	const char *sl = strchr(key, '/');

	if (!sl)
		return -1;
	snprintf(path, cap, "%s/thumb/%.*s__%s.argb", CACHE, (int)(sl - key), key, sl + 1);
	return 0;
}

void lx_thumb_drop(void)
{
	if (map)
		munmap(map, map_len);
	map = NULL;
	map_len = 0;
}

static const struct sprite *thumb_map(const char *key)
{
	char path[300];
	struct stat st;
	unsigned char *m;
	unsigned w, h;
	int fd;

	if (thumb_path(key, path, sizeof(path)))
		return NULL;
	if ((fd = open(sys_path(path), O_RDONLY | O_CLOEXEC)) < 0)
		return NULL;
	if (fstat(fd, &st) || st.st_size < 16 || st.st_size > 2 * 1024 * 1024) {
		close(fd);
		return NULL;
	}
	m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (m == MAP_FAILED)
		return NULL;
	w = (unsigned)m[4] | (unsigned)m[5] << 8 | (unsigned)m[6] << 16 | (unsigned)m[7] << 24;
	h = (unsigned)m[8] | (unsigned)m[9] << 8 | (unsigned)m[10] << 16 | (unsigned)m[11] << 24;
	if (memcmp(m, LUXCDB_ARGB_MAGIC, 4) || !w || !h || w > 400 || h > 300 || (size_t)st.st_size != 16 + (size_t)w * h * 4) {
		munmap(m, (size_t)st.st_size);
		return NULL;
	}
	map = m;
	map_len = (size_t)st.st_size;
	spr_k = (spr_k + 1) % RING;	/* a new sprite pointer: the frame diff sees a new picture */
	spr_ring[spr_k] = (struct sprite){ (int)w, (int)h, 0, 0, (int)w, (const uint32_t *)(m + 16) };
	return &spr_ring[spr_k];
}

const struct sprite *lx_thumb(const char *key, uint32_t now)
{
	if (strcmp(key, thumb_key)) {
		lx_thumb_drop();
		snprintf(thumb_key, sizeof(thumb_key), "%s", key);
		thumb_t0 = now;
		thumb_asked = thumb_bad = 0;
	}
	if (map)
		return &spr_ring[spr_k];
	if (thumb_map(key))
		return &spr_ring[spr_k];
	if (thumb_asked) {
		char path[300];

		thumb_bad = !thumb_path(key, path, sizeof(path)) && !access(sys_path(path), F_OK);
	}
	if (!thumb_asked && now - thumb_t0 >= 300) {	/* at rest on this row: ask for it */
		thumb_asked = 1;
		lx_queue("thumb", key, NULL);
	}
	return NULL;
}

int lx_thumb_due(uint32_t now)
{
	char path[300];

	if (!thumb_key[0] || map || thumb_bad || thumb_path(thumb_key, path, sizeof(path)))
		return 0;
	if (!thumb_asked)
		return now - thumb_t0 >= 300;
	return !access(sys_path(path), F_OK);
}

/* ---------------------------------------------------------------- messages */
/* one short plain line per code (DESIGN-content.md 11.4); op: the job's operation */
const char *lx_err_text(const char *op, const char *code, const char *text)
{
	static char buf[200];
	const char *n;

	if (!strcmp(code, "net") || !strcmp(code, "stall")) return I("lua.err.net");
	if (!strcmp(code, "clock")) return I("lua.err.clock");
	if (!strcmp(code, "tls")) return I("lua.err.tls");
	if (!strcmp(code, "nohash")) return I("lua.err.nohash");
	if (!strcmp(code, "hash") || !strcmp(code, "restart") || !strcmp(code, "416")) return I("lua.err.hash");
	if (!strcmp(code, "memory")) return I("lua.err.memory");
	if (!strcmp(code, "zip")) return I("lua.err.zip");
	if (!strcmp(code, "toolarge")) return I("lua.err.toolarge");
	if (!strcmp(code, "conflict")) return I("lua.err.conflict");
	if (!strcmp(code, "busy")) return I("lua.err.busy");
	if (!strcmp(code, "unfit")) return I("lua.err.unfit");
	if (!strcmp(code, "broken")) return I("lua.err.broken");
	if (!strcmp(code, "cancelled") || !strcmp(code, "stopped")) return I("lua.err.cancelled");
	if (!strcmp(code, "paused")) return I("lua.err.paused");
	if (!strcmp(code, "json")) return I("lua.err.json");
	if (!strcmp(code, "io")) return I("lua.err.io");
	if (!strcmp(code, "internal")) return I("lua.err.internal");
	if (!strcmp(code, "http")) {	/* luxcdb's text: "server answered N" (or a range problem) */
		long st = (n = strstr(text ? text : "", "answered ")) ? atol(n + 9) : 0;

		return st == 429 || st >= 500 ? I("lua.err.http_busy") : I("lua.err.http");
	}
	if (!strcmp(code, "404")) {
		if (op && !strcmp(op, "remove")) return I("lua.err.404_remove");
		if (op && !strcmp(op, "list")) return I("lua.err.404_list");
		return I("lua.err.404");
	}
	if (!strcmp(code, "space") || !strcmp(code, "type") || !strcmp(code, "exists")) {
		snprintf(buf, sizeof(buf), "%s", text && text[0] ? text : code);
		return buf;
	}
	return I("lua.err.other");
}
