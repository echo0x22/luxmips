/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMenu: Games > Luanti (worlds, New world…, the card's buttons) and the store for Luanti games
 * from ContentDB (luxmips/src/luxanti/DESIGN-content.md, section 11). Drawn in the Games hub's own
 * geometry: rail x 96-294, list x 336-810 (7 rows of 58 px), card x 856-1216. Only keys LuxMenu
 * already routes: arrows, OK (held 2 s to confirm), BACK, PLAY (find / refresh), MENU. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lm.h"
#include "i18n.h"
#include "games.h"
#include "luanti.h"

#define HOLD_MS 2000
#define CARD_X 856
#define CARD_W 360
#define FIT_W (1272 - CARD_X)	/* a card line may run past the card (as long English ones do), not off screen */

enum { V_NONE, V_STORE, V_DETAILS };
enum { S_REC, S_MORE, S_BIG, S_INST, S_DL, S_COUNT };
enum { E_NONE, E_FIND, E_WORLD_NAME, E_RENAME };
/* card buttons */
enum { B_PLAY, B_INSTALL, B_UPDATE, B_NEWEST, B_DETAILS, B_REMOVE, B_PAUSE, B_RESUME, B_CANCEL, B_RETRY, B_OPEN,
       B_NEW, B_RENAME, B_DELETE, B_COUNT };
/* (catalog keys: draw them through I()) */
static const char *const btn_label[B_COUNT] = { "lua.btn.play", "lua.btn.install", "lua.btn.update", "lua.btn.newest",
	"lua.btn.details", "lua.btn.remove", "lua.btn.pause", "lua.btn.resume", "lua.btn.cancel", "lua.btn.retry",
	"lua.btn.open", "lua.btn.new", "lua.btn.rename", "lua.btn.delete" };

static int view, sec, st_in, st_row[S_COUNT], st_btn, details_scroll;
static int card_focus, card_btn, box, box_row, box_game, box_mode, box_map;
static char box_name[96], filter[129], details_key[96], rename_folder[64];
static int edit_for;
static int hold_on, hold_fired;
static uint32_t hold_t0;
static int list_loaded;
static char list_job[96];
static int list_busy;

/* jobs LuxMenu waits for */
struct tracked {
	char job[96], op[16], key[96], title[96];
};
static struct tracked jobs[16];
static int n_jobs;
/* recent failures, for Downloads */
struct failed {
	char key[96], title[96], code[24], text[120];
	long release;
};
static struct failed fails[8];
static int n_fails;

/* ---------------------------------------------------------------- helpers */
static uint32_t cls_col(const char *c)
{
	switch (c[0]) {
	case 'A': return C_OK;
	case 'B': return C_AMBER;
	case 'C': case 'X': return C_WARN;
	case 'I': return C_LUX;
	default: return C_MUTE;
	}
}

static const char *cls_word(const char *c)
{
	switch (c[0]) {
	case 'A': return I("lua.cls.fits");
	case 'B': return I("lua.cls.tight");
	case 'C': return I("lua.cls.big");
	case 'X': return I("lua.cls.broken");
	case 'I': return I("lua.cls.builtin");
	default: return I("lua.cls.untested");
	}
}

/* luxcdb's phase of a job (downloading, verifying, ...) in words; an unknown one as it is */
static const char *phase_word(const char *ph)
{
	static const char *const known[] = { "downloading", "verifying", "unpacking", "fixing", "waiting", "resolving",
					     "syncing", "installing", "queued", "done", "failed" };
	char key[32];

	for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++)
		if (!strcmp(ph, known[i])) {
			const char *s;

			snprintf(key, sizeof(key), "lua.ph.%s", known[i]);
			s = I(key);
			return s == key ? known[i] : s;	/* (no catalog: I() hands back the key buffer) */
		}
	return ph;
}

/* lower-case for ASCII and Cyrillic (UTF-8), as the Games hub's find */
static unsigned fold(const unsigned char **p)
{
	unsigned c = *(*p)++;

	if (c >= 'A' && c <= 'Z')
		return c + 32;
	if ((c == 0xd0 || c == 0xd1) && (**p & 0xc0) == 0x80) {
		c = ((c & 31) << 6) | (*(*p)++ & 63);
		if (c >= 0x410 && c <= 0x42f)
			c += 32;
		if (c == 0x401)
			c = 0x451;
	}
	return c;
}

static int contains(const char *hay, const char *needle)
{
	if (!needle[0])
		return 1;
	for (; *hay; hay++) {
		const unsigned char *p = (const unsigned char *)hay, *q = (const unsigned char *)needle;

		while (*p && *q && fold(&p) == fold(&q))
			if (!*q)
				return 1;
	}
	return 0;
}

/* word wrap into at most max lines of maxw px */
static int wrap(int fn, const char *s, int maxw, char out[][160], int max)
{
	int n = 0;

	while (*s && n < max) {
		char line[160] = "";
		const char *start = s, *last_sp = NULL, *p = s;
		size_t len;

		while (*p == ' ')
			p++;
		start = p;
		for (; *p && *p != '\n';) {	/* whole UTF-8 characters: a line without spaces (CJK) breaks between them */
			const char *q = p + 1;
			size_t l;

			while ((*q & 0xc0) == 0x80)
				q++;
			l = (size_t)(q - start);
			if (l >= sizeof(line))
				break;
			memcpy(line, start, l);
			line[l] = 0;
			if (t_width(fn, line, 0) > maxw)
				break;
			if (*p == ' ')
				last_sp = p;
			p = q;
		}
		if (*p && *p != '\n' && last_sp)
			p = last_sp;
		len = (size_t)(p - start) < sizeof(line) - 1 ? (size_t)(p - start) : sizeof(line) - 1;
		memcpy(out[n], start, len);
		out[n][len] = 0;
		if (n == max - 1 && *p && *p != '\n') {	/* the last line: an ellipsis */
			char tmp[160];

			snprintf(tmp, sizeof(tmp), "%s\xe2\x80\xa6", out[n]);
			t_fit(fn, tmp, 0, maxw, out[n], 160);
		}
		n++;
		s = *p == '\n' || *p == ' ' ? p + 1 : p;
	}
	return n;
}

static void btn(int x0, int y, int w, const char *label, int on, int enabled, int hold)
{
	int f = hold && hold_on ? (int)((now_ms() - hold_t0) * 4096 / HOLD_MS) : 0;

	if (f > 4096)
		f = 4096;
	g_rrect(x0, y - 26, x0 + w, y + 10, 8, 0, on ? 0x2a2418 : 0x101218, on ? 245 : 200);
	g_rrect(x0, y - 26, x0 + w, y + 10, 8, F(1.5), on ? C_LUX : C_LINE, 255);
	char fit[160];

	t_fit(on ? FN_S22B : FN_S22, label, 0, w - 28 - (hold ? 24 : 0), fit, sizeof(fit));
	g_text(on ? FN_S22B : FN_S22, x0 + 14, y, fit, !enabled ? C_MUTE : on ? C_INK : C_DIM, 255, 0);
	if (hold) {	/* the 2 s ring */
		g_ring((x0 + w - 18) * 16, (y - 8) * 16, F(9), F(1.4), on ? C_DIM : C_MUTE, 255);
		if (on && hold_on)
			g_arc((x0 + w - 18) * 16, (y - 8) * 16, F(9), F(2.4), f, C_LUX, 255);
	}
}

static void fmt_mb(long long b, char *o, size_t cap)
{
	if (b >= 10 * 1024 * 1024)
		snprintf(o, cap, "%lld MB", b >> 20);
	else
		snprintf(o, cap, "%lld.%lld MB", b >> 20, ((b & 0xFFFFF) * 10) >> 20);
}

static struct lx_game *game_by_key(const char *key)
{
	for (int i = 0; i < lx_n_games; i++)
		if (!strcmp(lx_games[i].key, key))
			return &lx_games[i];
	return NULL;
}

static const struct tracked *job_for(const char *key, const char *op)
{
	for (int i = 0; i < n_jobs; i++)
		if (!strcmp(jobs[i].key, key) && (!op || !strcmp(jobs[i].op, op)))
			return &jobs[i];
	return NULL;
}

static void track(const char *job, const char *op, const char *key, const char *title)
{
	if (!job || n_jobs >= 16)
		return;
	snprintf(jobs[n_jobs].job, sizeof(jobs[0].job), "%s", job);
	snprintf(jobs[n_jobs].op, sizeof(jobs[0].op), "%s", op);
	snprintf(jobs[n_jobs].key, sizeof(jobs[0].key), "%s", key ? key : "");
	snprintf(jobs[n_jobs].title, sizeof(jobs[0].title), "%s", title ? title : "");
	n_jobs++;
}

