/* SPDX-License-Identifier: GPL-2.0-only */
/* State shared between luxcopy (a copy running in the background) and LuxMenu's Files screen. */
#ifndef LUXCOPY_PROTO_H
#define LUXCOPY_PROTO_H
#include <stdint.h>

#define LUXCOPY_MAGIC 0x5950434Cu /* "LCPY" */
#define LUXCOPY_STATE_PATH "/run/luxcopy.state"

enum {
	LUXCOPY_INIT = 0,
	LUXCOPY_RUN = 1,
	LUXCOPY_PAUSED = 2,
	LUXCOPY_DONE = 3,
	LUXCOPY_FAILED = 4,
	LUXCOPY_CANCELLED = 5,
};

struct luxcopy_state {
	uint32_t magic;
	uint32_t state;
	uint32_t pid;			/* SIGUSR1: pause or go on; SIGTERM: cancel */
	uint32_t files_total, files_done;
	uint32_t bps;			/* bytes per second over the last seconds */
	int32_t  err;			/* errno of what failed */
	uint32_t pad;
	uint64_t total, done;		/* bytes */
	char     name[160];		/* the file being copied (UTF-8) */
};

#endif
