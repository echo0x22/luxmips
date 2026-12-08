/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcdb: one install, removal and recovery (DESIGN-content.md 8.4, 8.7). */
#ifndef CDB_INSTALL_H
#define CDB_INSTALL_H
#include "cdb_net.h"

struct cdb_job {
	char name[96];		/* the job file's name (also the stage folder) */
	char op[16], key[160], reason[16], world[80], cap[8], type[12], target[160];
	long release;
	int unfit, replace;
};

/* what serve gives an install: stop at the next safe point, progress, memory guard */
struct cdb_ictx {
	int (*stop)(void *ctx);		/* non-zero: stop now (code "stopped", the .part stays) */
	void (*phase)(void *ctx, const char *phase, const char *paused, uint64_t done, uint64_t total, unsigned files);
	int (*mem_wait)(void *ctx);	/* 0 when an install may go on; waits while memory is low; -1 = give up */
	void *ctx;
};

int cdb_install(struct cdb_net *n, const struct cdb_job *j, const struct cdb_ictx *ic, struct cdb_error *e);
/* remove an installed game: "games/<name>" (worlds stay); content lock taken */
int cdb_remove(const char *target, const struct cdb_ictx *ic, struct cdb_error *e);
/* clean stage/ and trash/, verify what .luxcdb/dirty lists, report partial downloads */
int cdb_recover(struct cdb_error *e);
/* check an installed tree against its .luxcdb.manifest (read line by line): 0 good, -1 damaged,
 * -2 no readable manifest, -3 (want_key set) the manifest is another key's or release's */
int cdb_verify_tree(int base_fd, const char *want_key, long want_release, char *why, size_t cap);
/* the trash, emptied in the background of serve (yield every 500 entries) */
void cdb_empty_trash(void (*yield)(void));

/* test builds: LUXCDB_CRASH_AT=<step> ends the process at that step (power cut, kill -9) */
void cdb_crash_point(const char *step);

#endif
