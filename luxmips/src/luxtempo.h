/* SPDX-License-Identifier: GPL-2.0-only */
/* luxtempo: play 48 kHz S16 stereo faster or slower without changing its pitch (SOLA).
 *
 * The input is cut into 40 ms segments that overlap by 10 ms; a segment starts at its nominal
 * place in the input (one output hop times the speed further on) moved by up to +-10 ms to where
 * it best continues the previous one (correlation of the 10 ms overlap, mono, every 4th frame,
 * every 2nd lag), and the overlap is cross-faded. 75 % and 200 % sound clean on speech and
 * music; integer only (the 74Kc has no FPU), about 2 M multiply-adds per second.
 * Header only: luxaud (music) and lxrx (films) include it.
 *
 *   struct luxtempo t;  luxtempo_init(&t);  t.speed = 150;
 *   luxtempo_feed(&t, pcm, frames);
 *   while ((n = luxtempo_take(&t, out)) > 0) play(out, n);	   out: LUXTEMPO_OUT frames
 *   luxtempo_reset(&t) after a seek;  luxtempo_free(&t) at the end. */
#ifndef LUXTEMPO_H
#define LUXTEMPO_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define LUXTEMPO_SEG	1920			/* 40 ms segment */
#define LUXTEMPO_OVL	480			/* 10 ms cross-fade */
#define LUXTEMPO_SEEK	480			/* +-10 ms search */
#define LUXTEMPO_OUT	(LUXTEMPO_SEG - LUXTEMPO_OVL)	/* frames per step */

struct luxtempo {
	int speed;				/* percent: 50..200; 100 = the caller should bypass */
	int16_t *in;				/* buffered input, stereo interleaved */
	int n, cap;				/* frames */
	int64_t pos;				/* next nominal segment start in in[], 16.16 frames */
	int16_t tail[LUXTEMPO_OVL * 2];		/* the end of the last segment, not yet played */
	int have_tail;
};

static inline void luxtempo_reset(struct luxtempo *t)
{
	t->n = 0;
	t->pos = (int64_t)LUXTEMPO_SEEK << 16;
	t->have_tail = 0;
}

static inline void luxtempo_init(struct luxtempo *t)
{
	memset(t, 0, sizeof(*t));
	t->speed = 100;
	luxtempo_reset(t);
}

static inline void luxtempo_free(struct luxtempo *t)
{
	free(t->in);
	t->in = NULL;
	t->cap = t->n = 0;
}

static inline int luxtempo_feed(struct luxtempo *t, const int16_t *pcm, int frames)
{
	if (frames <= 0)
		return 0;
	if (t->n + frames > t->cap) {
		int cap = t->cap ? t->cap : 8192;
		int16_t *p;

		while (cap < t->n + frames)
			cap *= 2;
		p = realloc(t->in, (size_t)cap * 4);
		if (!p)
			return -1;
		t->in = p;
		t->cap = cap;
	}
	memcpy(t->in + (size_t)t->n * 2, pcm, (size_t)frames * 4);
	t->n += frames;
	return 0;
}

static inline uint32_t luxtempo_isqrt(uint64_t v)
{
	uint64_t r = 0, b = (uint64_t)1 << 62;

	while (b > v)
		b >>= 2;
	while (b) {
		if (v >= r + b) {
			v -= r + b;
			r = (r >> 1) + b;
		} else {
			r >>= 1;
		}
		b >>= 2;
	}
	return (uint32_t)r;
}

/* the offset in [-SEEK, SEEK] at which in[p + k ...] best continues the tail */
static inline int luxtempo_best(const struct luxtempo *t, int p)
{
	int best = 0;
	int64_t best_score = INT64_MIN;

	for (int k = -LUXTEMPO_SEEK; k <= LUXTEMPO_SEEK; k += 2) {
		const int16_t *a = t->in + (size_t)(p + k) * 2;
		int64_t c = 0, e = 0, score;

		for (int i = 0; i < LUXTEMPO_OVL; i += 4) {
			int32_t x = (a[2 * i] + a[2 * i + 1]) >> 1;
			int32_t y = (t->tail[2 * i] + t->tail[2 * i + 1]) >> 1;

			c += (int64_t)x * y;
			e += (int64_t)x * x;
		}
		score = c * 256 / ((int64_t)luxtempo_isqrt((uint64_t)e) + 1);
		if (score > best_score) {
			best_score = score;
			best = k;
		}
	}
	return best;
}

/* one step: LUXTEMPO_OUT frames into out, or 0 when more input is needed */
static inline int luxtempo_take(struct luxtempo *t, int16_t *out)
{
	int p = (int)(t->pos >> 16), q, i;
	int64_t hop = ((int64_t)LUXTEMPO_OUT * t->speed << 16) / 100;

	if (p + LUXTEMPO_SEEK + LUXTEMPO_SEG > t->n)
		return 0;
	q = t->have_tail ? p + luxtempo_best(t, p) : p;
	if (t->have_tail) {
		for (i = 0; i < LUXTEMPO_OVL; i++)
			for (int ch = 0; ch < 2; ch++)
				out[2 * i + ch] = (int16_t)((t->tail[2 * i + ch] * (LUXTEMPO_OVL - i) +
							     t->in[(size_t)(q + i) * 2 + ch] * i) / LUXTEMPO_OVL);
	} else {
		memcpy(out, t->in + (size_t)q * 2, (size_t)LUXTEMPO_OVL * 4);
	}
	memcpy(out + LUXTEMPO_OVL * 2, t->in + (size_t)(q + LUXTEMPO_OVL) * 2,
	       (size_t)(LUXTEMPO_SEG - 2 * LUXTEMPO_OVL) * 4);
	memcpy(t->tail, t->in + (size_t)(q + LUXTEMPO_SEG - LUXTEMPO_OVL) * 2, sizeof(t->tail));
	t->have_tail = 1;
	t->pos += hop;
	/* drop what no later step can reach */
	p = (int)(t->pos >> 16) - LUXTEMPO_SEEK;
	if (p > 16384) {
		memmove(t->in, t->in + (size_t)p * 2, (size_t)(t->n - p) * 4);
		t->n -= p;
		t->pos -= (int64_t)p << 16;
	}
	return LUXTEMPO_OUT;
}
#endif
