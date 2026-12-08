/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb: JSON through jsmn (zserge/jsmn fdcef3eb, MIT, fetched by deps.sh). */
#define _GNU_SOURCE
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#define JSMN_STATIC
#define JSMN_STRICT
#include "jsmn.h"
#include "cdb_json.h"

struct cj_tok {
	jsmntok_t t;
};

/* nesting depth of the input, strings skipped; -1 on a string that does not end or on a comma
 * that jsmn would let through ([1,] {"a":1,} [,1]) */
static int max_depth(const char *s, size_t n)
{
	int d = 0, m = 0;
	char prev = 0;

	for (size_t i = 0; i < n; i++) {
		char c = s[i];

		if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
			continue;
		if (c == '"') {
			for (i++; i < n && s[i] != '"'; i++)
				if (s[i] == '\\')
					i++;
			if (i >= n)
				return -1;
		} else if (c == '{' || c == '[') {
			if (++d > m)
				m = d;
		} else if (c == '}' || c == ']') {
			if (prev == ',')
				return -1;
			d--;
		} else if (c == ',' && (prev == '[' || prev == '{' || prev == ',' || prev == ':' || !prev)) {
			return -1;
		}
		prev = c;
	}
	return m;
}

/* jsmn is lenient ({"a":} and [tru] pass): one root value, keys with exactly one value, and
 * literals and numbers as JSON has them */
static int valid_primitive(const char *s, const char *e)
{
	size_t n = (size_t)(e - s);

	if ((n == 4 && !memcmp(s, "true", 4)) || (n == 5 && !memcmp(s, "false", 5)) || (n == 4 && !memcmp(s, "null", 4)))
		return 1;
	if (s < e && *s == '-')
		s++;
	if (s == e || *s < '0' || *s > '9' || (*s == '0' && s + 1 < e && s[1] >= '0' && s[1] <= '9'))
		return 0;
	while (s < e && *s >= '0' && *s <= '9')
		s++;
	if (s < e && *s == '.') {
		if (++s == e || *s < '0' || *s > '9')
			return 0;
		while (s < e && *s >= '0' && *s <= '9')
			s++;
	}
	if (s < e && (*s == 'e' || *s == 'E')) {
		s++;
		if (s < e && (*s == '+' || *s == '-'))
			s++;
		if (s == e || *s < '0' || *s > '9')
			return 0;
		while (s < e && *s >= '0' && *s <= '9')
			s++;
	}
	return s == e;
}

static int check_value(const struct cj *j, int i)
{
	const jsmntok_t *t;
	int k;

	if (i < 0 || i >= j->n)
		return -1;
	t = &j->t[i].t;
	switch (t->type) {
	case JSMN_STRING:
		return t->size == 0 ? i + 1 : -1;
	case JSMN_PRIMITIVE:
		return valid_primitive(j->js + t->start, j->js + t->end) ? i + 1 : -1;
	case JSMN_ARRAY:
		k = i + 1;
		for (int m = 0; m < t->size && k >= 0; m++)
			k = check_value(j, k);
		return k;
	case JSMN_OBJECT:
		k = i + 1;
		for (int m = 0; m < t->size && k >= 0; m++) {
			if (k >= j->n || j->t[k].t.type != JSMN_STRING || j->t[k].t.size != 1)
				return -1;
			k = check_value(j, k + 1);
		}
		return k;
	default:
		return -1;
	}
}

