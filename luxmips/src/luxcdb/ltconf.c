/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb: Luanti settings files, read and rewritten the way src/settings.cpp does. */
#define _GNU_SOURCE
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "cdb_util.h"
#include "ltconf.h"

struct item {
	char *raw;	/* the original text of the item (one or more lines, each ending in '\n'
			   except perhaps the file's last) */
	char *key;	/* NULL: a comment, blank, invalid line, group or the end tag */
	char *value;
	int end_tag;
};
struct ltconf {
	struct item *it;
	int n, cap;
	char *end_tag;
};

static char *dupn(const char *s, size_t n)
{
	char *p = malloc(n + 1);

	if (p) {
		memcpy(p, s, n);
		p[n] = 0;
	}
	return p;
}

/* trim as Luanti's trim(): isspace at both ends */
static void trim_span(const char **s, size_t *n)
{
	while (*n && isspace((unsigned char)**s))
		(*s)++, (*n)--;
	while (*n && isspace((unsigned char)(*s)[*n - 1]))
		(*n)--;
}

static int add(struct ltconf *c, char *raw, char *key, char *value, int end_tag)
{
	if (!raw || (key && !value) || (value && !key)) {
		free(raw); free(key); free(value);
		return -1;
	}
	if (c->n == c->cap) {
		int nc = c->cap ? c->cap * 2 : 16;
		struct item *ni = realloc(c->it, (size_t)nc * sizeof(*ni));

		if (!ni) {
			free(raw); free(key); free(value);
			return -1;
		}
		c->it = ni;
		c->cap = nc;
	}
	c->it[c->n++] = (struct item){ raw, key, value, end_tag };
	return 0;
}

void ltconf_free(struct ltconf *c)
{
	if (!c)
		return;
	for (int i = 0; i < c->n; i++) {
		free(c->it[i].raw);
		free(c->it[i].key);
		free(c->it[i].value);
	}
	free(c->it);
	free(c->end_tag);
	free(c);
}

struct ltconf *ltconf_parse(const char *text, size_t len, const char *end_tag)
{
	struct ltconf *c = calloc(1, sizeof(*c));
	size_t pos = 0;

	if (!c || len > LTCONF_MAX_FILE || memchr(text, 0, len))
		goto bad;
	if (end_tag && !(c->end_tag = strdup(end_tag)))
		goto bad;
	while (pos < len) {
		const char *line = text + pos, *nl = memchr(line, '\n', len - pos);
		size_t ll = nl ? (size_t)(nl - line) : len - pos, rawl = ll + (nl != NULL);
		const char *t = line, *eq;
		size_t tl = ll;

		if (ll > LTCONF_MAX_LINE)
			goto bad;
		trim_span(&t, &tl);
		eq = tl ? memchr(t, '=', tl) : NULL;
		if (!tl || t[0] == '#' || !eq) {
			int is_end = c->end_tag && tl == strlen(c->end_tag) && !memcmp(t, c->end_tag, tl);

			if (add(c, dupn(line, rawl), NULL, NULL, is_end))
				goto bad;
			pos += rawl;
			if (is_end)
				break;	/* Luanti stops at the end tag; what follows is dropped on rewrite */
			continue;
		}
		{
			const char *k = t, *v = eq + 1;
			size_t kl = (size_t)(eq - t), vl = tl - kl - 1;

			trim_span(&k, &kl);
			trim_span(&v, &vl);
			if (vl == 1 && v[0] == '{') {	/* a group: kept as it is, up to its "}" */
				int depth = 1;
				size_t start = pos;

				pos += rawl;
				while (pos < len && depth) {
					const char *l2 = text + pos, *n2 = memchr(l2, '\n', len - pos), *t2 = l2;
					size_t ll2 = n2 ? (size_t)(n2 - l2) : len - pos, tl2 = ll2;

					if (ll2 > LTCONF_MAX_LINE)
						goto bad;
					trim_span(&t2, &tl2);
					if (tl2 == 1 && t2[0] == '}')
						depth--;
					else if (tl2 >= 1 && t2[tl2 - 1] == '{' && memchr(t2, '=', tl2))
						depth++;
					pos += ll2 + (n2 != NULL);
				}
				if (add(c, dupn(text + start, pos - start), NULL, NULL, 0))
					goto bad;
				continue;
			}
			if (vl == 3 && !memcmp(v, "\"\"\"", 3)) {	/* multi-line value */
				size_t start = pos, vstart, vend;
				int closed = 0;

				pos += rawl;
				vstart = vend = pos;
				while (pos < len) {
					const char *l2 = text + pos, *n2 = memchr(l2, '\n', len - pos);
					size_t ll2 = n2 ? (size_t)(n2 - l2) : len - pos;

					if (ll2 > LTCONF_MAX_LINE)
						goto bad;
					if (ll2 == 3 && !memcmp(l2, "\"\"\"", 3)) {
						vend = pos;
						pos += ll2 + (n2 != NULL);
						closed = 1;
						break;
					}
					pos += ll2 + (n2 != NULL);
					vend = pos;
				}
				if (!closed)
					vend = pos;
				if (vend > vstart && text[vend - 1] == '\n' && closed)
					vend--;	/* the value has no trailing newline */
				if (add(c, dupn(text + start, pos - start), dupn(k, kl), dupn(text + vstart, vend - vstart), 0))
					goto bad;
				continue;
			}
			if (add(c, dupn(line, rawl), dupn(k, kl), dupn(v, vl), 0))
				goto bad;
			pos += rawl;
		}
	}
	return c;
bad:
	ltconf_free(c);
	return NULL;
}

