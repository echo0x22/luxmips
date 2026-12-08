/* SPDX-License-Identifier: GPL-2.0-only */
/* Unified Game Launcher scanner: Native .app games, PlayStation 1, and
 * retro console ROMs (NES, SNES, GBA, GB/GBC, Sega Mega Drive/SMS/GG). */
#include <ctype.h>
#include <dirent.h>
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "lm.h"
#include "i18n.h"
#include "games.h"
#include "luanti.h"

struct game_entry GAMES[MAX_GAMES];
int n_games;
int games_scanned;

/* name, short_tag and core_name are catalog keys or proper names: draw them through I() (a name
 * that is no key comes back unchanged) */
static const struct game_cat_info CAT_META[GC_COUNT] = {
	[GC_ALL]    = { "games.cat.all", "games.tag.all", "games", "", "",                    "games.core.all",     "",                        C_APPS  },
	[GC_RECENT] = { "games.cat.recent", "games.tag.recent", "timer", "", "",              "games.core.recent",  "",                        C_LUX   },
	[GC_NATIVE] = { "games.cat.native", "games.tag.native", "flame", "", "",              "games.core.native",  "",                        C_CAST  },
	[GC_PSX]    = { "PlayStation", "PS1",    "prism", "psx",  ".cue .pbp .chd",         "PCSX-ReARMed",       "/root/psx-spike/psx-spike-unai", C_APPS },
	[GC_NES]    = { "NES",         "NES",    "games", "nes",  ".nes .fds .unf",         "FCEUmm",             "/usr/lib/luxretro/cores/fceumm_libretro.so", C_CAST },
	[GC_SNES]   = { "SNES",        "SNES",   "games", "snes", ".sfc .smc",              "Snes9x 2005",        "/usr/lib/luxretro/cores/snes9x2005_libretro.so", C_SET },
	[GC_GBA]    = { "GBA",         "GBA",    "games", "gba",  ".gba",                   "gpSP",               "/usr/lib/luxretro/cores/gpsp_libretro.so", C_MEDIA },
	[GC_GB]     = { "Game Boy",    "GB/GBC", "games", "gb",   ".gb .gbc",               "Gambatte",           "/usr/lib/luxretro/cores/gambatte_libretro.so", C_HDMI },
	[GC_MD]     = { "Sega MD",     "SEGA",   "games", "md",   ".md .gen .smd .sms .gg", "PicoDrive",          "/usr/lib/luxretro/cores/picodrive_libretro.so", C_TERM },
	[GC_LUANTI] = { "Luanti",      "LUANTI", "games", "",     "",                       "Luanti 5.18",        "",                        C_MEDIA },
};

const struct game_cat_info *game_cat_meta(int cat)
{
	if (cat < 0 || cat >= GC_COUNT)
		cat = GC_ALL;
	return &CAT_META[cat];
}

int games_cat_shown(void)
{
	return lx_available() ? GC_COUNT : GC_LUANTI;
}

int games_core_ready(int cat)
{
	if (cat == GC_ALL || cat == GC_RECENT || cat == GC_NATIVE)
		return 1;
	if (cat == GC_LUANTI)
		return lx_available();
	const struct game_cat_info *m = game_cat_meta(cat);
	if (cat == GC_PSX)
		return access(sys_path("/usr/local/bin/luxpsx"), X_OK) == 0 &&
		       access(sys_path(m->core_file), X_OK) == 0;
	return access(sys_path("/usr/local/bin/luxretro"), X_OK) == 0 &&
	       access(sys_path(m->core_file), R_OK) == 0;
}