int cj_parse(struct cj *j, const char *js, size_t len, struct cdb_error *e)
{
	jsmn_parser p;
	int n, depth;

	memset(j, 0, sizeof(*j));
	if (len > CJ_MAX_INPUT)
		return cdb_fail(e, "json", "answer too large (%zu bytes)", len);
	depth = max_depth(js, len);
	if (depth < 0 || depth > CJ_MAX_DEPTH)
		return cdb_fail(e, "json", "malformed answer (nesting)");
	jsmn_init(&p);
	n = jsmn_parse(&p, js, len, NULL, CJ_MAX_TOKENS);
	if (n <= 0 || n > CJ_MAX_TOKENS)
		return cdb_fail(e, "json", "malformed answer (%d)", n);
	j->t = calloc((size_t)n, sizeof(*j->t));
	if (!j->t)
		return cdb_fail(e, "memory", "no memory for %d JSON tokens", n);
	jsmn_init(&p);
	if (jsmn_parse(&p, js, len, &j->t[0].t, (unsigned)n) != n) {
		cj_free(j);
		return cdb_fail(e, "json", "malformed answer");
	}
	j->js = js;
	j->n = n;
	if (check_value(j, 0) != n) {
		cj_free(j);
		return cdb_fail(e, "json", "malformed answer");
	}
	return 0;
}

void cj_free(struct cj *j)
{
	free(j->t);
	j->t = NULL;
	j->n = 0;
}

int cj_type(const struct cj *j, int i)
{
	const jsmntok_t *t;

	if (i < 0 || i >= j->n)
		return 0;
	t = &j->t[i].t;
	switch (t->type) {
	case JSMN_OBJECT: return 'o';
	case JSMN_ARRAY: return 'a';
	case JSMN_STRING: return 's';
	case JSMN_PRIMITIVE:
		switch (j->js[t->start]) {
		case 'n': return 'n';
		case 't': case 'f': return 'b';
		default: return 'd';
		}
	default: return 0;
	}
}

int cj_size(const struct cj *j, int i)
{
	return i >= 0 && i < j->n ? j->t[i].t.size : 0;
}

int cj_skip(const struct cj *j, int i)
{
	int remain = 1;

	if (i < 0)
		return j->n;
	while (remain > 0 && i < j->n) {
		remain += j->t[i].t.size;
		remain--;
		i++;
	}
	return i;
}

int cj_get(const struct cj *j, int obj, const char *key)
{
	size_t kl = strlen(key);
	int i, k, n;

	if (cj_type(j, obj) != 'o')
		return -1;
	n = j->t[obj].t.size;
	for (k = 0, i = obj + 1; k < n && i + 1 < j->n; k++) {
		const jsmntok_t *t = &j->t[i].t;

		if (t->type == JSMN_STRING && (size_t)(t->end - t->start) == kl && !memcmp(j->js + t->start, key, kl))
			return i + 1;
		i = cj_skip(j, i + 1);
	}
	return -1;
}

