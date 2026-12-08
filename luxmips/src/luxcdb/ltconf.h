/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb: Luanti settings files (world.mt, map_meta.txt, game.conf, mod.conf, minetest.conf) as
 * Luanti's Settings class reads and rewrites them: "key = value", multi-line values between
 * '"""' lines, comments, groups and lines it does not understand are kept byte for byte; a changed
 * key is rewritten in place as "key = value", a new one is added before the end tag
 * ("[end_of_params]" in map_meta.txt) or at the end. Game Lua may rewrite files in its world
 * folder, so the input is capped (file 64 KB, line 4 KB). */
#ifndef LTCONF_H
#define LTCONF_H
#include <stddef.h>

#define LTCONF_MAX_FILE (64 * 1024)
#define LTCONF_MAX_LINE 4096

struct ltconf;
/* end_tag: NULL, or "[end_of_params]" for map_meta.txt. NULL on a format/size error. */
struct ltconf *ltconf_parse(const char *text, size_t len, const char *end_tag);
/* missing file: an empty configuration (and *missing = 1) */
struct ltconf *ltconf_read_at(int dirfd, const char *name, const char *end_tag, int *missing);
void ltconf_free(struct ltconf *c);
const char *ltconf_get(const struct ltconf *c, const char *key);	/* the last one wins, as in Luanti */
int ltconf_get_bool(const struct ltconf *c, const char *key, int def);	/* Luanti's is_yes() */
int ltconf_set(struct ltconf *c, const char *key, const char *value);	/* 0 or -1 (invalid name/value) */
char *ltconf_text(const struct ltconf *c, size_t *len);			/* malloc'd */
int ltconf_write_at(const struct ltconf *c, int dirfd, const char *name);	/* tmp + rename */
/* walk the keys: index 0.., returns 0 at the end */
int ltconf_item(const struct ltconf *c, int i, const char **key, const char **value);

#endif