static void untrack(int i)
{
	memmove(&jobs[i], &jobs[i + 1], (size_t)(n_jobs - i - 1) * sizeof(jobs[0]));
	n_jobs--;
}

static void add_fail(const char *key, const char *title, long rel, const char *code, const char *text)
{
	for (int i = 0; i < n_fails; i++)
		if (!strcmp(fails[i].key, key)) {
			memmove(&fails[i], &fails[i + 1], (size_t)(n_fails - i - 1) * sizeof(fails[0]));
			n_fails--;
			break;
		}
	if (n_fails == 8)
		memmove(&fails[0], &fails[1], 7 * sizeof(fails[0])), n_fails--;
	snprintf(fails[n_fails].key, sizeof(fails[0].key), "%s", key);
	snprintf(fails[n_fails].title, sizeof(fails[0].title), "%s", title);
	snprintf(fails[n_fails].code, sizeof(fails[0].code), "%s", code);
	snprintf(fails[n_fails].text, sizeof(fails[0].text), "%s", text);
	fails[n_fails].release = rel;
	n_fails++;
}

static void drop_fail(const char *key)
{
	for (int i = 0; i < n_fails; i++)
		if (!strcmp(fails[i].key, key)) {
			memmove(&fails[i], &fails[i + 1], (size_t)(n_fails - i - 1) * sizeof(fails[0]));
			n_fails--;
			return;
		}
}

/* ---------------------------------------------------------------- the store's rows */
struct row {
	int kind;	/* 0 a game of the list, 1 an installed game not in the list, 2 a download */
	int gi;		/* lx_games index, lx_inst index or download slot */
};
static struct row rows[LX_MAX_GAMES + LX_MAX_INST];

/* the downloads section: 0 running job, then queued/tracked installs, partial downloads, failures */
struct dlrow {
	char key[96], title[96], what[48], code[24];
	long release;
	int kind;	/* 0 running, 1 queued, 2 partial, 3 failed */
	int pct;
};
static struct dlrow dlrows[48];

static int build_dl(void)
{
	int n = 0;

	if (lx_st.running && (!strcmp(lx_st.op, "install") || !strcmp(lx_st.op, "update"))) {
		struct dlrow *d = &dlrows[n++];

		memset(d, 0, sizeof(*d));
		snprintf(d->key, sizeof(d->key), "%s", lx_st.key);
		snprintf(d->title, sizeof(d->title), "%s", lx_st.title);
		d->pct = lx_st.total > 0 ? (int)(lx_st.done * 100 / lx_st.total) : -1;
		snprintf(d->what, sizeof(d->what), "%s", lx_st.paused[0] ? I("lua.st.waiting") : phase_word(lx_st.phase));
	}
	for (int i = 0; i < n_jobs && n < 48; i++) {
		if (strcmp(jobs[i].op, "install") && strcmp(jobs[i].op, "update"))
			continue;
		if (lx_st.running && !strcmp(jobs[i].key, lx_st.key))
			continue;
		memset(&dlrows[n], 0, sizeof(dlrows[n]));
		snprintf(dlrows[n].key, sizeof(dlrows[n].key), "%s", jobs[i].key);
		snprintf(dlrows[n].title, sizeof(dlrows[n].title), "%s", jobs[i].title);
		snprintf(dlrows[n].what, sizeof(dlrows[n].what), "%s", I("lua.st.queued"));
		dlrows[n].kind = 1;
		dlrows[n].pct = -1;
		n++;
	}
	for (int i = 0; i < lx_n_dls && n < 48; i++) {
		int dup = 0;

		for (int k = 0; k < n; k++)
			dup |= !strcmp(dlrows[k].key, lx_dls[i].key);
		if (dup)
			continue;
		memset(&dlrows[n], 0, sizeof(dlrows[n]));
		snprintf(dlrows[n].key, sizeof(dlrows[n].key), "%s", lx_dls[i].key);
		snprintf(dlrows[n].title, sizeof(dlrows[n].title), "%s", lx_dls[i].title);
		snprintf(dlrows[n].what, sizeof(dlrows[n].what), "%s", I("lua.err.paused"));
		dlrows[n].kind = 2;
		dlrows[n].release = lx_dls[i].release;
		dlrows[n].pct = lx_dls[i].size > 0 ? (int)(lx_dls[i].have * 100 / lx_dls[i].size) : -1;
		n++;
	}
	for (int i = n_fails - 1; i >= 0 && n < 48; i--) {
		int dup = 0;

		for (int k = 0; k < n; k++)
			dup |= !strcmp(dlrows[k].key, fails[i].key);
		if (dup)
			continue;
		memset(&dlrows[n], 0, sizeof(dlrows[n]));
		snprintf(dlrows[n].key, sizeof(dlrows[n].key), "%s", fails[i].key);
		snprintf(dlrows[n].title, sizeof(dlrows[n].title), "%s", fails[i].title);
		snprintf(dlrows[n].what, sizeof(dlrows[n].what), "%s", lx_err_text("install", fails[i].code, fails[i].text));
		snprintf(dlrows[n].code, sizeof(dlrows[n].code), "%s", fails[i].code);
		dlrows[n].kind = 3;
		dlrows[n].release = fails[i].release;
		dlrows[n].pct = -1;
		n++;
	}
	return n;
}

static int in_section(const struct lx_game *g, int s)
{
	const char *c = g->cls;

	if (filter[0] && !contains(g->title, filter) && !contains(g->author, filter) && !contains(g->desc, filter))
		return 0;
	switch (s) {
	case S_REC: return c[0] == 'A';
	case S_MORE: return c[0] == 'B' || c[0] == '?';
	case S_BIG: return c[0] == 'C' || c[0] == 'X';
	case S_INST: return c[0] == 'I' || lx_installed(g->key) != NULL;
	default: return 0;
	}
}

static int build_rows(int s)
{
	int n = 0;

	if (s == S_DL)
		return build_dl();
	for (int i = 0; i < lx_n_games; i++)
		if (in_section(&lx_games[i], s))
			rows[n++] = (struct row){ 0, i };
	if (s == S_INST)	/* downloaded games that the list does not have (any more) */
		for (int i = 0; i < lx_n_inst; i++)
			if (!strcmp(lx_inst[i].type, "game") && (!lx_inst[i].key[0] || !game_by_key(lx_inst[i].key)) &&
			    (!filter[0] || contains(lx_inst[i].title, filter)))
				rows[n++] = (struct row){ 1, i };
	return n;
}

/* ---------------------------------------------------------------- the store card's buttons */
static int store_buttons(int s, int r, int *out)
{
	int n = 0;

	if (s == S_DL) {
		const struct dlrow *d = &dlrows[r];

		if (d->kind == 0)
			out[n++] = B_PAUSE, out[n++] = B_CANCEL;
		else if (d->kind == 1)
			out[n++] = B_CANCEL;
		else if (d->kind == 2)
			out[n++] = B_RESUME, out[n++] = B_CANCEL;
		else
			out[n++] = B_RETRY;
		return n;
	}
	if (rows[r].kind == 1) {
		out[n++] = B_PLAY;
		out[n++] = B_REMOVE;
		return n;
	}
	{
		const struct lx_game *g = &lx_games[rows[r].gi];
		const struct lx_inst *in = lx_installed(g->key);
		long want = g->pin ? g->pin : g->live;

		if (job_for(g->key, NULL) || (lx_st.running && !strcmp(lx_st.key, g->key))) {
			out[n++] = B_DETAILS;
			return n;
		}
		if (g->cls[0] == 'I') {
			out[n++] = B_PLAY;
		} else if (in) {
			out[n++] = B_PLAY;
			if (in->release && want && in->release != want)
				out[n++] = B_UPDATE;
			out[n++] = B_REMOVE;
		} else if (g->cls[0] != 'X') {
			out[n++] = B_INSTALL;
		}
		out[n++] = B_DETAILS;
		if (!in && g->cls[0] != 'I' && g->cls[0] != 'X' && g->pin && g->live && g->pin != g->live)
			out[n++] = B_NEWEST;
	}
	return n;
}

static int needs_hold(int b, const char *cls)
{
	return b == B_REMOVE || b == B_DELETE || (b == B_INSTALL && cls && cls[0] == 'C') ||
	       (b == B_NEWEST && cls && cls[0] == 'C');
}

/* ContentDB's dev_state in words */
static const char *dev_state_word(const char *v)
{
	static const char *const map[][2] = {
		{ "WIP", "lua.dev.wip" }, { "BETA", "lua.dev.beta" }, { "ACTIVELY_DEVELOPED", "lua.dev.active" },
		{ "MAINTENANCE_ONLY", "lua.dev.maint" }, { "AS_IS", "lua.dev.as_is" },
		{ "DEPRECATED", "lua.dev.deprecated" }, { "LOOKING_FOR_MAINTAINER", "lua.dev.looking" },
	};

	for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
		if (!strcmp(v, map[i][0]))
			return I(map[i][1]);
	return I("lua.dev.unknown");
}

