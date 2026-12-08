/* SPDX-License-Identifier: GPL-2.0-only */
/* Linux side, 720p VIN tile0-422. The owner holds the HDMI/video lock and controls
 * the input and scanout buffers. A frame job is synchronous except on timeout.
 * A timed-out job still owns its input/output until vfhdmi_idle() returns true. */
#ifndef VFRT_HDMI_CLIENT_H
#define VFRT_HDMI_CLIENT_H
#include "libvfrt.h"
#include "vfrt_hdmi.h"

struct vfhdmi {
	struct vfrt v;
	uint32_t ticket;
	int open, pending;
};

static inline int64_t vfhdmi_us(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static inline int vfhdmi_idle(struct vfhdmi *h)
{
	if (h->pending && vfrt_done(&h->v, h->ticket)) {
		__sync_synchronize();
		h->pending = 0;
		vfrt_flock(h->v.ringfd, LOCK_UN);
	}
	return !h->pending;
}

static inline void vfhdmi_close(struct vfhdmi *h)
{
	if (!h->open) return;
	/* An in-flight store must never race the next owner of this carveout. */
	while (!vfhdmi_idle(h)) vfrt_msleep(1);
	vfrt_close(&h->v);
	h->open = 0;
}

static inline int vfhdmi_job(struct vfhdmi *h, uint32_t op, const uint32_t args[6], uint32_t expected)
{
	if (h->pending) return -2;
	if (!h->open || vfrt_flock(h->v.ringfd, LOCK_EX | LOCK_NB) < 0) return -1;
	if (h->v.ring->head != h->v.ring->tail) {
		vfrt_flock(h->v.ringfd, LOCK_UN);
		return -1;
	}
	h->ticket = vfrt_submit(&h->v, op, args);
	h->pending = 1;
	int64_t end = vfhdmi_us() + 200000;
	const struct timespec nap = { 0, 250000 };
	while (!vfrt_done(&h->v, h->ticket)) {
		if (vfhdmi_us() >= end) return -2;
		nanosleep(&nap, NULL);
	}
	__sync_synchronize();
	uint32_t result = h->v.ring->job[h->ticket % VFRT_JOBS].ret;
	vfhdmi_idle(h);
	return result == expected ? 0 : -1;
}

static inline int vfhdmi_open(struct vfhdmi *h)
{
	memset(h, 0, sizeof(*h));
	if (vfrt_open(&h->v) < 0 || !vfrt_ready(&h->v) || h->v.sh->version != VFRT_VERSION ||
	    h->v.ring->nkernels <= VFRT_HDMI_FLIP || vfrt_claim(&h->v) < 0) {
		vfrt_close(&h->v);
		return -1;
	}
	h->open = 1;
	if (vfhdmi_job(h, VFRT_HDMI_HELLO, NULL, VFRT_HDMI_ABI)) {
		/* HELLO only returns a constant and never touches VIN/scanout memory. */
		h->pending = 0;
		vfhdmi_close(h);
		return -1;
	}
	return 0;
}

/* 0 = destination complete; -1 = no destination writes pending, CPU fallback is safe;
 * -2 = timed out or prior job pending, defer reuse and poll vfhdmi_idle(). */
static inline int vfhdmi_flip(struct vfhdmi *h, uint32_t src, uint32_t dst, unsigned w, unsigned height)
{
	uint32_t args[6] = { src, dst, w, height, 0, 0 };
	if (h->pending) return -2;
	if (!vfrt_hdmi_valid(src, dst, w, height)) return -1;
	return vfhdmi_job(h, VFRT_HDMI_FLIP, args, VFRT_HDMI_FRAME);
}
#endif