static int hex4(const char *s, unsigned *v)
{
	*v = 0;
	for (int i = 0; i < 4; i++) {
		char c = s[i];

		*v <<= 4;
		if (c >= '0' && c <= '9') *v |= (unsigned)(c - '0');
		else if (c >= 'a' && c <= 'f') *v |= (unsigned)(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F') *v |= (unsigned)(c - 'A' + 10);
		else return -1;
	}
	return 0;
}

static int put_utf8(char *o, unsigned cp)
{
	if (cp < 0x80) { o[0] = (char)cp; return 1; }
	if (cp < 0x800) { o[0] = (char)(0xC0 | cp >> 6); o[1] = (char)(0x80 | (cp & 63)); return 2; }
	if (cp < 0x10000) {
		o[0] = (char)(0xE0 | cp >> 12); o[1] = (char)(0x80 | ((cp >> 6) & 63)); o[2] = (char)(0x80 | (cp & 63));
		return 3;
	}
	o[0] = (char)(0xF0 | cp >> 18); o[1] = (char)(0x80 | ((cp >> 12) & 63));
	o[2] = (char)(0x80 | ((cp >> 6) & 63)); o[3] = (char)(0x80 | (cp & 63));
	return 4;
}

int cj_str(const struct cj *j, int i, char *out, size_t cap)
{
	const jsmntok_t *t;
	const char *s, *e;
	size_t o = 0, total = 0;

	if (cap)
		out[0] = 0;
	if (cj_type(j, i) != 's')
		return -1;
	t = &j->t[i].t;
	s = j->js + t->start;
	e = j->js + t->end;
	while (s < e) {
		char buf[4];
		int bl;

		if (*s == '\\') {
			unsigned cp;

			if (e - s < 2)
				return -1;
			switch (s[1]) {
			case '"': buf[0] = '"'; bl = 1; break;
			case '\\': buf[0] = '\\'; bl = 1; break;
			case '/': buf[0] = '/'; bl = 1; break;
			case 'b': buf[0] = '\b'; bl = 1; break;
			case 'f': buf[0] = '\f'; bl = 1; break;
			case 'n': buf[0] = '\n'; bl = 1; break;
			case 'r': buf[0] = '\r'; bl = 1; break;
			case 't': buf[0] = '\t'; bl = 1; break;
			case 'u':
				if (e - s < 6 || hex4(s + 2, &cp))
					return -1;
				s += 6;
				if (cp >= 0xD800 && cp <= 0xDBFF) {	/* a high surrogate needs its low one */
					unsigned lo;

					if (e - s < 6 || s[0] != '\\' || s[1] != 'u' || hex4(s + 2, &lo) ||
					    lo < 0xDC00 || lo > 0xDFFF)
						return -1;
					cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
					s += 6;
				} else if (cp >= 0xDC00 && cp <= 0xDFFF) {
					return -1;
				}
				if (!cp)
					return -1;	/* no NUL inside our strings */
				bl = put_utf8(buf, cp);
				s -= 2;	/* the common advance below */
				break;
			default:
				return -1;
			}
			s += 2;
		} else {
			const unsigned char *u = (const unsigned char *)s;
			int l = u[0] < 0x80 ? 1 : (u[0] & 0xE0) == 0xC0 ? 2 : (u[0] & 0xF0) == 0xE0 ? 3 : (u[0] & 0xF8) == 0xF0 ? 4 : 0;

			if (!l || e - s < l || !cdb_utf8_valid(s, (size_t)l) || u[0] < 0x20)
				return -1;
			memcpy(buf, s, (size_t)l);
			bl = l;
			s += l;
		}
		total += (size_t)bl;
		if (cap && o + (size_t)bl < cap) {
			memcpy(out + o, buf, (size_t)bl);
			o += (size_t)bl;
			out[o] = 0;
		} else if (cap) {
			cap = o + 1;	/* full: keep counting, write nothing more */
		}
	}
	return total > INT_MAX ? INT_MAX : (int)total;
}

int cj_i64(const struct cj *j, int i, long long *v)
{
	const jsmntok_t *t;
	const char *s, *e;
	int neg = 0;
	unsigned long long acc = 0;

	if (cj_type(j, i) != 'd')
		return -1;
	t = &j->t[i].t;
	s = j->js + t->start;
	e = j->js + t->end;
	if (s < e && *s == '-')
		neg = 1, s++;
	if (s == e)
		return -1;
	for (; s < e; s++) {
		if (*s < '0' || *s > '9')
			return -1;	/* fractions and exponents are not integers here */
		if (acc > (unsigned long long)LLONG_MAX / 10)
			return -1;
		acc = acc * 10 + (unsigned)(*s - '0');
		if (acc > (unsigned long long)LLONG_MAX)
			return -1;
	}
	*v = neg ? -(long long)acc : (long long)acc;
	return 0;
}

int cj_bool(const struct cj *j, int i)
{
	if (cj_type(j, i) != 'b')
		return -1;
	return j->js[j->t[i].t.start] == 't';
}

int cj_get_str(const struct cj *j, int obj, const char *key, char *out, size_t cap)
{
	int v = cj_get(j, obj, key);

	if (v < 0 || cj_str(j, v, out, cap) < 0) {
		if (cap)
			out[0] = 0;
		return -1;
	}
	return 0;
}

long long cj_get_i64(const struct cj *j, int obj, const char *key, long long def)
{
	long long v;
	int t = cj_get(j, obj, key);

	return t >= 0 && !cj_i64(j, t, &v) ? v : def;
}