/* ---------------------------------------------------------------- actions */
static void refresh_list(int force)
{
	long age = lx_list_age();

	if (list_busy)
		return;
	if (force || age < 0 || age > 24 * 3600) {
		const char *j = lx_queue("list", NULL, NULL);

		if (j) {
			snprintf(list_job, sizeof(list_job), "%s", j);
			list_busy = 1;
		}
	}
}

static void open_store(void)
{
	view = V_STORE;
	st_in = 0;
	filter[0] = 0;
	lx_load_local();
	list_loaded = !lx_load_games();
	refresh_list(0);
}

static void close_store(void)
{
	view = V_NONE;
	lx_free_games();
	lx_thumb_drop();
	filter[0] = 0;
}

static void start_install(const struct lx_game *g, long release, int unfit)
{
	char extra[160];
	const char *j;
	int upd = lx_installed(g->key) != NULL;

	snprintf(extra, sizeof(extra), "reason=%s\n%s%s", upd ? "update" : "new", unfit ? "unfit=1\n" : "",
		 upd ? "replace=1\n" : "");
	if (release)
		snprintf(extra + strlen(extra), sizeof(extra) - strlen(extra), "release=%ld\n", release);
	j = lx_queue("install", g->key, extra);
	if (!j) {
		ui_say(I("lua.say.queue_fail"), C_WARN, 3000);
		return;
	}
	track(j, "install", g->key, g->title);
	drop_fail(g->key);
	ui_say(I("lua.say.queued"), C_APPS, 2500);
}

/* the New-world box: the games to choose from (built-in ones first) */
static int box_games(int *out)
{
	int n = 0;

	for (int pass = 0; pass < 2; pass++)
		for (int i = 0; i < lx_n_inst && n < LX_MAX_INST; i++)
			if (!strcmp(lx_inst[i].type, pass ? "game" : "builtin") && !lx_inst[i].broken)
				out[n++] = i;
	return n;
}

static int box_maps(const struct lx_inst *g, char m[][16], int max)
{
	int n = 0;
	const char *p = g ? g->mapgens : "";

	if (!g || !strcmp(g->type, "builtin") || !p[0]) {
		snprintf(m[0], 16, "%s", g && !strcmp(g->type, "builtin") ? "v6" : "v7");
		return 1;
	}
	while (*p && n < max) {
		const char *c = strchr(p, ',');
		size_t l = c ? (size_t)(c - p) : strlen(p);

		snprintf(m[n++], 16, "%.*s", (int)(l < 15 ? l : 15), p);
		p = c ? c + 1 : p + l;
	}
	return n;
}

static void box_defaults(int keep_game)
{
	int gi[LX_MAX_INST], n = box_games(gi), count = 0;
	const struct lx_inst *g;

	if (!keep_game || box_game >= n)
		box_game = 0;
	if (!keep_game)	/* a downloaded game first, if there is one */
		for (int i = 0; i < n; i++)
			if (!strcmp(lx_inst[gi[i]].type, "game")) {
				box_game = i;
				break;
			}
	g = n ? &lx_inst[gi[box_game]] : NULL;
	box_mode = g && (!strcmp(g->type, "builtin") || !strcmp(g->modes, "creative")) &&
		   strcmp(g->modes, "survival") ? 1 : 0;
	box_map = 0;
	for (int i = 0; g && i < lx_n_worlds; i++)
		count += !strcmp(lx_worlds[i].gameid, g->gameid);
	snprintf(box_name, sizeof(box_name), "%s %d", g ? g->title : I("lua.world"), count + 1);
}

static void open_box(const char *gameid)
{
	int gi[LX_MAX_INST], n;

	lx_load_local();
	n = box_games(gi);
	box = 1;
	box_row = 0;
	card_focus = 0;
	box_defaults(0);
	for (int i = 0; gameid && i < n; i++)
		if (!strcmp(lx_inst[gi[i]].gameid, gameid)) {
			box_game = i;
			box_defaults(1);
		}
}

static void create_and_play(void)
{
	int gi[LX_MAX_INST], n = box_games(gi);
	const struct lx_inst *g;
	char m[8][16], out[256], id[96];
	const char *args[14];
	int k = 0, r;

	if (!n) {
		ui_say(I("lua.say.no_game"), C_WARN, 4000);
		return;
	}
	g = &lx_inst[gi[box_game]];
	box_maps(g, m, 8);
	args[k++] = "world";
	args[k++] = "new";
	args[k++] = "--game";
	args[k++] = g->gameid;
	args[k++] = "--title";
	args[k++] = box_name;
	args[k++] = "--mode";
	args[k++] = box_mode ? "creative" : "survival";
	if (strcmp(g->type, "builtin")) {
		args[k++] = "--mapgen";
		args[k++] = m[box_map];
	}
	args[k] = NULL;
	r = lx_run(args, out, sizeof(out));
	out[strcspn(out, "\r\n")] = 0;
	if (r || !out[0] || strchr(out, ' ')) {
		char msg[200];

		snprintf(msg, sizeof(msg), "%s%s%s", I("lua.say.make_fail"), out[0] ? ": " : "", out);
		ui_say(msg, C_WARN, 4000);
		return;
	}
	box = 0;
	ui_games_rescan();
	snprintf(id, sizeof(id), "luanti:%s", out);
	ui_games_focus(id);
	for (int i = 0; i < n_games; i++)
		if (!strcmp(GAMES[i].id, id)) {
			ui_launch_game(&GAMES[i]);
			return;
		}
}

/* ---------------------------------------------------------------- the store view */
int luanti_store_open(void)
{
	return view != V_NONE;
}

static int sec_y(int i) { return 182 + i * 48; }

static const char *const sec_name[S_COUNT] = { "lua.sec.rec", "lua.sec.more", "lua.sec.big", "lua.sec.inst", "lua.sec.dl" };

static void row_state(int s, int r, char *o, size_t cap, uint32_t *col)
{
	*col = C_MUTE;
	o[0] = 0;
	if (s == S_DL) {
		const struct dlrow *d = &dlrows[r];

		if (d->pct >= 0 && d->kind != 3)
			snprintf(o, cap, "%d %%", d->pct);
		else
			snprintf(o, cap, "%s", d->kind == 1 ? I("lua.st.queued") : d->kind == 3 ? I("lua.st.failed") : d->what);
		*col = d->kind == 3 ? C_WARN : C_LUX;
		return;
	}
	if (rows[r].kind == 1) {
		snprintf(o, cap, "%s", I("lua.st.installed"));
		*col = C_OK;
		return;
	}
	{
		const struct lx_game *g = &lx_games[rows[r].gi];
		const struct lx_inst *in = lx_installed(g->key);
		long want = g->pin ? g->pin : g->live;

		if (lx_st.running && !strcmp(lx_st.key, g->key)) {
			snprintf(o, cap, "%d %%", lx_st.total > 0 ? (int)(lx_st.done * 100 / lx_st.total) : 0);
			*col = C_LUX;
		} else if (job_for(g->key, "install")) {
			snprintf(o, cap, "%s", I("lua.st.queued"));
			*col = C_LUX;
		} else if (g->cls[0] == 'I') {
			snprintf(o, cap, "%s", I("lua.cls.builtin"));
		} else if (in && in->release && want && in->release != want) {
			snprintf(o, cap, "%s", I("lua.btn.update"));
			*col = C_AMBER;
		} else if (in) {
			snprintf(o, cap, "%s", I("lua.st.installed"));
			*col = C_OK;
		} else if (g->zip[0]) {
			snprintf(o, cap, "%s MB", g->zip);
		}
	}
}

