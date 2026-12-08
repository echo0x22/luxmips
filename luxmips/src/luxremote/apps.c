/* SPDX-License-Identifier: GPL-2.0-only */
/* luxremote: the app entries the menu shows, /usr/share/luxmips/apps/NAME.app ("Key=Value"
 * lines; the format is LuxMenu's, luxmips/src/luxmenu/apps.c and README): Name, Name[CODE],
 * Comment, Comment[CODE] (CODE: a LuxMenu language, "de", "zh-CN", ...), Exec, Category, Icon,
 * Remote, Needs. "@console" is offered (we switch to tty1 as the menu does); "@ambient" is the
 * menu's own screen and is left out. */
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "lr.h"

static void trim(char *s)
{
	char *e = s + strlen(s);

	while (e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t'))
		*--e = 0;
}

/* a value into its field; one that does not fit is cut between characters, not inside one */
void lr_field(char *out, size_t cap, const char *v)
{
	size_t n = strlen(v);

	if (n >= cap)
		for (n = cap - 1; n && ((unsigned char)v[n] & 0xc0) == 0x80; n--)
			;
	memcpy(out, v, n);
	out[n] = 0;
}

static int parse(const char *path, struct lapp *a)
{
	FILE *f = fopen(path, "r");
	char line[512], prog[200];
	const char *b = strrchr(path, '/');
	struct stat st;

	if (!f)
		return -1;
	memset(a, 0, sizeof(*a));
	while (fgets(line, sizeof(line), f)) {
		char *eq;

		trim(line);
		if (line[0] == '#' || !(eq = strchr(line, '=')))
			continue;
		*eq++ = 0;
		if (!strcmp(line, "Name")) lr_field(a->name, sizeof(a->name), eq);
		else if (!strcmp(line, "Name[ru]")) lr_field(a->name_ru, sizeof(a->name_ru), eq);
		else if (!strcmp(line, "Comment")) lr_field(a->comment, sizeof(a->comment), eq);
		else if (!strcmp(line, "Comment[ru]")) lr_field(a->comment_ru, sizeof(a->comment_ru), eq);
		else if (!strcmp(line, "Exec")) snprintf(a->exec, sizeof(a->exec), "%s", eq);
		else if (!strcmp(line, "Category")) lr_field(a->cat, sizeof(a->cat), eq);
		else if (!strcmp(line, "Icon")) snprintf(a->icon, sizeof(a->icon), "%s", eq);
		else if (!strcmp(line, "Remote")) a->remote = !strcasecmp(eq, "yes");
		else if (!strcmp(line, "Needs") && eq[0] && stat(eq, &st)) a->ok = -1;
	}
	fclose(f);
	if (!a->name[0] || !a->exec[0] || !strcmp(a->exec, "@ambient"))
		return -1;
	snprintf(a->file, sizeof(a->file), "%s", b ? b + 1 : path);
	if (!a->cat[0])
		snprintf(a->cat, sizeof(a->cat), "Apps");
	if (!a->icon[0])
		snprintf(a->icon, sizeof(a->icon), "%s", strstr(a->exec, "doom") ? "flame" : !strcmp(a->exec, "@console") ? "terminal" :
			 !strcasecmp(a->cat, "Games") ? "games" : "apps");
	prog[0] = 0;
	sscanf(a->exec, "%199s", prog);
	a->ok = a->ok < 0 ? 0 : a->exec[0] == '@' || (prog[0] == '/' && !access(prog, X_OK)) || prog[0] != '/';
	return 0;
}

/* "Name[zh-CN]" with key "Name": the language code ("zh-CN"), or NULL for another key */
static const char *lang_of(char *k, const char *key)
{
	size_t n = strlen(key), i;
	char *e;

	if (strncmp(k, key, n) || k[n] != '[' || !(e = strchr(k + n, ']')) || e[1] || e - (k + n + 1) < 2 || e - (k + n + 1) > 8)
		return NULL;
	for (i = n + 1; k + i < e; i++)
		if (!((k[i] >= 'a' && k[i] <= 'z') || (k[i] >= 'A' && k[i] <= 'Z') || k[i] == '-'))
			return NULL;
	*e = 0;
	return k + n + 1;
}

void apps_texts(const struct lapp *a, int comment, void (*fn)(void *ctx, const char *code, const char *text), void *ctx)
{
	const char *key = comment ? "Comment" : "Name", *code;
	char path[400], line[512], v[160];
	FILE *f;

	if (a->builtin) {		/* the console of apps_list(): English and Russian (the page has its own words) */
		fn(ctx, "en", comment ? a->comment : a->name);
		fn(ctx, "ru", comment ? a->comment_ru : a->name_ru);
		return;
	}
	snprintf(path, sizeof(path), "%s/%s", p_apps, a->file);
	if (!(f = fopen(path, "r")))
		return;
	while (fgets(line, sizeof(line), f)) {
		char *eq;

		trim(line);
		if (line[0] == '#' || !(eq = strchr(line, '=')) || !eq[1])
			continue;
		*eq++ = 0;
		code = !strcmp(line, key) ? "en" : lang_of(line, key);
		if (!code)
			continue;
		lr_field(v, comment ? sizeof(a->comment) : sizeof(a->name), eq);
		fn(ctx, code, v);
	}
	fclose(f);
}

static int cmp(const void *x, const void *y)
{
	const struct lapp *a = x, *b = y;
	int c = strcasecmp(a->cat, b->cat);

	return c ? c : strcmp(a->file, b->file);
}

int apps_list(struct lapp *out, int max)
{
	glob_t g;
	size_t i;
	int n = 0, console = 0, has_term = 0;
	char pat[300];

	snprintf(pat, sizeof(pat), "%s/*.app", p_apps);
	if (!glob(pat, 0, NULL, &g)) {
		for (i = 0; i < g.gl_pathc && n < max - 1; i++)
			if (!parse(g.gl_pathv[i], &out[n])) {
				console |= !strcmp(out[n].exec, "@console");
				has_term |= strstr(out[n].exec, "luxterm") != NULL;
				n++;
			}
		globfree(&g);
	}
	if (!console && !has_term && n < max) {			/* fallback only when universal Terminal is absent */
		struct lapp *a = &out[n++];

		memset(a, 0, sizeof(*a));
		snprintf(a->file, sizeof(a->file), "console.app");
		snprintf(a->name, sizeof(a->name), "Console");
		snprintf(a->name_ru, sizeof(a->name_ru), "Консоль");
		snprintf(a->comment, sizeof(a->comment), "The text console on tty1, logged in as root.");
		snprintf(a->comment_ru, sizeof(a->comment_ru), "Текстовая консоль на tty1, вход как root.");
		snprintf(a->exec, sizeof(a->exec), "@console");
		snprintf(a->cat, sizeof(a->cat), "System");
		snprintf(a->icon, sizeof(a->icon), "terminal");
		a->ok = a->remote = a->builtin = 1;
	}
	qsort(out, (size_t)n, sizeof(*out), cmp);
	return n;
}
