/* SPDX-License-Identifier: GPL-2.0-only */
/* LuxMenu i18n: external UTF-8 .lang catalogs + on-demand .lxf glyph packs.
 *
 * File format for <code>.lang (plain UTF-8 text, contributor-friendly), here from de.lang:
 *   # comments and blank lines are ignored
 *   @code = de
 *   @name = Deutsch
 *   @rtl = 0
 *   @order = 40
 *   home.cast = Übertragen
 *   ...
 *
 * Optional glyph pack <code>.lxf uses the exact LMD2 FONT block format from
 * luxmenu.dat (LZ4-compressed). Only the active language's .lxf and the tiny
 * _names.lxf (for native endonyms in the language picker) live in RAM. */
#include "i18n.h"
#include "settings_file.h"
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char lang_pref_path[] = "/var/lib/luxmips/lang";

/* ---------------------------------------------------------------- string table */
#define HT_CAP 2048 /* power of 2; ~700 keys (2026-12-05) -> load factor ~0.34 */

struct hslot {
	uint32_t hash;
	const char *key;
	const char *val;
};

struct catalog {
	char *arena;
	size_t used, cap;
	struct hslot ht[HT_CAP];
};

static struct catalog cat_en;
static struct catalog cat_cur;

static uint32_t fnv1a(const char *s)
{
	uint32_t h = 2166136261u;
	while (*s) {
		h ^= (uint8_t)*s++;
		h *= 16777619u;
	}
	return h ? h : 1u;
}

static void cat_clear(struct catalog *c)
{
	free(c->arena);
	c->arena = NULL;
	c->used = c->cap = 0;
	memset(c->ht, 0, sizeof(c->ht));
}

static const char *cat_intern(struct catalog *c, const char *s, size_t n)
{
	if (c->used + n + 1 > c->cap)
		return NULL;
	char *p = c->arena + c->used;
	memcpy(p, s, n);
	p[n] = '\0';
	c->used += n + 1;
	return p;
}

static void cat_put(struct catalog *c, const char *k, size_t kn,
		    const char *v, size_t vn)
{
	const char *ki = cat_intern(c, k, kn);
	const char *vi = cat_intern(c, v, vn);
	if (!ki || !vi)
		return;
	uint32_t h = fnv1a(ki);
	uint32_t idx = h & (HT_CAP - 1);
	for (int probe = 0; probe < HT_CAP; probe++) {
		struct hslot *sl = &c->ht[idx];
		if (!sl->hash || (sl->hash == h && !strcmp(sl->key, ki))) {
			sl->hash = h;
			sl->key = ki;
			sl->val = vi;
			return;
		}
		idx = (idx + 1) & (HT_CAP - 1);
	}
}

static const char *cat_get(const struct catalog *c, const char *key, uint32_t h)
{
	uint32_t idx = h & (HT_CAP - 1);
	for (int probe = 0; probe < HT_CAP; probe++) {
		const struct hslot *sl = &c->ht[idx];
		if (!sl->hash)
			return NULL;
		if (sl->hash == h && !strcmp(sl->key, key))
			return sl->val;
		idx = (idx + 1) & (HT_CAP - 1);
	}
	return NULL;
}

static size_t unescape(const char *src, size_t len, char *dst, size_t cap)
{
	size_t o = 0;
	for (size_t i = 0; i < len && o + 1 < cap; i++) {
		if (src[i] == '\\' && i + 1 < len) {
			char nxt = src[++i];
			if (nxt == 'n') dst[o++] = '\n';
			else if (nxt == 't') dst[o++] = '\t';
			else if (nxt == '\\') dst[o++] = '\\';
			else dst[o++] = nxt;
		} else {
			dst[o++] = src[i];
		}
	}
	dst[o] = '\0';
	return o;
}

static void trim_span(const char *s, size_t *a, size_t *b)
{
	while (*a < *b && (s[*a] == ' ' || s[*a] == '\t' || s[*a] == '\r'))
		(*a)++;
	while (*b > *a && (s[*b - 1] == ' ' || s[*b - 1] == '\t' || s[*b - 1] == '\r' || s[*b - 1] == '\n'))
		(*b)--;
}

