/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef HDMIRX_VIN_RETRY_H
#define HDMIRX_VIN_RETRY_H

#define HRX_VIN_CLEAN_FRAMES 120u
#define HRX_VIN_BURST_LIMIT 2u

struct hrx_vin_retries {
	unsigned int burst_used, clean_frames, refills;
};

/* The receiver worker owns this state. Only a clean FINISH followed by a
 * visible, hardware-confirmed DE DONE may advance the run. */
static inline void hrx_vin_retry_frame(struct hrx_vin_retries *r, int displayed)
{
	if (!displayed) {
		r->clean_frames = 0;
		return;
	}
	if (r->clean_frames < HRX_VIN_CLEAN_FRAMES)
		r->clean_frames++;
	if (r->clean_frames == HRX_VIN_CLEAN_FRAMES && r->burst_used) {
		r->burst_used = 0;
		r->refills++;
	}
}

static inline int hrx_vin_retry_take(struct hrx_vin_retries *r)
{
	if (r->burst_used >= HRX_VIN_BURST_LIMIT)
		return 0;
	r->burst_used++;
	r->clean_frames = 0;
	return 1;
}
#endif
