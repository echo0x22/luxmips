/* SPDX-License-Identifier: GPL-2.0-only */
/* Decode audio on the second CPU from Linux (header-only; libvfrt.h + vfrt_audio.h). Used by lxrx
 * (luxcastd, the Miracast sink) and luxplay. Every failure returns -1 and the caller decodes on the
 * main CPU as before: firmware missing, another decoder or game owns the service, no audio ops,
 * a job slower than the timeout. VFRT_AUDIO=0 in the environment switches the second CPU off.
 *
 *	struct vfrt_audio va;
 *	if (vfa_open(&va, VFRT_AUDIO_AAC, rate, ch, asc, asc_len) == 0) ... use it
 *	n = vfa_decode(&va, au, len, pcm48k_stereo, cap_frames);	-1: fall back from here on
 *	vfa_close(&va);
 * The 74Kc does not spin while it waits: it sleeps in 250 us steps (an AAC frame takes a few ms
 * on the 24KE). Jobs are queued under flock(/run/vfrt.ring.lock) so processes do not race on the
 * ring head. The entire decode session owns the codec and shared input/output buffers through
 * /run/vfrt.client.lock. */
#ifndef VFRT_AUDIO_CLIENT_H
#define VFRT_AUDIO_CLIENT_H
#include <stdlib.h>
#include <sys/file.h>
#include <sys/mman.h>
#include "libvfrt.h"
#include "vfrt_audio.h"

struct vfrt_audio {
	struct vfrt v;
	int ok;
	uint32_t handle;
	uint32_t jobs, us_total, us_max;	/* decode jobs and their round-trip time */
};

static int64_t vfa_now_us(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static volatile uint8_t *vfa_at(struct vfrt_audio *a, uint32_t phys) { return a->v.app + (phys - VFRT_APP_PHYS); }

/* one job: submit under the ring lock, sleep-poll until done; VFRT_AUDIO_ERR on timeout (and the
 * second CPU is not used again by this instance: a late job finishes in the ring by itself) */
static uint32_t vfa_call(struct vfrt_audio *a, uint32_t fn, const uint32_t args[6], int timeout_us)
{
	uint32_t t;
	int64_t t0 = vfa_now_us(), el;
	struct timespec q = { 0, 250000 };

	if (!a->ok)
		return VFRT_AUDIO_ERR;
	if (vfrt_flock(a->v.ringfd, LOCK_EX) < 0)
		return VFRT_AUDIO_ERR;
	t = vfrt_submit(&a->v, fn, args);
	while (!vfrt_done(&a->v, t)) {
		if (vfa_now_us() - t0 > timeout_us) {
			a->ok = 0;
			vfrt_flock(a->v.ringfd, LOCK_UN);
			return VFRT_AUDIO_ERR;
		}
		nanosleep(&q, NULL);
	}
	el = vfa_now_us() - t0;
	if (fn == VFRT_OP_AUDIO_DECODE) {
		a->jobs++;
		a->us_total += (uint32_t)el;
		if ((uint32_t)el > a->us_max)
			a->us_max = (uint32_t)el;
	}
	uint32_t result = a->v.ring->job[t % VFRT_JOBS].ret;
	vfrt_flock(a->v.ringfd, LOCK_UN);
	return result;
}

static void vfa_close(struct vfrt_audio *a)
{
	uint32_t args[6] = { a->handle };

	if (a->ok && a->handle)
		vfa_call(a, VFRT_OP_AUDIO_CLOSE, args, 20000);
	vfrt_close(&a->v);
	a->ok = 0;
	a->handle = 0;
}

/* 0 = the second CPU decodes this stream; -1 = decode on the main CPU */
static int vfa_open(struct vfrt_audio *a, int codec, int rate, int ch, const uint8_t *cfg, size_t cfg_len)
{
	uint32_t args[6] = { 0 }, r;
	const char *env = getenv("VFRT_AUDIO");
	size_t i;

	memset(a, 0, sizeof(*a));
	a->v.fd = a->v.ringfd = a->v.ownerfd = -1;
	if ((env && !strcmp(env, "0")) || cfg_len > VFRT_AUDIO_IN_MAX || vfrt_open(&a->v) || !vfrt_ready(&a->v) ||
	    a->v.ring->nkernels <= VFRT_OP_AUDIO_INFO || vfrt_claim(&a->v))
		goto fail;
	a->ok = 1;
	if (vfa_call(a, VFRT_OP_AUDIO_HELLO, args, 50000) != VFRT_AUDIO_MAGIC)
		goto fail;
	for (i = 0; i < cfg_len; i++)
		vfa_at(a, VFRT_AUDIO_IN)[i] = cfg[i];
	args[0] = (uint32_t)codec;
	args[1] = (uint32_t)rate;
	args[2] = (uint32_t)ch;
	args[3] = (uint32_t)cfg_len;
	r = vfa_call(a, VFRT_OP_AUDIO_OPEN, args, 200000);
	if (r == VFRT_AUDIO_ERR || !r)
		goto fail;
	a->handle = r;
	return 0;
fail:
	vfa_close(a);
	return -1;
}

/* one access unit -> up to cap frames of 48 kHz stereo s16 in out; frames, or -1 = fall back */
static int vfa_decode(struct vfrt_audio *a, const uint8_t *in, size_t len, int16_t *out, int cap)
{
	uint32_t args[6] = { a->handle, (uint32_t)len }, r, i, n;
	volatile uint32_t *src;
	uint32_t *dst = (uint32_t *)out;

	if (!a->ok || len > VFRT_AUDIO_IN_MAX)
		return -1;
	memcpy((void *)vfa_at(a, VFRT_AUDIO_IN), in, len);	/* uncached mapping: ~140 MB/s */
	r = vfa_call(a, VFRT_OP_AUDIO_DECODE, args, 60000);
	if (r == VFRT_AUDIO_ERR) {
		a->ok = 0;
		return -1;
	}
	n = r < (uint32_t)cap ? r : (uint32_t)cap;
	src = (volatile uint32_t *)vfa_at(a, VFRT_AUDIO_OUT);	/* uncached reads (~22 MB/s): 4 B a frame */
	for (i = 0; i < n; i++)
		dst[i] = src[i];
	return (int)n;
}
#endif