static int parse_lang_file(const char *path, struct i18n_lang *meta,
			   struct catalog *cat)
{
	FILE *f = fopen(path, "rb");
	struct stat st;
	if (!f || fstat(fileno(f), &st) || st.st_size <= 0 || st.st_size > 262144) {
		if (f) fclose(f);
		return -1;
	}
	if (cat) {
		cat_clear(cat);
		cat->cap = (size_t)st.st_size + 4096;
		cat->arena = malloc(cat->cap);
		if (!cat->arena) {
			fclose(f);
			return -1;
		}
	}
	char line[1024], un[1024];
	int line_no = 0;
	while (fgets(line, sizeof(line), f)) {
		const char *p = line;
		size_t len = strlen(line);
		if (line_no++ == 0 && len >= 3 && (uint8_t)p[0] == 0xEF &&
		    (uint8_t)p[1] == 0xBB && (uint8_t)p[2] == 0xBF) {
			p += 3;
			len -= 3;
		}
		size_t a = 0, b = len;
		trim_span(p, &a, &b);
		if (a >= b || p[a] == '#')
			continue;
		const char *eq = memchr(p + a, '=', b - a);
		if (!eq)
			continue;
		size_t ka = a, kb = (size_t)(eq - p);
		size_t va = (size_t)(eq - p) + 1, vb = b;
		trim_span(p, &ka, &kb);
		trim_span(p, &va, &vb);
		if (ka >= kb)
			continue;
		if (p[ka] == '@') {
			if (meta) {
				size_t vn = unescape(p + va, vb - va, un, sizeof(un));
				(void)vn;
				if (kb - ka == 5 && !memcmp(p + ka, "@code", 5))
					snprintf(meta->code, sizeof(meta->code), "%s", un);
				else if (kb - ka == 5 && !memcmp(p + ka, "@name", 5))
					snprintf(meta->name, sizeof(meta->name), "%s", un);
				else if (kb - ka == 4 && !memcmp(p + ka, "@rtl", 4))
					meta->rtl = atoi(un) != 0;
				else if (kb - ka == 6 && !memcmp(p + ka, "@order", 6))
					meta->order = atoi(un);
			}
		} else if (cat) {
			size_t vn = unescape(p + va, vb - va, un, sizeof(un));
			cat_put(cat, p + ka, kb - ka, un, vn);
		} else if (meta && meta->code[0] && meta->name[0]) {
			/* Header-only scan during directory discovery: stop once keys start. */
			break;
		}
	}
	fclose(f);
	return 0;
}

/* ---------------------------------------------------------------- .lxf font pack */
static const char *const pack_fn_names[FN_COUNT] = {
	"i18sb", "i22", "i22sb", "i24", "i24sb", "i28", "i28sb",
	"i36", "i36sb", "i52sb", "c92", "c196", "m22", "m24"
};

struct lxf_pack {
	struct font fonts[FN_COUNT];
	uint8_t *bufs[FN_COUNT];
	int has[FN_COUNT];
};

static struct lxf_pack pack_lang;
static struct lxf_pack pack_names;

static inline uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t rd32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void lxf_unload(struct lxf_pack *pk)
{
	for (int i = 0; i < FN_COUNT; i++) {
		free(pk->bufs[i]);
		pk->bufs[i] = NULL;
		pk->has[i] = 0;
		memset(&pk->fonts[i], 0, sizeof(pk->fonts[i]));
	}
}

static int fn_index_by_name(const char *name)
{
	for (int i = 0; i < FN_COUNT; i++)
		if (!strcmp(pack_fn_names[i], name))
			return i;
	return -1;
}