static void trim_s(char *s)
{
	char *e = s + strlen(s);
	while (e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t'))
		*--e = 0;
}

static int ext_match(const char *name, const char *exts)
{
	const char *dot = strrchr(name, '.');
	if (!dot || !exts || !*exts)
		return 0;
	char buf[16];
	size_t n = strlen(dot);
	if (n >= sizeof(buf))
		return 0;
	for (size_t i = 0; i <= n; i++)
		buf[i] = (char)tolower((unsigned char)dot[i]);
	const char *p = exts;
	while (*p) {
		while (*p == ' ') p++;
		const char *sp = strchr(p, ' ');
		size_t len = sp ? (size_t)(sp - p) : strlen(p);
		if (len == n && !strncmp(p, buf, len))
			return 1;
		p = sp ? sp + 1 : p + len;
	}
	return 0;
}

static void clean_title(const char *filename, char *out, size_t cap)
{
	snprintf(out, cap, "%s", filename);
	char *dot = strrchr(out, '.');
	if (dot && dot > out)
		*dot = 0;
	for (char *p = out; *p; p++)
		if (*p == '_') *p = ' ';
}

static int check_save_exists(const char *dir)
{
	char p[320];
	struct stat st;
	if (!dir || !dir[0]) return 0;
	snprintf(p, sizeof(p), "%s/resume.state", dir);
	if (!stat(sys_path(p), &st) && st.st_size > 0) return 1;
	snprintf(p, sizeof(p), "%s/save.srm", dir);
	if (!stat(sys_path(p), &st) && st.st_size > 0) return 1;
	snprintf(p, sizeof(p), "%s/card.srm", dir);
	if (!stat(sys_path(p), &st) && st.st_size > 0) return 1;
	return 0;
}

static int game_exists_id(const char *id)
{
	for (int i = 0; i < n_games; i++)
		if (!strcmp(GAMES[i].id, id))
			return 1;
	return 0;
}

/* Parse .app entries in /usr/share/luxmips/apps with Category=Games (including PS1 presets). */
static void scan_native_and_presets(const char *lang)
{
	glob_t g;
	char pat[512];
	snprintf(pat, sizeof(pat), "%s", sys_path("/usr/share/luxmips/apps/*.app"));
	if (glob(pat, 0, NULL, &g))
		return;
	for (size_t i = 0; i < g.gl_pathc && n_games < MAX_GAMES; i++) {
		FILE *f = fopen(g.gl_pathv[i], "r");
		if (!f) continue;
		char line[512], name[96] = "", comment[256] = "", exec[160] = "", cat[32] = "", needs[160] = "";
		int pn = -1, pc = -1, leave = 0, remote = 0, pad = 1;
		while (fgets(line, sizeof(line), f)) {
			char *eq, *k = line, loc[8] = "";
			int p = 0;
			trim_s(line);
			if (!*k || *k == '#' || !(eq = strchr(k, '='))) continue;
			*eq++ = 0;
			char *br = strchr(k, '[');
			if (br) {
				sscanf(br + 1, "%7[^]]", loc);
				*br = 0;
				if (!(p = app_lang_rank(loc, lang))) continue;	/* another language */
			}
			if (!strcmp(k, "Name") && p >= pn) { snprintf(name, sizeof(name), "%s", eq); pn = p; }
			else if (!strcmp(k, "Comment") && p >= pc) { snprintf(comment, sizeof(comment), "%s", eq); pc = p; }
			else if (!strcmp(k, "Exec")) snprintf(exec, sizeof(exec), "%s", eq);
			else if (!strcmp(k, "Category")) snprintf(cat, sizeof(cat), "%s", eq);
			else if (!strcmp(k, "Needs")) snprintf(needs, sizeof(needs), "%s", eq);
			else if (!strcmp(k, "Remote")) remote = !strcasecmp(eq, "yes");
			else if (!strcmp(k, "Pad")) pad = !strcasecmp(eq, "yes");
			else if (!strcmp(k, "Leave")) leave = !strcmp(eq, "hold-back") ? 1 : !strcmp(eq, "hold-menu") ? 2 : 0;
		}
		fclose(f);
		if (!name[0] || !exec[0] || strcasecmp(cat, "Games"))
			continue;
		const char *base = strrchr(g.gl_pathv[i], '/');
		base = base ? base + 1 : g.gl_pathv[i];
		struct game_entry *e = &GAMES[n_games];
		memset(e, 0, sizeof(*e));
		snprintf(e->id, sizeof(e->id), "app:%s", base);
		if (game_exists_id(e->id)) continue;
		snprintf(e->name, sizeof(e->name), "%s", name);
		snprintf(e->comment, sizeof(e->comment), "%s", comment[0] ? comment : I("games.native_game"));
		snprintf(e->exec, sizeof(e->exec), "%s", exec);
		snprintf(e->needs, sizeof(e->needs), "%s", needs);
		e->remote = remote;
		e->pad = pad;
		e->leave_hold = leave;
		if (strstr(exec, "luxpsx")) {
			e->cat = GC_PSX;
			if (strstr(exec, "hp1"))
				snprintf(e->save_dir, sizeof(e->save_dir), "/var/lib/luxmips/psx/hp1");
			else if (strstr(exec, "hp2"))
				snprintf(e->save_dir, sizeof(e->save_dir), "/var/lib/luxmips/psx/hp2");
			e->has_save = check_save_exists(e->save_dir);
		} else {
			e->cat = GC_NATIVE;
		}
		struct stat st;
		if (needs[0] && stat(sys_path(needs), &st))
			e->needs_missing = 1;
		char prog[160] = "";
		sscanf(exec, "%159s", prog);
		if (prog[0] == '/' && access(sys_path(prog), X_OK))
			e->needs_missing = 2;
		e->ready = !e->needs_missing;
		n_games++;
	}
	globfree(&g);
}

static void scan_rom_dir(int cat, const char *dir_abs, const char *subdir_tag)
{
	const struct game_cat_info *m = game_cat_meta(cat);
	DIR *d = opendir(sys_path(dir_abs));
	struct dirent *de;
	if (!d) return;
	int core_ok = games_core_ready(cat);
	while ((de = readdir(d)) && n_games < MAX_GAMES) {
		if (de->d_name[0] == '.') continue;
		if (!ext_match(de->d_name, m->exts)) continue;
		/* Avoid duplicating hp1/hp2 presets if already added from hp1.app/hp2.app */
		if (cat == GC_PSX && (!strcasecmp(de->d_name, "hp1.cue") || !strcasecmp(de->d_name, "hp2.cue")))
			continue;
		char full[256];
		snprintf(full, sizeof(full), "%s/%s", dir_abs, de->d_name);
		struct stat st;
		if (stat(sys_path(full), &st) || !S_ISREG(st.st_mode)) continue;
		char stem[64];
		clean_title(de->d_name, stem, sizeof(stem));
		char id[96];
		snprintf(id, sizeof(id), "%s:%s", m->rom_dir, stem);
		if (game_exists_id(id)) continue;

		struct game_entry *e = &GAMES[n_games++];
		memset(e, 0, sizeof(*e));
		snprintf(e->id, sizeof(e->id), "%s", id);
		snprintf(e->name, sizeof(e->name), "%s", stem);
		snprintf(e->comment, sizeof(e->comment), "%s \xc2\xb7 %s (%s)", m->name, m->core_name, subdir_tag);
		snprintf(e->rom, sizeof(e->rom), "%s", full);
		snprintf(e->core, sizeof(e->core), "%s", m->core_file);
		if (cat == GC_PSX)
			snprintf(e->save_dir, sizeof(e->save_dir), "/var/lib/luxmips/psx/%s", stem);
		else
			snprintf(e->save_dir, sizeof(e->save_dir), "/var/lib/luxmips/saves/%s/%s", m->rom_dir, stem);
		e->cat = cat;
		e->size = st.st_size;
		e->remote = 1;
		e->pad = 1;
		e->leave_hold = 2;
		e->has_save = check_save_exists(e->save_dir);
		e->ready = core_ok;
		e->needs_missing = core_ok ? 0 : 2;
	}
	closedir(d);
}

static void scan_retro_roots(void)
{
	static const struct { int cat; const char *sub; } dirs[] = {
		{ GC_PSX,  "psx" },
		{ GC_PSX,  "ps1" },
		{ GC_NES,  "nes" },
		{ GC_SNES, "snes" },
		{ GC_GBA,  "gba" },
		{ GC_GB,   "gb" },
		{ GC_GB,   "gbc" },
		{ GC_MD,   "md" },
		{ GC_MD,   "megadrive" },
		{ GC_MD,   "genesis" },
		{ GC_MD,   "sms" },
	};
	char path[256];
	for (unsigned i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
		snprintf(path, sizeof(path), "/root/roms/%s", dirs[i].sub);
		scan_rom_dir(dirs[i].cat, path, I("games.internal"));
		snprintf(path, sizeof(path), "/mnt/stick/roms/%s", dirs[i].sub);
		scan_rom_dir(dirs[i].cat, path, "USB");
		snprintf(path, sizeof(path), "/mnt/stick/ROMs/%s", dirs[i].sub);
		scan_rom_dir(dirs[i].cat, path, "USB");
	}
	/* Also scan mounted removable drives under /media/<label>/roms/<sys> */
	DIR *md = opendir(sys_path("/media"));
	struct dirent *me;
	while (md && (me = readdir(md))) {
		if (me->d_name[0] == '.') continue;
		for (unsigned i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
			snprintf(path, sizeof(path), "/media/%s/roms/%s", me->d_name, dirs[i].sub);
			scan_rom_dir(dirs[i].cat, path, me->d_name);
		}
	}
	if (md) closedir(md);
}

static void load_recent(void)
{
	FILE *f = fopen(sys_path("/var/lib/luxmips/games-recent"), "r");
	if (!f) return;
	char line[160];
	while (fgets(line, sizeof(line), f)) {
		long ts = 0;
		char id[96] = "";
		if (sscanf(line, "%ld %95[^\r\n]", &ts, id) == 2) {
			for (int i = 0; i < n_games; i++)
				if (!strcmp(GAMES[i].id, id))
					GAMES[i].last_played = ts;
		}
	}
	fclose(f);
}

/* Games > Luanti: one row per world (luxcdb's worlds.tsv), after "Get games…" and "New world…" */
static int is_action(const struct game_entry *g)
{
	return !strncmp(g->id, "luanti:@", 8);
}

static void luanti_entry(const char *id, const char *name, const char *comment)
{
	struct game_entry *e;

	if (n_games >= MAX_GAMES)
		return;
	e = &GAMES[n_games++];
	memset(e, 0, sizeof(*e));
	snprintf(e->id, sizeof(e->id), "%s", id);
	snprintf(e->name, sizeof(e->name), "%s", name);
	snprintf(e->comment, sizeof(e->comment), "%s", comment);
	e->cat = GC_LUANTI;
	e->ready = 1;
	e->remote = e->pad = 1;
	e->leave_hold = 2;
}

static void scan_luanti(void)
{
	if (!lx_available())
		return;
	luanti_entry("luanti:@get", I("games.luanti.get"), I("games.luanti.get_sub"));
	luanti_entry("luanti:@new", I("games.luanti.new"), I("games.luanti.new_sub"));
	lx_load_local();
	for (int i = 0; i < lx_n_worlds && n_games < MAX_GAMES; i++) {
		const struct lx_world *w = &lx_worlds[i];
		struct game_entry *e;
		char id[96];
		int ok = 1;

		for (const char *p = w->folder; *p; p++)	/* folders luxcdb or luxanti-run made */
			ok &= (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-';
		if (!ok || !w->folder[0])
			continue;
		snprintf(id, sizeof(id), "luanti:%s", w->folder);
		luanti_entry(id, w->name[0] ? w->name : w->folder, w->game_title);
		e = &GAMES[n_games - 1];
		snprintf(e->exec, sizeof(e->exec), "LUXANTI_WORLD='%s' /usr/local/bin/luxanti-run", w->folder);
		snprintf(e->needs, sizeof(e->needs), "%s (Get games)", w->game_title[0] ? w->game_title : w->gameid);
		e->has_save = 1;
		if (!w->present) {
			e->ready = 0;
			e->needs_missing = 1;
		}
	}
}

static int game_cmp(const void *x, const void *y)
{
	const struct game_entry *a = x, *b = y;
	if (a->cat != b->cat) return a->cat - b->cat;
	if (is_action(a) != is_action(b)) return is_action(b) - is_action(a);
	if (is_action(a)) return strcmp(a->id, b->id);	/* @get before @new */
	return strcasecmp(a->name, b->name);
}

void games_scan(const char *lang)
{
	n_games = 0;
	scan_native_and_presets(lang ? lang : "en");
	scan_retro_roots();
	scan_luanti();
	if (n_games > 1)
		qsort(GAMES, (size_t)n_games, sizeof(GAMES[0]), game_cmp);
	load_recent();
	games_scanned = 1;
}

static int cmp_recent_idx(const void *x, const void *y)
{
	int a = *(const int *)x, b = *(const int *)y;
	if (GAMES[b].last_played != GAMES[a].last_played)
		return GAMES[b].last_played > GAMES[a].last_played ? 1 : -1;
	return strcasecmp(GAMES[a].name, GAMES[b].name);
}

int games_list_cat(int cat, int *out_idx, int max_out)
{
	int n = 0;
	for (int i = 0; i < n_games && n < max_out; i++) {
		if ((cat == GC_ALL && !is_action(&GAMES[i])) ||
		    (cat == GC_RECENT && GAMES[i].last_played > 0) ||
		    GAMES[i].cat == cat)
			out_idx[n++] = i;
	}
	if (cat == GC_RECENT && n > 1)
		qsort(out_idx, (size_t)n, sizeof(out_idx[0]), cmp_recent_idx);
	return n;
}

int games_cat_count(int cat)
{
	int n = 0;
	for (int i = 0; i < n_games; i++) {
		if ((cat == GC_ALL && !is_action(&GAMES[i])) ||
		    (cat == GC_RECENT && GAMES[i].last_played > 0) ||
		    GAMES[i].cat == cat)
			n++;
	}
	return n;
}

void games_mark_played(const struct game_entry *g)
{
	if (!g) return;
	long now = (long)time(NULL);
	for (int i = 0; i < n_games; i++)
		if (!strcmp(GAMES[i].id, g->id))
			GAMES[i].last_played = now;
	char tmp[320];
	snprintf(tmp, sizeof(tmp), "%s.tmp", sys_path("/var/lib/luxmips/games-recent"));
	FILE *f = fopen(tmp, "w");
	if (!f) return;
	for (int i = 0; i < n_games; i++)
		if (GAMES[i].last_played > 0)
			fprintf(f, "%ld %s\n", GAMES[i].last_played, GAMES[i].id);
	fclose(f);
	rename(tmp, sys_path("/var/lib/luxmips/games-recent"));
}

static void sh_quote(const char *s, char *out, size_t cap)
{
	size_t j = 0;
	if (cap < 3) { if (cap) out[0] = 0; return; }
	out[j++] = '\'';
	for (; *s && j + 5 < cap; s++) {
		if (*s == '\'') {
			memcpy(out + j, "'\\''", 4);
			j += 4;
		} else {
			out[j++] = *s;
		}
	}
	out[j++] = '\'';
	out[j] = 0;
}

void games_build_app(const struct game_entry *g, int fresh, int audio, int aspect,
                     struct app *out)
{
	static const char *const asp_arg[3] = { "auto", "4:3", "fill" };
	memset(out, 0, sizeof(*out));
	snprintf(out->name, sizeof(out->name), "%s", g->name);
	snprintf(out->comment, sizeof(out->comment), "%s", g->comment);
	snprintf(out->category, sizeof(out->category), "Games");
	snprintf(out->file, sizeof(out->file), "%s", g->id);
	out->remote = g->remote;
	out->pad = g->pad;
	out->leave_hold = g->leave_hold;
	if (g->exec[0]) {
		if (g->cat == GC_PSX) {
			snprintf(out->exec, sizeof(out->exec), "%s%s%s", g->exec,
			         fresh ? " --fresh" : "", audio ? " --audio" : "");
		} else {
			snprintf(out->exec, sizeof(out->exec), "%s", g->exec);
		}
	} else if (g->cat == GC_PSX) {
		char qrom[320];
		sh_quote(g->rom, qrom, sizeof(qrom));
		snprintf(out->exec, sizeof(out->exec), "/usr/local/bin/luxpsx %s%s%s",
		         qrom, fresh ? " --fresh" : "", audio ? " --audio" : "");
	} else {
		char qcore[240], qrom[320], qsave[320];
		/* A command cut short would reach the shell as another command. */
		_Static_assert(sizeof(out->exec) > sizeof(qcore) + sizeof(qrom) + sizeof(qsave) + 72,
		               "the whole emulator command fits Exec");
		sh_quote(g->core, qcore, sizeof(qcore));
		sh_quote(g->rom, qrom, sizeof(qrom));
		sh_quote(g->save_dir, qsave, sizeof(qsave));
		snprintf(out->exec, sizeof(out->exec),
		         "/usr/local/bin/luxretro %s %s --save-dir %s --aspect %s --audio %d%s",
		         qcore, qrom, qsave, asp_arg[aspect >= 0 && aspect < 3 ? aspect : 0],
		         audio ? 1 : 0, fresh ? " --fresh" : "");
	}
}