static void store_card(int s, int r, int n)
{
	int px = CARD_X, py = 166, pw = CARD_W, b[8], nb = n ? store_buttons(s, r, b) : 0;
	char buf[300], lines[4][160];
	const char *cls = "?";

	if (!n) {
		const char *msg = s == S_DL ? I("lua.empty.dl") : filter[0] ? I("lua.empty.find") :
				  list_busy ? I("lua.empty.loading") :
				  !list_loaded ? I("lua.empty.nolist") : I("lua.empty.none");
		int nl = 1;

		if (t_width(FN_R28, msg, 0) > 1280 - px)	/* (a long translation: two lines in the card) */
			nl = wrap(FN_R28, msg, pw, lines, 2);
		else
			snprintf(lines[0], sizeof(lines[0]), "%s", msg);
		for (int i = 0; i < nl; i++)
			g_text(FN_R28, px, py + 40 + i * 34, lines[i], C_DIM, 255, 0);
		if (!list_loaded && !list_busy && s != S_DL)
			g_text(FN_S22, px, py + 42 + nl * 34, I("lua.needs_wifi"), C_MUTE, 255, 0);
		return;
	}
	if (s == S_DL) {
		const struct dlrow *d = &dlrows[r];

		t_fit(FN_R28B, d->title, 0, pw, buf, sizeof(buf));
		g_text(FN_R28B, px, py + 38, buf, C_INK, 255, 0);
		g_text(FN_S22, px, py + 70, d->key, C_MUTE, 255, 0);
		if (d->kind == 0) {
			char a[24], t[24];

			fmt_mb(lx_st.done, a, sizeof(a));
			fmt_mb(lx_st.total, t, sizeof(t));
			snprintf(buf, sizeof(buf), I("lua.progress_fmt"), phase_word(lx_st.phase), a, lx_st.total ? t : "?");
			g_text(FN_S22, px, py + 110, buf, C_DIM, 255, 0);
			if (lx_st.rate > 0) {
				snprintf(buf, sizeof(buf), "%lld KB/s%s", lx_st.rate >> 10, "");
				if (lx_st.eta > 0) {
					snprintf(buf + strlen(buf), sizeof(buf) - strlen(buf), "  \xc2\xb7  ");
					snprintf(buf + strlen(buf), sizeof(buf) - strlen(buf), I("lua.left_fmt"), lx_st.eta);
				}
				g_text(FN_S22, px, py + 138, buf, C_MUTE, 255, 0);
			}
			if (lx_st.paused[0]) {
				snprintf(buf, sizeof(buf), "%s", !strcmp(lx_st.paused, "busy") ? I("lua.err.busy") :
					 !strcmp(lx_st.paused, "net") ? I("lua.wait.net") :
					 !strcmp(lx_st.paused, "memory") ? I("lua.err.memory") : lx_st.paused);
				g_text(FN_S22, px, py + 166, buf, C_AMBER, 255, 0);
			}
		} else {
			int nl = wrap(FN_S22, d->what, pw, lines, 3);

			for (int i = 0; i < nl; i++)
				g_text(FN_S22, px, py + 110 + i * 26, lines[i], d->kind == 3 ? C_WARN : C_DIM, 255, 0);
		}
	} else {
		const struct lx_game *g = rows[r].kind == 0 ? &lx_games[rows[r].gi] : NULL;
		const struct lx_inst *in = rows[r].kind == 1 ? &lx_inst[rows[r].gi] : g ? lx_installed(g->key) : NULL;
		const struct sprite *t = g ? lx_thumb(g->key, now_ms()) : NULL;
		int ty = 132, th = 180;

		cls = g ? g->cls : in && in->cls[0] ? in->cls : "?";
		if (t) {
			g_sprite(t, px + (pw - t->w) / 2, ty, 255);
			th = t->h;
		} else {
			g_rrect(px + 45, ty, px + 315, ty + 180, 10, 0, 0x101218, 235);
			g_plate(px + 46, ty + 1, px + 314, ty + 179, cls_col(cls), 38, 52);
			g_text(FN_H52, px + pw / 2, ty + 110, "LUANTI", mix(cls_col(cls), C_INK, 140), 160, T_MID);
		}
		ty += th + 34;
		if (th > 180)
			ty = 132 + 180 + 34;
		t_fit(FN_R28B, g ? g->title : in->title, 0, pw, buf, sizeof(buf));
		g_text(FN_R28B, px, ty, buf, C_INK, 255, 0);
		if (g) {
			snprintf(buf, sizeof(buf), I("lua.by_fmt"), g->author);
			g_text(FN_S22, px, ty + 28, buf, C_MUTE, 255, 0);
			{
				int nl = wrap(FN_S22, g->desc, pw, lines, 1);

				for (int i = 0; i < nl; i++)
					g_text(FN_S22, px, ty + 54 + i * 24, lines[i], C_DIM, 255, 0);
			}
			if (g->cls[0] == 'A' || g->cls[0] == 'B' || g->cls[0] == 'C') {
				long d = 0;
				const char *p = g->delta;
				int neg = *p == '-';

				if (*p == '+' || *p == '-')
					p++;
				d = atol(p) * 10 + (strchr(p, '.') ? strchr(p, '.')[1] - '0' : 0);
				snprintf(buf, sizeof(buf), neg ? I("lua.under_fmt") : I("lua.over_fmt"), cls_word(g->cls), d / 10,
					 d % 10);
			} else {
				snprintf(buf, sizeof(buf), "%s%s%s", cls_word(g->cls), g->note[0] ? ": " : "", g->note);
			}
			g_disc((px + 6) * 16, (ty + 76) * 16, F(4.5), cls_col(g->cls), 255);
			t_fit(FN_S22, buf, 0, FIT_W - 20, lines[0], sizeof(lines[0]));
			g_text(FN_S22, px + 20, ty + 84, lines[0], mix(cls_col(g->cls), C_INK, 90), 255, 0);
			snprintf(buf, sizeof(buf), "%s%s", g->zip[0] ? g->zip : "", g->zip[0] ? " MB" : "");
			if (g->mapgen[0]) {
				snprintf(buf + strlen(buf), sizeof(buf) - strlen(buf), "  \xc2\xb7  ");
				snprintf(buf + strlen(buf), sizeof(buf) - strlen(buf), I("lua.map_fmt"), g->mapgen);
			}
			if (strstr(g->fixes, "cap256"))
				snprintf(buf + strlen(buf), sizeof(buf) - strlen(buf), "  \xc2\xb7  %s", I("lua.img256"));
			t_fit(FN_S22, buf, 0, pw, lines[0], sizeof(lines[0]));
			g_text(FN_S22, px, ty + 110, lines[0], C_MUTE, 255, 0);
		} else {
			t_fit(FN_S22, I("lua.not_listed"), 0, FIT_W, lines[0], sizeof(lines[0]));
			g_text(FN_S22, px, ty + 30, lines[0], C_MUTE, 255, 0);
		}
	}
	/* buttons, stacked */
	{
		int by = s == S_DL ? py + 236 : 492;

		for (int i = 0; i < nb && i < 4; i++)
			btn(px, by + i * 42, pw, I(btn_label[b[i]]), st_in == 2 && st_btn == i, 1, needs_hold(b[i], cls));
	}
}

/* Details: the facts luxcdb fetched (info/<author>__<name>.tsv) and what the curated list says
 * on the right, the description (desc/<author>__<name>.txt) wrapped and scrolled on the left */
