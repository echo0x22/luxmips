/* SPDX-License-Identifier: GPL-2.0-only */
/* Simulation build only. Tee the actual Annex B units passed to the decoder
 * so an independent software decoder can compare every output pixel. */
#include <stdio.h>
#include <stdlib.h>
#include "../../../luxcast/lxrx.h"

int __real_lxrx_video_frame(struct lxrx *, const uint8_t *, size_t, int64_t, int64_t);

int __wrap_lxrx_video_frame(struct lxrx *rx, const uint8_t *data, size_t len,
                            int64_t pts, int64_t arrival)
{
	static FILE *out;
	const char *path = getenv("AIRVIDEO_TEST_ANNEXB");
	if (path) {
		if (!out) out = fopen(path, "wb");
		if (!out || fwrite(data, 1, len, out) != len) return -1;
	}
	return __real_lxrx_video_frame(rx, data, len, pts, arrival);
}
