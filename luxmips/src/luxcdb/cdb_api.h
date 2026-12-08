/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb: ContentDB requests and their files in user/cache/luxcdb (DESIGN-content.md 7, 9). */
#ifndef CDB_API_H
#define CDB_API_H
#include "cdb_net.h"

/* what a 5.18 desktop client sends */
#define CDB_Q "protocol_version=54&engine_version=5.18.0&hide=nonfree&hide=desktop_default"

/* the curated catalogue (/usr/share/luxcdb/catalog.tsv) */
struct cat_row {
	char key[96], type[8], cls[4], delta[12], zip[12], unpacked[12], mapgen[16], fixes[48], flags[48], note[160];
	long release;
};
struct cat {
	struct cat_row *r;
	int n;
};
int cdb_catalog_load(struct cat *c);
void cdb_catalog_free(struct cat *c);
const struct cat_row *cdb_catalog_find(const struct cat *c, const char *key);
long cdb_tenths(const char *mb);	/* "60.4" -> 604 (MB x 10), -1 when empty */

/* a release record */
struct cdb_release {
	long id;
	unsigned long long size;
	char sha256[65], url[400], title[96], date[32];
};

typedef int (*cdb_stop_fn)(void *);

int cdb_list_games(struct cdb_net *n, struct cdb_error *e, cdb_stop_fn stop, void *sctx);
int cdb_package_info(struct cdb_net *n, const char *key, struct cdb_error *e, cdb_stop_fn stop, void *sctx);
int cdb_release_record(struct cdb_net *n, const char *key, long release, struct cdb_release *r,
		       struct cdb_error *e, cdb_stop_fn stop, void *sctx);
int cdb_thumbnail(struct cdb_net *n, const char *key, struct cdb_error *e, cdb_stop_fn stop, void *sctx);
int cdb_preflight(struct cdb_net *n, const char *key, long release, struct cdb_error *e, cdb_stop_fn stop, void *sctx);

/* the list's row for a key (games.tsv): title, live release, type; 0 found */
int cdb_list_lookup(const char *key, char *title, size_t tcap, long *live, char *aliases, size_t acap);

/* ContentDB Markdown -> plain text for the projector (links -> their text, no markup) */
size_t cdb_markdown_text(const char *in, char *out, size_t cap);

#endif