static void store_details_draw(void)
{
	const char *const h_det[] = { "UD", I("hint.scroll"), "BACK", I("common.close") };
	char buf[200];
	char kf[200], path[300], *txt = NULL;
	size_t len = 0;
	FILE *f;
	const struct lx_game *g = game_by_key(details_key);

	ui_header(g ? g->title : details_key, C_MEDIA, I("lua.details_sub"));
	snprintf(kf, sizeof(kf), "%s", details_key);
	if (strchr(kf, '/'))
		*strchr(kf, '/') = 0;
	snprintf(path, sizeof(path), "/root/.local/share/luxanti/cache/luxcdb/info/%s__%s.tsv", kf,
		 strchr(details_key, '/') ? strchr(details_key, '/') + 1 : "");
	{
		int y = 190;
		static const char *const show[] = { "license", "media_license", "warnings", "tags", "dev_state" };
		static const char *const label[] = { "lua.det.license", "lua.det.media_license", "lua.det.warnings", "lua.det.tags",
						     "lua.det.state" };
		char line[400];

		if ((f = fopen(sys_path(path), "r"))) {
			while (fgets(line, sizeof(line), f)) {
				char *tab = strchr(line, '\t');

				line[strcspn(line, "\r\n")] = 0;
				if (!tab)
					continue;
				*tab = 0;
				for (int i = 0; i < 5; i++)
					if (!strcmp(line, show[i]) && tab[1]) {
						snprintf(buf, sizeof(buf), "%s: %s", I(label[i]), i == 4 ? dev_state_word(tab + 1) : tab + 1);
						t_fit(FN_S22, buf, 0, FIT_W, line, sizeof(line));
						g_text(FN_S22, CARD_X, y, line, i == 2 ? C_AMBER : C_DIM, 255, 0);
						y += 30;
					}
			}
			fclose(f);
		} else {
			g_text(FN_S22, CARD_X, y, I("lua.loading"), C_MUTE, 255, 0);
		}
		if (g) {
			y += 10;
			snprintf(buf, sizeof(buf), "%s%s%s", cls_word(g->cls), g->note[0] ? ": " : "", g->note);
			t_fit(FN_S22, buf, 0, FIT_W, line, sizeof(line));
			g_text(FN_S22, CARD_X, y, line, cls_col(g->cls), 255, 0);
			y += 30;
			if (g->pin) {
				t_fit(FN_S22, g->live != g->pin ? I("lua.tested_newer") : I("lua.tested_newest"), 0, FIT_W, line,
				      sizeof(line));
				g_text(FN_S22, CARD_X, y, line, C_DIM, 255, 0);
				y += 30;
			}
			if (strstr(g->fixes, "cap256")) {
				t_fit(FN_S22, I("lua.cap256"), 0, FIT_W, line, sizeof(line));
				g_text(FN_S22, CARD_X, y, line, C_DIM, 255, 0);
				y += 30;
			}
			if (g->mapgen[0]) {
				snprintf(buf, sizeof(buf), I("lua.mapgen_fmt"), g->mapgen);
				g_text(FN_S22, CARD_X, y, buf, C_DIM, 255, 0);
			}
		}
	}
	snprintf(path, sizeof(path), "/root/.local/share/luxanti/cache/luxcdb/desc/%s__%s.txt", kf,
		 strchr(details_key, '/') ? strchr(details_key, '/') + 1 : "");
	if ((f = fopen(sys_path(path), "r"))) {
		txt = calloc(1, 16385);
		if (txt)
			len = fread(txt, 1, 16384, f);
		fclose(f);
	}
	if (txt) {
		static char lines[60][160];
		int nl = 0, y = 190;

		txt[len] = 0;
		for (char *p = txt; *p && nl < 60; ) {	/* paragraph by paragraph */
			char *e = strchr(p, '\n');

			if (e)
				*e = 0;
			if (!*p)
				lines[nl++][0] = 0;
			else
				nl += wrap(FN_S22, p, 700, lines + nl, 60 - nl);
			p = e ? e + 1 : p + strlen(p);
		}
		if (details_scroll > nl - 15)
			details_scroll = nl > 15 ? nl - 15 : 0;
		for (int i = details_scroll; i < nl && y < 640; i++, y += 28)
			g_text(FN_S22, 96, y, lines[i], C_INK, 255, 0);
		free(txt);
	} else {
		g_text(FN_S22, 96, 190, I("lua.loading_desc"), C_MUTE, 255, 0);
	}
	ui_hints(h_det, 2);
}

void luanti_store_draw(void)
{
	const char *const h_rail[] = { "UD", I("hint.section"), "OK", I("hint.games"), "PLAY", I("hint.refresh"), "BACK",
				       "Luanti" };
	const char *const h_list[] = { "UD", I("hint.game"), "OK", I("hint.choose"), "PLAY", I("hint.find"), "BACK",
				       I("hint.sections") };
	const char *const h_card[] = { "UD", I("hint.button"), "OK", I("hint.do_it"), "BACK", I("hint.list") };
	const char *const h_hold[] = { "OK", I("hint.hold2s"), "UD", I("hint.button"), "BACK", I("hint.list") };
	char buf[200];
	int n, row, page, b[8], nb;

	if (view == V_DETAILS) {
		store_details_draw();
		return;
	}

	n = build_rows(sec);
	if (filter[0])
		snprintf(buf, sizeof(buf), I("lua.find_fmt"), filter);
	else
		snprintf(buf, sizeof(buf), I("lua.count_fmt"), lx_n_games);
	ui_header(I("lua.store_title"), C_MEDIA, buf);
	for (int i = 0; i < S_COUNT; i++) {
		int y = sec_y(i), on = i == sec, cnt = build_rows(i);

		t_fit(on ? FN_L24B : FN_L24, I(sec_name[i]), 0, 286 - 96 - 14, buf, sizeof(buf));
		g_text(on ? FN_L24B : FN_L24, 96, y, buf, on ? (st_in ? C_LUX : C_INK) : (cnt ? C_DIM : C_MUTE), 255, 0);
		snprintf(buf, sizeof(buf), "%d", cnt);
		g_text(FN_S22, 286, y, buf, on ? C_LUX : C_MUTE, 255, T_RIGHT | T_TNUM);
	}
	n = build_rows(sec);	/* (counting other sections reused the rows) */
	if (st_row[sec] >= n)
		st_row[sec] = n ? n - 1 : 0;
	row = st_row[sec];
	page = row / 7;
	{
		int yl = sec_y(sec) + 16;

		if (!st_in || !n) {
			int p[4] = { 0, yl * 16, 294 * 16, yl * 16 };

			g_plate(0, yl - 46, 294, yl, C_LUX, 33, 44);
			g_lightpath(p, 2, 255);
		} else {
			int rl = 200 + (row % 7) * 58 + 20, p[8] = { 0, yl * 16, 294 * 16, yl * 16, 332 * 16, rl * 16, 810 * 16, rl * 16 };

			g_plate(324, rl - 54, 810, rl, C_LUX, 33, 44);
			g_lightpath(p, 4, 255);
		}
	}
	for (int i = 0; i < 7 && page * 7 + i < n; i++) {
		int k = page * 7 + i, y = 200 + i * 58, on = st_in && k == row;
		char st[48], name[200];
		uint32_t col;
		const char *title = sec == S_DL ? dlrows[k].title : rows[k].kind == 0 ? lx_games[rows[k].gi].title :
				    lx_inst[rows[k].gi].title;
		const char *cls = sec == S_DL ? "?" : rows[k].kind == 0 ? lx_games[rows[k].gi].cls : lx_inst[rows[k].gi].cls;

		if (!on)
			g_line2(F(336), (y + 20) * 16, F(810), (y + 20) * 16, F(1.5), C_LINE, 210, 0);
		g_disc(F(346), (y - 9) * 16, F(4.0), sec == S_DL ? C_LUX : cls_col(cls), 255);
		row_state(sec, k, st, sizeof(st), &col);
		t_fit(on ? FN_R28B : FN_R28, title, 0, 810 - 364 - t_width(FN_CAPS, st, T_CAPS) - 24, name, sizeof(name));
		g_text(on ? FN_R28B : FN_R28, 364, y, name, on ? C_INK : C_DIM, 255, 0);
		if (st[0])
			ui_caps(804, y - 1, st, on ? col : C_MUTE, T_RIGHT);
	}
	if (n) {
		snprintf(buf, sizeof(buf), I("common.of_fmt"), row + 1, n);
		g_text(FN_S22, 340, 622, buf, C_MUTE, 255, T_TNUM);
	}
	store_card(sec, row, n);
	nb = n ? store_buttons(sec, row, b) : 0;
	if (st_in == 2 && nb && needs_hold(b[st_btn < nb ? st_btn : 0], sec == S_DL ? "?" :
					   rows[row].kind == 0 ? lx_games[rows[row].gi].cls : "?"))
		ui_hints(h_hold, 3);
	else
		ui_hints(st_in == 2 ? h_card : st_in ? h_list : h_rail, st_in == 2 ? 3 : 4);
}

static void store_act(int s, int r)
{
	int b[8], nb = store_buttons(s, r, b), which;

	if (!nb)
		return;
	which = b[st_btn < nb ? st_btn : 0];
	if (s == S_DL) {
		const struct dlrow *d = &dlrows[r];
		const struct lx_game *g = game_by_key(d->key);
		char extra[64];

		switch (which) {
		case B_PAUSE:
			lx_queue("pause", d->key, NULL);
			ui_say(I("lua.say.pausing"), C_MUTE, 2000);
			break;
		case B_CANCEL:
			if (d->kind == 2) {	/* a partial download: luxcdb throws it away */
				snprintf(extra, sizeof(extra), "release=%ld\n", d->release);
				lx_queue("cancel", d->key, extra);
			} else {
				lx_queue("cancel", d->key, NULL);
			}
			for (int i = 0; i < n_jobs; i++)
				if (!strcmp(jobs[i].key, d->key) && d->kind == 1)
					untrack(i--);
			ui_say(I("lua.err.cancelled"), C_MUTE, 2000);
			break;
		case B_RESUME:
		case B_RETRY:
			if (g)
				start_install(g, d->release, d->code[0] && !strcmp(d->code, "unfit"));
			else {
				const char *j = lx_queue("install", d->key, NULL);

				track(j, "install", d->key, d->title);
				drop_fail(d->key);
			}
			break;
		}
		return;
	}
	if (rows[r].kind == 1) {
		const struct lx_inst *in = &lx_inst[rows[r].gi];

		if (which == B_PLAY) {
			close_store();
			open_box(in->gameid);
		} else if (which == B_REMOVE) {
			char extra[120];
			const char *j;

			snprintf(extra, sizeof(extra), "target=games/%s\n", in->folder);
			j = lx_queue("remove", in->key[0] ? in->key : NULL, extra);
			track(j, "remove", in->key, in->title);
		}
		return;
	}
	{
		struct lx_game *g = &lx_games[rows[r].gi];
		const struct lx_inst *in = lx_installed(g->key);

		switch (which) {
		case B_INSTALL:
			start_install(g, g->pin ? g->pin : g->live, g->cls[0] == 'C');
			break;
		case B_NEWEST:
			start_install(g, g->live, g->cls[0] == 'C');
			break;
		case B_UPDATE:
			start_install(g, g->pin ? g->pin : g->live, g->cls[0] == 'C');
			break;
		case B_PLAY: {
			char gid[64];

			if (in)
				snprintf(gid, sizeof(gid), "%s", in->gameid);
			else
				snprintf(gid, sizeof(gid), "minetest_lite");
			close_store();
			open_box(gid);
			ui_games_focus("luanti:@new");
			break;
		}
		case B_DETAILS:
			snprintf(details_key, sizeof(details_key), "%s", g->key);
			details_scroll = 0;
			view = V_DETAILS;
			lx_queue("info", g->key, NULL);
			break;
		case B_REMOVE:
			if (in) {
				char extra[120];
				const char *j;

				snprintf(extra, sizeof(extra), "target=games/%s\n", in->folder);
				j = lx_queue("remove", g->key, extra);
				track(j, "remove", g->key, g->title);
			}
			break;
		}
	}
}