static int lxf_load(struct lxf_pack *pk, const char *path)
{
	lxf_unload(pk);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	struct stat st;
	/* (zh-TW's pack is ~2.1 MiB with the whole menu, the Games hub and the Luanti store) */
	if (fd < 0 || fstat(fd, &st) || st.st_size < 8 || st.st_size > 4 * 1024 * 1024) {
		if (fd >= 0) close(fd);
		return -1;
	}
	uint8_t *file = malloc((size_t)st.st_size);
	if (!file) {
		close(fd);
		return -1;
	}
	ssize_t rd = 0;
	while (rd < st.st_size) {
		ssize_t r = read(fd, file + rd, (size_t)(st.st_size - rd));
		if (r <= 0) break;
		rd += r;
	}
	close(fd);
	if (rd != st.st_size || memcmp(file, "LMD2", 4)) {
		free(file);
		return -1;
	}
	uint32_t n = rd32(file + 4);
	if ((uint64_t)8 + (uint64_t)n * 44 > (uint64_t)st.st_size) {
		free(file);
		return -1;
	}
	const uint8_t *p = file + 8;
	for (uint32_t i = 0; i < n; i++, p += 44) {
		if (memcmp(p, "FONT", 4))
			continue;
		char name[24];
		memcpy(name, p + 4, 24);
		name[23] = '\0';
		int slot = fn_index_by_name(name);
		if (slot < 0)
			continue;
		uint32_t off = rd32(p + 28), raw = rd32(p + 32), stored = rd32(p + 36);
		int lz = (p[40] & 1) != 0;
		if (off > (uint32_t)st.st_size || stored > (uint32_t)st.st_size - off || raw < 12 || raw > 2 * 1024 * 1024)
			continue;
		uint8_t *data = malloc(raw + 4);
		if (!data)
			continue;
		if (lz ? lz4_decode(file + off, stored, data, raw) != (int)raw
		       : (stored != raw || (memcpy(data, file + off, raw), 0))) {
			free(data);
			continue;
		}
		struct font *f = &pk->fonts[slot];
		snprintf(f->name, sizeof(f->name), "%s", name);
		f->size = rd16(data);
		f->asc = rd16(data + 2);
		f->desc = rd16(data + 4);
		f->nglyph = rd16(data + 6);
		f->nkern = rd16(data + 8);
		size_t need = 12 + (size_t)f->nglyph * sizeof(struct glyph) + (size_t)f->nkern * 8;
		if (need > raw) {
			free(data);
			continue;
		}
		f->g = (const struct glyph *)(data + 12);
		f->kern = (const uint32_t *)(data + 12 + (size_t)f->nglyph * sizeof(struct glyph));
		f->bits = data + need;
		pk->bufs[slot] = data;
		pk->has[slot] = 1;
	}
	free(file);
	return 0;
}

/* ---------------------------------------------------------------- registry */
static char lang_dir[PATH_MAX];
static struct i18n_lang langs[I18N_MAX_LANGS];
static int nlangs;
static int cur_idx;

static int cmp_lang(const void *a, const void *b)
{
	const struct i18n_lang *x = a, *y = b;
	if (x->order != y->order)
		return x->order - y->order;
	return strcmp(x->code, y->code);
}

static void find_lang_dir(void)
{
	const char *candidates[3];
	candidates[0] = sys_path("/usr/share/luxmips/lang");
	candidates[1] = "lang";
	candidates[2] = "/usr/share/luxmips/lang";
	for (int i = 0; i < 3; i++) {
		char probe[PATH_MAX];
		snprintf(probe, sizeof(probe), "%s/en.lang", candidates[i]);
		if (access(probe, R_OK) == 0) {
			snprintf(lang_dir, sizeof(lang_dir), "%s", candidates[i]);
			return;
		}
	}
	snprintf(lang_dir, sizeof(lang_dir), "%s", candidates[0]);
}

static void scan_langs(void)
{
	nlangs = 0;
	DIR *d = opendir(lang_dir);
	if (!d)
		return;
	struct dirent *de;
	while ((de = readdir(d)) && nlangs < I18N_MAX_LANGS) {
		size_t n = strlen(de->d_name);
		if (n < 6 || strcmp(de->d_name + n - 5, ".lang"))
			continue;
		char full[PATH_MAX];
		snprintf(full, sizeof(full), "%s/%s", lang_dir, de->d_name);
		struct i18n_lang m;
		memset(&m, 0, sizeof(m));
		m.order = 500;
		snprintf(m.code, sizeof(m.code), "%.*s", (int)(n - 5), de->d_name);
		snprintf(m.name, sizeof(m.name), "%s", m.code);
		if (!parse_lang_file(full, &m, NULL))
			langs[nlangs++] = m;
	}
	closedir(d);
	if (nlangs > 1)
		qsort(langs, (size_t)nlangs, sizeof(langs[0]), cmp_lang);
}

