/* SPDX-License-Identifier: GPL-2.0-only */
/* VF320's PCM sink is fixed at 48 kHz. RBJ shelves use slope 1, centre
 * frequencies 300/5000 Hz, and 1.2 dB per step. Coefficients are Q27. */
#ifndef VF_TONE_H
#define VF_TONE_H

struct vf_shelf { int b0, b1, b2, a1, a2; };
#include "vf_tone_coefficients.h"

struct vf_delay { int x1, x2, y1, y2, remainder; };
struct vf_tone_bank {
	int bass, treble;
	struct vf_delay delay[2][2]; /* band, channel */
};
struct vf_tone {
	struct vf_tone_bank active_band, previous;
	unsigned fade; /* frames remaining in the transition */
};

static inline void vf_tone_set(struct vf_tone *t, int bass, int treble)
{
	if (bass == t->active_band.bass && treble == t->active_band.treble)
		return;
	t->previous = t->active_band;
	t->active_band = (struct vf_tone_bank){ .bass = bass, .treble = treble };
	t->fade = 256;
}

/* Samples and delays are Q8. Even an out-of-band transient remains within
 * 64-bit accumulation; delay clipping provides an explicit arithmetic bound. */
static inline int vf_shelf_sample(const struct vf_shelf *c, struct vf_delay *s, int x)
{
	long long sum = (long long)c->b0*x + (long long)c->b1*s->x1 + (long long)c->b2*s->x2
	              - (long long)c->a1*s->y1 - (long long)c->a2*s->y2 + s->remainder;
	int y = (int)((sum + (1LL << 26)) >> 27);
	/* Feed rounding error into the following sample to remove the low
	 * shelf's DC limit cycle on silence. */
	s->remainder = (int)(sum - (long long)y * (1L << 27));
	if (y < -67108864) y = -67108864;
	if (y >  67108864) y =  67108864;
	s->x2 = s->x1; s->x1 = x; s->y2 = s->y1; s->y1 = y;
	return y;
}

static inline int vf_tone_sample(struct vf_tone_bank *b, int ch, int sample)
{
	int boost, x;
	if (!b->bass && !b->treble) return sample;
	/* Reserve the largest shelf boost before processing to avoid clipping
	 * a full-scale sine. The existing volume/limiter still follows us. */
	boost = b->bass > b->treble ? b->bass : b->treble;
	x = sample * (int)vf_tone_pre[boost > 0 ? boost : 0] >> 7;
	if (b->bass) x = vf_shelf_sample(&vf_low[b->bass + 10], &b->delay[0][ch], x);
	if (b->treble) x = vf_shelf_sample(&vf_high[b->treble + 10], &b->delay[1][ch], x);
	x = (x + 128) >> 8;
	return x < -32768 ? -32768 : x > 32767 ? 32767 : x;
}

static inline int vf_tone_channel(struct vf_tone *t, int ch, int sample)
{
	int out = vf_tone_sample(&t->active_band, ch, sample);
	if (t->fade) {
		int old = vf_tone_sample(&t->previous, ch, sample);
		out = ((int)t->fade * old + (256 - (int)t->fade) * out + 128) >> 8;
		if (ch == 1) t->fade--;
	}
	return out;
}
#endif