void luanti_store_key(int k)
{
	int n;

	if (view == V_DETAILS) {
		if (k == K_UP && details_scroll > 0)
			details_scroll--;
		else if (k == K_DOWN)
			details_scroll++;
		else if (k == K_LEFT || k == K_OK)
			view = V_STORE;
		return;
	}
	n = build_rows(sec);
	if (st_in == 0) {
		if (k == K_UP && sec > 0)
			sec--;
		else if (k == K_DOWN && sec < S_COUNT - 1)
			sec++;
		else if ((k == K_RIGHT || k == K_OK) && n)
			st_in = 1;
		else if (k == K_PLAY) {
			refresh_list(1);
			ui_say(I("lua.say.refreshing"), C_MUTE, 2000);
		} else if (k == K_LEFT)
			close_store();
		return;
	}
	if (st_in == 1) {
		if (k == K_UP && st_row[sec] > 0)
			st_row[sec]--;
		else if (k == K_DOWN && st_row[sec] < n - 1)
			st_row[sec]++;
		else if (k == K_LEFT)
			st_in = 0;
		else if ((k == K_RIGHT || k == K_OK) && n) {
			st_in = 2;
			st_btn = 0;
		} else if (k == K_PLAY && sec != S_DL) {
			edit_for = E_FIND;
			ui_edit_open(64, filter);
		}
		return;
	}
	{
		int b[8], nb = n ? store_buttons(sec, st_row[sec], b) : 0;

		if (k == K_UP && st_btn > 0)
			st_btn--;
		else if (k == K_DOWN && st_btn < nb - 1)
			st_btn++;
		else if (k == K_LEFT)
			st_in = 1;
		else if (k == K_OK && nb)
			store_act(sec, st_row[sec]);
	}
}

void luanti_store_hover(int x, int y)
{
	if (view != V_STORE)
		return;
	if (x < 306) {
		for (int i = 0; i < S_COUNT; i++)
			if (abs(y - (sec_y(i) - 8)) < 24 && (i != sec || st_in)) {
				sec = i;
				st_in = 0;
			}
	} else if (x < 824) {
		int n = build_rows(sec), page = n ? st_row[sec] / 7 : 0;

		for (int i = 0; i < 7 && page * 7 + i < n; i++)
			if (y >= 166 + i * 58 && y < 224 + i * 58) {
				st_in = 1;
				st_row[sec] = page * 7 + i;
			}
	} else {
		int n = build_rows(sec), b[8], nb = n ? store_buttons(sec, st_row[sec], b) : 0,
		    by = sec == S_DL ? 166 + 236 : 492;

		for (int i = 0; i < nb && i < 4; i++)
			if (y >= by + i * 42 - 26 && y < by + i * 42 + 10) {
				st_in = 2;
				st_btn = i;
			}
	}
}

/* ---------------------------------------------------------------- Games > Luanti: the card */
static const struct lx_world *world_of(const struct game_entry *g)
{
	if (!g || strncmp(g->id, "luanti:", 7) || g->id[7] == '@')
		return NULL;
	for (int i = 0; i < lx_n_worlds; i++)
		if (!strcmp(lx_worlds[i].folder, g->id + 7))
			return &lx_worlds[i];
	return NULL;
}

static int card_buttons(const struct game_entry *g, int *out)
{
	int n = 0;

	if (!g)
		return 0;
	if (!strcmp(g->id, "luanti:@get"))
		out[n++] = B_OPEN;
	else if (!strcmp(g->id, "luanti:@new"))
		out[n++] = B_NEW;
	else {
		out[n++] = B_PLAY;
		out[n++] = B_RENAME;
		out[n++] = B_DELETE;
	}
	return n;
}

static void box_draw(void)
{
	int px = CARD_X, py = 166, pw = CARD_W, gi[LX_MAX_INST], n = box_games(gi), nm;
	const struct lx_inst *g = n ? &lx_inst[gi[box_game]] : NULL;
	char m[8][16], buf[200];
	const char *label[5] = { I("lua.box.game"), I("lua.box.mode"), I("lua.box.map"), I("lua.box.name"), "" };
	const char *value[5];
	char vname[120];

	nm = box_maps(g, m, 8);
	if (box_map >= nm)
		box_map = 0;
	t_fit(FN_S22, box_name, 0, 200, vname, sizeof(vname));
	value[0] = g ? g->title : I("lua.box.no_game");
	value[1] = box_mode ? I("lua.creative") : I("lua.survival");
	value[2] = m[box_map];
	value[3] = vname;
	value[4] = "";
	g_text(FN_R28B, px, py + 30, I("lua.btn.new"), C_INK, 255, 0);
	g_rrect(px, py + 52, px + pw, py + 52 + 5 * 44 + 8, 8, 0, 0x0D0F14, 245);
	g_rrect(px, py + 52, px + pw, py + 52 + 5 * 44 + 8, 8, F(1.5), C_LUX, 255);
	for (int i = 0; i < 4; i++) {
		int ry = py + 86 + i * 44, sel = box_row == i;
		int fixed = (i == 1 && g && (!strcmp(g->modes, "survival") || !strcmp(g->modes, "creative"))) ||
			    (i == 2 && nm < 2);

		if (sel)
			g_plate(px + 2, ry - 24, px + pw - 2, ry + 10, C_LUX, 44, 24);
		g_text(sel ? FN_S22B : FN_S22, px + 14, ry, label[i], sel ? C_INK : C_DIM, 255, 0);
		snprintf(buf, sizeof(buf), "%s%s%s", sel && i < 3 && !fixed ? "< " : "", value[i],
			 sel && i < 3 && !fixed ? " >" : "");
		g_text(sel ? FN_S22B : FN_S22, px + pw - 14, ry, buf, sel ? C_LUX : C_INK, 255, T_RIGHT);
	}
	btn(px + 14, py + 86 + 4 * 44, pw - 28, I("lua.box.create"), box_row == 4, n > 0, 0);
	if (g && (g->cls[0] == 'C' || g->cls[0] == 'B' || !strcmp(g->type, "builtin"))) {
		const char *why = g->cls[0] == 'C' ? I("lua.box.big") : g->cls[0] == 'B' ? I("lua.box.tight") : I("lua.box.v6");

		t_fit(FN_S22, why, 0, FIT_W, buf, sizeof(buf));
		g_text(FN_S22, px, py + 330, buf, g->cls[0] == 'C' ? C_WARN : g->cls[0] == 'B' ? C_AMBER : C_MUTE, 255, 0);
	}
}

