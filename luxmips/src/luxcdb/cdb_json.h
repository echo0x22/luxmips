/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb: JSON from ContentDB through jsmn tokens. Input at most 1 MiB, nesting at most 64, at most
 * 32768 tokens (512 KB); strings are unescaped with UTF-8 validation (\u, surrogate pairs). */
#ifndef CDB_JSON_H
#define CDB_JSON_H
#include <stddef.h>
#include "cdb_util.h"

#define CJ_MAX_INPUT (1u << 20)
#define CJ_MAX_DEPTH 64
#define CJ_MAX_TOKENS 32768

struct cj_tok;
struct cj {
	const char *js;
	struct cj_tok *t;
	int n;
};

int cj_parse(struct cj *j, const char *js, size_t len, struct cdb_error *e);	/* 0 or -1 */
void cj_free(struct cj *j);
/* 'o' object, 'a' array, 's' string, 'n' null, 'b' true/false, 'd' number, 0 bad index */
int cj_type(const struct cj *j, int i);
int cj_size(const struct cj *j, int i);			/* members of an object/array */
int cj_skip(const struct cj *j, int i);			/* the token after i's subtree */
int cj_get(const struct cj *j, int obj, const char *key);	/* value token or -1 */
/* string value: unescaped, valid UTF-8, cut on a character boundary to cap - 1 bytes.
 * Returns the full length (>= cap: cut), -1 when not a string or malformed. */
int cj_str(const struct cj *j, int i, char *out, size_t cap);
int cj_i64(const struct cj *j, int i, long long *v);	/* integer number: 0, else -1 (fractions too) */
int cj_bool(const struct cj *j, int i);			/* 1 true, 0 false, -1 other */
/* convenience: member of an object */
int cj_get_str(const struct cj *j, int obj, const char *key, char *out, size_t cap);
long long cj_get_i64(const struct cj *j, int obj, const char *key, long long def);

#endif