static int find_idx(const char *code)
{
	if (!code || !code[0])
		return -1;
	for (int i = 0; i < nlangs; i++)
		if (!strcmp(langs[i].code, code))
			return i;
	/* Accept base prefix match, e.g. "zh" -> "zh-CN" */
	size_t n = strlen(code);
	for (int i = 0; i < nlangs; i++)
		if (!strncmp(langs[i].code, code, n) &&
		    (langs[i].code[n] == '-' || langs[i].code[n] == '_'))
			return i;
	return -1;
}

static void load_saved_lang(char *out, size_t cap)
{
	out[0] = '\0';
	FILE *f = fopen(sys_path(lang_pref_path), "r");
	if (!f)
		return;
	if (fgets(out, (int)cap, f))
		out[strcspn(out, " \t\r\n")] = '\0';
	fclose(f);
}

void i18n_init(const char *cli_lang)
{
	char path[PATH_MAX], saved[32];

	find_lang_dir();
	scan_langs();
	snprintf(path, sizeof(path), "%s/en.lang", lang_dir);
	parse_lang_file(path, NULL, &cat_en);
	snprintf(path, sizeof(path), "%s/_names.lxf", lang_dir);
	lxf_load(&pack_names, path);

	load_saved_lang(saved, sizeof(saved));
	const char *want = (cli_lang && cli_lang[0]) ? cli_lang
			 : saved[0]                  ? saved
			 : opt_lang[0]               ? opt_lang
						     : "en";
	if (i18n_set(want, 0) < 0)
		i18n_set("en", 0);
}

int i18n_set(const char *code, int persist)
{
	int idx = find_idx(code);
	if (idx < 0) {
		if (!strcmp(code, "en") && nlangs == 0) {
			snprintf(opt_lang, sizeof(opt_lang), "en");
			return 0;
		}
		return -1;
	}
	char path[PATH_MAX];
	if (!strcmp(langs[idx].code, "en")) {
		cat_clear(&cat_cur);
		lxf_unload(&pack_lang);
	} else {
		snprintf(path, sizeof(path), "%s/%s.lang", lang_dir, langs[idx].code);
		if (parse_lang_file(path, NULL, &cat_cur) < 0)
			return -1;
		snprintf(path, sizeof(path), "%s/%s.lxf", lang_dir, langs[idx].code);
		lxf_load(&pack_lang, path);
	}
	cur_idx = idx;
	snprintf(opt_lang, sizeof(opt_lang), "%s", langs[idx].code);
	gfx_clear_text_cache();
	if (persist) {
		char line[32];
		snprintf(line, sizeof(line), "%s\n", langs[idx].code);
		settings_save_text(lang_pref_path, line);
	}
	return 0;
}

int i18n_count(void) { return nlangs; }

const struct i18n_lang *i18n_info(int index)
{
	return (index >= 0 && index < nlangs) ? &langs[index] : NULL;
}

int i18n_current_index(void) { return cur_idx; }

const char *i18n_code(void)
{
	return (cur_idx >= 0 && cur_idx < nlangs) ? langs[cur_idx].code : "en";
}

const char *i18n_name(void)
{
	return (cur_idx >= 0 && cur_idx < nlangs) ? langs[cur_idx].name : "English";
}

const char *I(const char *key)
{
	if (!key || !*key)
		return "";
	uint32_t h = fnv1a(key);
	const char *v = cat_get(&cat_cur, key, h);
	if (v)
		return v;
	v = cat_get(&cat_en, key, h);
	return v ? v : key;
}

/* the on-screen keyboard's words (keyboard.c): the menu's own catalog */
const char *kb_text(const char *key)
{
	return key ? I(key) : "";
}

const struct font *i18n_font_overlay(int fn)
{
	return (fn >= 0 && fn < FN_COUNT && pack_lang.has[fn]) ? &pack_lang.fonts[fn] : NULL;
}

const struct font *i18n_font_names(int fn)
{
	return (fn >= 0 && fn < FN_COUNT && pack_names.has[fn]) ? &pack_names.fonts[fn] : NULL;
}