void luanti_card_draw(const struct game_entry *g, int list_focused)
{
	const char *const h_list[] = { "OK", I("hint.play"), "RIGHT", I("hint.card"), "PLAY", I("hint.find"), "BACK",
				       I("hint.categories") };
	const char *const h_act[] = { "OK", I("hint.open"), "BACK", I("hint.categories") };
	const char *const h_card[] = { "UD", I("hint.button"), "OK", I("hint.do_it"), "BACK", I("hint.list") };
	const char *const h_hold[] = { "OK", I("hint.hold2s"), "UD", I("hint.button"), "BACK", I("hint.list") };
	const char *const h_box[] = { "UD", I("hint.row"), "LR", I("hint.change"), "OK", I("hint.name_create"), "BACK",
				      I("common.close") };
	const char *const h_cat[] = { "UD", I("hint.category"), "OK", I("hint.games"), "BACK", I("home.apps") };
	int px = CARD_X, py = 166, pw = CARD_W, b[4], nb;
	const struct lx_world *w = world_of(g);
	char buf[300];

	if (box) {
		box_draw();
		ui_hints(h_box, 4);
		return;
	}
	if (!g)
		return;
	nb = card_buttons(g, b);
	if (!strcmp(g->id, "luanti:@get")) {
		long age = lx_list_age();
		char lines0[160];

		g_text(FN_R28B, px, py + 30, I("lua.get_title"), C_INK, 255, 0);
		{
			char lines[4][160];
			int nl = wrap(FN_S22, I("lua.get_desc"), pw, lines, 4);

			for (int i = 0; i < nl; i++)
				g_text(FN_S22, px, py + 64 + i * 26, lines[i], C_DIM, 255, 0);
		}
		if (!lx_store_available())
			g_text(FN_S22, px, py + 180, I("lua.no_luxcdb"), C_WARN, 255, 0);
		else {
			if (age >= 0)
				snprintf(lines0, sizeof(lines0), age < 3600 ? I("lua.age_min_fmt") : I("lua.age_h_fmt"),
					 age < 3600 ? age / 60 : age / 3600);
			else
				snprintf(lines0, sizeof(lines0), "%s", I("lua.first_wifi"));
			t_fit(FN_S22, lines0, 0, FIT_W, buf, sizeof(buf));
			g_text(FN_S22, px, py + 180, buf, C_MUTE, 255, 0);
		}
	} else if (!strcmp(g->id, "luanti:@new")) {
		g_text(FN_R28B, px, py + 30, I("lua.btn.new"), C_INK, 255, 0);
		t_fit(FN_S22, I("lua.new_desc1"), 0, FIT_W, buf, sizeof(buf));
		g_text(FN_S22, px, py + 64, buf, C_DIM, 255, 0);
		t_fit(FN_S22, I("lua.new_desc2"), 0, FIT_W, buf, sizeof(buf));
		g_text(FN_S22, px, py + 90, buf, C_DIM, 255, 0);
	} else {
		t_fit(FN_R28B, g->name, 0, pw, buf, sizeof(buf));
		g_text(FN_R28B, px, py + 30, buf, C_INK, 255, 0);
		if (w) {
			const char *cls = w->cls[0] ? w->cls : "?";

			t_fit(FN_S22, w->present ? w->game_title : I("lua.game_missing"), 0, FIT_W, buf, sizeof(buf));
			g_text(FN_S22, px, py + 62, buf, w->present ? C_DIM : C_WARN, 255, 0);
			snprintf(buf, sizeof(buf), "%s  \xc2\xb7  ", !strcmp(w->mode, "creative") ? I("lua.creative") : I("lua.survival"));
			snprintf(buf + strlen(buf), sizeof(buf) - strlen(buf), I("lua.map_fmt"), w->mapgen[0] ? w->mapgen : "v6");
			if (w->mods)
				snprintf(buf + strlen(buf), sizeof(buf) - strlen(buf), "  \xc2\xb7  %s", I("lua.mods"));
			g_text(FN_S22, px, py + 90, buf, C_MUTE, 255, 0);
			g_disc((px + 6) * 16, (py + 118) * 16, F(4.5), cls_col(cls), 255);
			g_text(FN_S22, px + 20, py + 126, cls_word(cls), mix(cls_col(cls), C_INK, 90), 255, 0);
		}
	}
	for (int i = 0; i < nb; i++)
		btn(px, py + 250 + i * 44, pw, I(btn_label[b[i]]), card_focus && card_btn == i, 1, b[i] == B_DELETE);
	if (!list_focused)
		ui_hints(h_cat, 3);
	else if (card_focus && nb && b[card_btn < nb ? card_btn : 0] == B_DELETE)
		ui_hints(h_hold, 3);
	else if (card_focus)
		ui_hints(h_card, 3);
	else if (g->id[7] == '@')
		ui_hints(h_act, 2);
	else
		ui_hints(h_list, 4);
}

int luanti_card_hover(int x, int y, const struct game_entry *cur)
{
	int b[4], nb = card_buttons(cur, b);

	if (box) {
		for (int i = 0; i < 5; i++)
			if (y >= 166 + 86 + i * 44 - 26 && y < 166 + 86 + i * 44 + 12)
				box_row = i;
		return 1;
	}
	for (int i = 0; i < nb; i++)
		if (y >= 166 + 250 + i * 44 - 26 && y < 166 + 250 + i * 44 + 10) {
			card_focus = 1;
			card_btn = i;
			return 1;
		}
	return 0;
}

static void card_act(const struct game_entry *g)
{
	int b[4], nb = card_buttons(g, b), which;
	const struct lx_world *w = world_of(g);

	if (!nb)
		return;
	which = b[card_btn < nb ? card_btn : 0];
	switch (which) {
	case B_OPEN:
		card_focus = 0;
		open_store();
		break;
	case B_NEW:
		open_box(NULL);
		break;
	case B_PLAY:
		card_focus = 0;
		ui_launch_game(g);
		break;
	case B_RENAME:
		if (w) {
			snprintf(rename_folder, sizeof(rename_folder), "%s", w->folder);
			edit_for = E_RENAME;
			ui_edit_open(64, w->name);
		}
		break;
	case B_DELETE:
		if (w) {
			const char *args[] = { "world", "delete", w->folder, NULL };
			char out[200];

			if (lx_run(args, out, sizeof(out)))
				ui_say(I("lua.say.del_fail"), C_WARN, 3000);
			else
				ui_say(I("lua.say.deleted"), C_MUTE, 2000);
			card_focus = 0;
			lx_load_local();
			ui_games_rescan();
		}
		break;
	}
}

static void box_key(int k)
{
	int gi[LX_MAX_INST], n = box_games(gi), nm;
	const struct lx_inst *g = n ? &lx_inst[gi[box_game]] : NULL;
	char m[8][16];

	nm = box_maps(g, m, 8);
	if (k == K_UP && box_row > 0)
		box_row--;
	else if (k == K_DOWN && box_row < 4)
		box_row++;
	else if ((k == K_LEFT || k == K_RIGHT) && box_row < 3) {
		int d = k == K_RIGHT ? 1 : -1;

		if (box_row == 0 && n) {
			box_game = (box_game + d + n) % n;
			box_defaults(1);
		} else if (box_row == 1 && g && strcmp(g->modes, "survival") && strcmp(g->modes, "creative"))
			box_mode = !box_mode;
		else if (box_row == 2 && nm > 1)
			box_map = (box_map + d + nm) % nm;
	} else if (k == K_OK && box_row == 3) {
		edit_for = E_WORLD_NAME;
		ui_edit_open(64, box_name);
	} else if (k == K_OK && box_row == 4) {
		create_and_play();
	} else if (k == K_OK && box_row < 3) {
		box_row++;
	}
}

int luanti_list_key(int k, const struct game_entry *cur)
{
	int b[4], nb = card_buttons(cur, b);

	if (box) {
		box_key(k);
		return 1;
	}
	if (card_focus) {
		if (k == K_UP && card_btn > 0)
			card_btn--;
		else if (k == K_DOWN && card_btn < nb - 1)
			card_btn++;
		else if (k == K_LEFT)
			card_focus = 0;
		else if (k == K_OK)
			card_act(cur);
		return 1;
	}
	if (!cur)
		return 0;
	if (k == K_OK && !strcmp(cur->id, "luanti:@get")) {
		if (!lx_store_available()) {
			ui_say(I("lua.no_luxcdb"), C_WARN, 3000);
			return 1;
		}
		open_store();
		return 1;
	}
	if (k == K_OK && !strcmp(cur->id, "luanti:@new")) {
		open_box(NULL);
		return 1;
	}
	if (k == K_RIGHT && nb && cur->id[7] != '@') {
		card_focus = 1;
		card_btn = 0;
		return 1;
	}
	if ((k == K_UP || k == K_DOWN) && card_focus)
		return 1;
	return 0;	/* OK on a world: the hub launches it; PLAY: the hub's find */
}

int luanti_back(void)
{
	if (view == V_DETAILS) {
		view = V_STORE;
		return 1;
	}
	if (view == V_STORE) {
		if (st_in) {
			st_in--;
			return 1;
		}
		close_store();
		return 1;
	}
	if (box) {
		box = 0;
		return 1;
	}
	if (card_focus) {
		card_focus = 0;
		return 1;
	}
	return 0;
}

int luanti_menu_key(void)
{
	if (view == V_STORE && st_in == 1) {
		st_in = 2;
		st_btn = 0;
		return 1;
	}
	if (view == V_NONE && !box) {
		card_focus = !card_focus;
		card_btn = 0;
		return 1;
	}
	return view != V_NONE || box;
}