struct ltconf *ltconf_read_at(int dirfd, const char *name, const char *end_tag, int *missing)
{
	size_t len = 0;
	char *buf = cdb_read_at(dirfd, name, LTCONF_MAX_FILE, &len);
	struct ltconf *c;

	if (missing)
		*missing = 0;
	if (!buf) {
		if (cdb_exists_at(dirfd, name))
			return NULL;	/* there, but too large or unreadable */
		if (missing)
			*missing = 1;
		return ltconf_parse("", 0, end_tag);
	}
	c = ltconf_parse(buf, len, end_tag);
	free(buf);
	return c;
}

const char *ltconf_get(const struct ltconf *c, const char *key)
{
	for (int i = c->n - 1; i >= 0; i--)
		if (c->it[i].key && !strcmp(c->it[i].key, key))
			return c->it[i].value;
	return NULL;
}

int ltconf_get_bool(const struct ltconf *c, const char *key, int def)
{
	const char *v = ltconf_get(c, key);

	if (!v)
		return def;
	/* Luanti's is_yes(): "true", "yes", "on" or a non-zero number */
	if (!strcasecmp(v, "true") || !strcasecmp(v, "yes") || !strcasecmp(v, "on"))
		return 1;
	return atoi(v) != 0;
}

static int valid_name(const char *k)
{
	if (!*k || strlen(k) > 256)
		return 0;
	for (const char *p = k; *p; p++)
		if (isspace((unsigned char)*p) || *p == '=' || *p == '"' || *p == '{' || *p == '}' || *p == '#' ||
		    (unsigned char)*p < 0x20)
			return 0;
	return 1;
}

static char *entry_text(const char *key, const char *value)
{
	size_t n = strlen(key) + strlen(value) + 16;
	char *s = malloc(n);

	if (!s)
		return NULL;
	if (strchr(value, '\n'))
		snprintf(s, n, "%s = \"\"\"\n%s\n\"\"\"\n", key, value);
	else
		snprintf(s, n, "%s = %s\n", key, value);
	return s;
}

int ltconf_set(struct ltconf *c, const char *key, const char *value)
{
	int found = 0, i, at;
	size_t vl = strlen(value);

	if (!valid_name(key) || vl > LTCONF_MAX_LINE - 300 || strstr(value, "\n\"\"\"") || memchr(value, '\r', vl))
		return -1;
	for (i = 0; i < c->n; i++) {
		struct item *it = &c->it[i];
		char *raw, *nv;

		if (!it->key || strcmp(it->key, key))
			continue;
		found = 1;
		if (!strcmp(it->value, value))
			continue;	/* unchanged: Luanti keeps the line as it is */
		if (!(raw = entry_text(key, value)) || !(nv = strdup(value))) {
			free(raw);
			return -1;
		}
		free(it->raw);
		free(it->value);
		it->raw = raw;
		it->value = nv;
	}
	if (found)
		return 0;
	/* a new key: before the end tag, else at the end; the line before gets its newline */
	for (at = c->n; at > 0 && c->it[at - 1].end_tag; at--)
		;
	if (at > 0) {
		struct item *prev = &c->it[at - 1];
		size_t pl = strlen(prev->raw);

		if (pl && prev->raw[pl - 1] != '\n') {
			char *r = realloc(prev->raw, pl + 2);

			if (!r)
				return -1;
			r[pl] = '\n';
			r[pl + 1] = 0;
			prev->raw = r;
		}
	}
	{
		char *raw = entry_text(key, value);

		if (add(c, raw, strdup(key), strdup(value), 0))
			return -1;
		if (at < c->n - 1) {	/* move it before the end tag */
			struct item tmp = c->it[c->n - 1];

			memmove(&c->it[at + 1], &c->it[at], (size_t)(c->n - 1 - at) * sizeof(tmp));
			c->it[at] = tmp;
		}
	}
	return 0;
}

char *ltconf_text(const struct ltconf *c, size_t *len)
{
	size_t n = 0, o = 0;
	int has_end = 0;
	char *s;

	for (int i = 0; i < c->n; i++) {
		n += strlen(c->it[i].raw);
		has_end |= c->it[i].end_tag;
	}
	n += (c->end_tag ? strlen(c->end_tag) : 0) + 3;
	s = malloc(n);
	if (!s)
		return NULL;
	for (int i = 0; i < c->n; i++) {
		size_t l = strlen(c->it[i].raw);

		memcpy(s + o, c->it[i].raw, l);
		o += l;
	}
	if (c->end_tag && !has_end) {	/* Luanti appends the end tag when the file had none */
		if (o && s[o - 1] != '\n')
			s[o++] = '\n';
		memcpy(s + o, c->end_tag, strlen(c->end_tag));
		o += strlen(c->end_tag);
		s[o++] = '\n';
	}
	s[o] = 0;
	if (len)
		*len = o;
	return s;
}

int ltconf_write_at(const struct ltconf *c, int dirfd, const char *name)
{
	size_t len;
	char *s = ltconf_text(c, &len);
	int r;

	if (!s)
		return -1;
	r = cdb_write_at(dirfd, name, s, len, 0);
	free(s);
	return r;
}

int ltconf_item(const struct ltconf *c, int i, const char **key, const char **value)
{
	int k = 0;

	for (int j = 0; j < c->n; j++) {
		if (!c->it[j].key)
			continue;
		if (k++ == i) {
			*key = c->it[j].key;
			*value = c->it[j].value;
			return 1;
		}
	}
	return 0;
}