/* ---------------------------------------------------------------- hold to confirm */
static int focused_hold(void)
{
	if (view == V_STORE && st_in == 2) {
		int n = build_rows(sec), b[8], nb = n ? store_buttons(sec, st_row[sec], b) : 0;

		return nb && needs_hold(b[st_btn < nb ? st_btn : 0],
					sec == S_DL ? "?" : rows[st_row[sec]].kind == 0 ? lx_games[rows[st_row[sec]].gi].cls : "?");
	}
	if (view == V_NONE && card_focus && !box) {
		int idx[MAX_GAMES], n = games_list_cat(GC_LUANTI, idx, MAX_GAMES), b[4], nb;
		int r = ui_luanti_row();

		if (r < 0 || r >= n)
			return 0;
		nb = card_buttons(&GAMES[idx[r]], b);
		return nb && b[card_btn < nb ? card_btn : 0] == B_DELETE;
	}
	return 0;
}

int luanti_hold_wanted(void)
{
	return hold_on || hold_fired || focused_hold();
}

static void hold_fire(void)
{
	hold_on = 0;
	hold_fired = 1;
	if (view == V_STORE)
		store_act(sec, st_row[sec]);
	else if (card_focus) {
		int idx[MAX_GAMES], n = games_list_cat(GC_LUANTI, idx, MAX_GAMES);
		int r = ui_luanti_row();

		if (r >= 0 && r < n)
			card_act(&GAMES[idx[r]]);
	}
}

void luanti_hold(int value, uint32_t now)
{
	if (value == 1) {
		hold_on = 1;
		hold_fired = 0;
		hold_t0 = now;
	} else if (value == 0) {
		if (hold_on && !hold_fired)
			ui_say(I("lua.say.hold"), C_MUTE, 2000);
		hold_on = 0;
		hold_fired = 0;
	}
}

/* ---------------------------------------------------------------- the keyboard */
void luanti_edit_texts(const char **context, const char **title, const char **submit)
{
	*context = edit_for == E_FIND ? I("lua.store_title") : "Luanti";
	*title = edit_for == E_FIND ? I("kb.find_game") : edit_for == E_RENAME ? I("lua.kb.rename") : I("lua.kb.name");
	*submit = edit_for == E_FIND ? I("kb.find") : "OK";
}

int luanti_edit_submit(const char *value, char *err, size_t cap)
{
	if (edit_for == E_FIND) {
		snprintf(filter, sizeof(filter), "%s", value);
		st_row[sec] = 0;
		if (sec == S_DL || sec == S_INST)
			sec = S_REC;
		/* the first section with a match */
		for (int s = 0; s < S_INST; s++)
			if (build_rows(s)) {
				sec = s;
				break;
			}
		st_in = build_rows(sec) ? 1 : 0;
		return 1;
	}
	if (!value[0]) {
		snprintf(err, cap, "%s", I("lua.err.name"));
		return 0;
	}
	if (edit_for == E_WORLD_NAME) {
		snprintf(box_name, sizeof(box_name), "%s", value);
		box_row = 4;
		return 1;
	}
	if (edit_for == E_RENAME) {
		const char *args[] = { "world", "rename", rename_folder, value, NULL };
		char out[200];

		if (lx_run(args, out, sizeof(out))) {
			snprintf(err, cap, "%s", I("lua.err.rename"));
			return 0;
		}
		lx_load_local();
		ui_games_rescan();
		card_focus = 0;
		return 1;
	}
	return 1;
}

/* ---------------------------------------------------------------- every screen, every tick */
void luanti_overlay(void)
{
	char buf[200], a[24];
	int w;

	if (!lx_st.running || (strcmp(lx_st.op, "install") && strcmp(lx_st.op, "update") && strcmp(lx_st.op, "remove")))
		return;
	if (!strcmp(lx_st.op, "remove"))
		snprintf(buf, sizeof(buf), I("lua.ov.removing_fmt"), lx_st.title);
	else if (lx_st.paused[0])
		snprintf(buf, sizeof(buf), "%s: %s", lx_st.title, !strcmp(lx_st.paused, "busy") ? I("lua.ov.busy") :
			 !strcmp(lx_st.paused, "net") ? I("lua.ov.net") : I("lua.ov.memory"));
	else if (lx_st.total > 0)
		snprintf(buf, sizeof(buf), I("lua.ov.installing_pct_fmt"), lx_st.title, lx_st.done * 100 / lx_st.total);
	else {
		fmt_mb(lx_st.done, a, sizeof(a));
		snprintf(buf, sizeof(buf), I("lua.ov.installing_fmt"), lx_st.title, phase_word(lx_st.phase));
	}
	w = t_width(FN_S22, buf, 0);
	if (w > 560)
		w = 560;
	g_text(FN_S22, 64, 646, buf, C_DIM, 230, 0);
	g_line2(F(64), F(654), F(64 + 560), F(654), F(2), C_LINE, 200, 1);
	if (lx_st.total > 0)
		g_line2(F(64), F(654), (64 + (int)(560 * lx_st.done / lx_st.total)) * 16, F(654), F(3), C_LUX, 255, 1);
}

static void job_finished(int i, int r, const char *code, const char *text)
{
	char msg[240];
	struct tracked t = jobs[i];

	untrack(i);
	if (!strcmp(t.op, "install") || !strcmp(t.op, "update")) {
		if (r > 0) {
			snprintf(msg, sizeof(msg), I("lua.say.installed_fmt"), t.title[0] ? t.title : t.key);
			ui_say(msg, C_OK, 5000);
			drop_fail(t.key);
		} else if (strcmp(code, "cancelled")) {
			const struct lx_game *g = lx_games ? game_by_key(t.key) : NULL;

			snprintf(msg, sizeof(msg), "%s: %s", t.title[0] ? t.title : t.key, lx_err_text(t.op, code, text));
			ui_say(msg, C_WARN, 6000);
			add_fail(t.key, t.title, g ? (g->pin ? g->pin : g->live) : 0, code, text);
		}
		lx_load_local();
		ui_games_rescan();
	} else if (!strcmp(t.op, "remove")) {
		snprintf(msg, sizeof(msg), r > 0 ? I("lua.say.removed_fmt") : I("lua.say.remove_fail_fmt"), t.title[0] ? t.title : t.key);
		ui_say(msg, r > 0 ? C_MUTE : C_WARN, 3000);
		lx_load_local();
		ui_games_rescan();
	}
}

int luanti_tick(uint32_t now, int *redraw)
{
	static uint32_t last_poll, last_serve;
	static int was_running;
	int wait = -1;

	if (hold_on) {
		if (now - hold_t0 >= HOLD_MS && !hold_fired)
			hold_fire();
		*redraw = 1;
		wait = 30;
	}
	if (n_jobs || list_busy || lx_st.running || view != V_NONE) {
		if (now - last_poll >= 250) {
			char code[24], text[160];

			last_poll = now;
			lx_read_state();
			if (lx_st.running || was_running)
				*redraw = 1;
			was_running = lx_st.running;
			for (int i = 0; i < n_jobs; i++) {
				int r = lx_done(jobs[i].job, code, sizeof(code), text, sizeof(text));

				if (r) {
					job_finished(i--, r, code, text);
					*redraw = 1;
				}
			}
			if (list_busy) {
				int r = lx_done(list_job, code, sizeof(code), text, sizeof(text));

				if (r) {
					list_busy = 0;
					if (r > 0) {
						if (view != V_NONE)
							list_loaded = !lx_load_games();
					} else {
						char msg[200];

						snprintf(msg, sizeof(msg), I("lua.say.list_fmt"), lx_err_text("list", code, text));
						ui_say(msg, C_WARN, 5000);
					}
					*redraw = 1;
				}
			}
			if ((n_jobs || list_busy) && now - last_serve >= 5000) {	/* back in front: serve again */
				last_serve = now;
				lx_keep_serving();
			}
			if (view == V_STORE && lx_thumb_due(now))	/* a thumbnail to ask for, or one that arrived */
				*redraw = 1;
		}
		if (wait < 0 || wait > 250)
			wait = 250;
	}
	return wait;
}

uint32_t luanti_sig(void)
{
	uint32_t v[] = { (uint32_t)view, (uint32_t)sec, (uint32_t)st_in, (uint32_t)st_row[sec], (uint32_t)st_btn,
			 (uint32_t)card_focus, (uint32_t)card_btn, (uint32_t)box, (uint32_t)box_row, (uint32_t)box_game,
			 (uint32_t)box_mode, (uint32_t)box_map, (uint32_t)details_scroll, (uint32_t)n_jobs };
	uint32_t h = 2166136261u;

	for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		h ^= v[i];
		h *= 16777619u;
	}
	return h;
}
