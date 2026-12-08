/* SPDX-License-Identifier: GPL-2.0-only */
/* luxsound: all sound for the projector's small speaker (48 kHz S16 stereo, integer only):
 * luxaud (music), lxrx (films, casting), vf-play (games, players, the menu) and luxhdmi.
 *
 * Virtual bass ("missing fundamental"): the speaker cannot play a kick's fundamental, so the
 * band below bass_hz is taken out of both channels (2nd-order Butterworth high-pass, a
 * state-variable filter) and its 2nd, 3rd and 4th harmonics are added instead; the ear hears
 * them as the fundamental. The removed band (its low-pass output, mono, one more 150 Hz
 * low-pass, 25 Hz high-pass against rumble) is divided by its peak envelope (held 20 ms, so
 * a steady tone gives a steady envelope), put through the Chebyshev polynomials
 * T2, T3, T4 (a sine of any level gives exactly those harmonics), multiplied by the envelope
 * again (so the harmonics follow the bass level linearly, no compression) and band-passed to
 * 150..500 Hz before it is mixed in at bass percent.
 * Then up to four peaking EQ bands and a high shelf (RBJ cookbook biquads, direct form I, Q28
 * coefficients computed once in integer arithmetic, first-order error feedback so the 150 Hz
 * poles leave no offset or hum). The defaults are the speaker correction that blind
 * listening tests of 2026-12-08 picked (bass 150; 150 Hz +6 dB Q 1, its lowest usable octave;
 * 300 Hz -2.5 dB Q 1.4, its box resonance; 6.5 kHz +4 dB Q 1, its 6-8 kHz dip; shelf 5 kHz
 * +3 dB); the old bass 100 without EQ sounded boxy and gritty.
 * Levelling between tracks: the K-weighted level of the input as the speaker can play it (the
 * high-pass output, before the harmonics and the EQ, so what they add never makes it turn the
 * music down; K-weighting approximated by a +4 dB shelf above 1.5 kHz) is measured in 400 ms
 * blocks every 100 ms. Blocks under -60 dB or 10 dB under the running estimate are left out
 * (EBU R128 gating, simplified), the rest averaged as energy (cumulative, then a ~30 s window).
 * The gain walks toward target - level by at most 1 dB/s up and 2 dB/s down (3 and 4 dB/s
 * in the first 4 s of a track), ramped per sample, within -cut..+boost, and never lifts
 * the peaks of what it is applied to (after the EQ) over -1 dBFS.
 * Night mode (dsp=2, see LUXSOUND_N_*): dialogue presence and a compressor that lifts quiet
 * passages and holds loud ones down, -3 dBFS ceiling.
 * Settings > Sound's tone (tone_bass, tone_treble, tone_voice: the menu sends the driver's shelves
 * "0 0" while this runs and writes its levels here, luxsound_tone) trims the 150 Hz band, the
 * harmonics and the shelf for what this speaker can play, and Voice adds dialogue presence.
 * Then a peak limiter (limit=1, the prototype's): the gain drops at once to what keeps the
 * louder channel at the ceiling (-1 dBFS; lower at high system volume, where the speaker's
 * amplifier clips: luxsound_vol_ceil) and comes back with an 85 ms time constant; one
 * division per frame only while it bites. Last, the soft knee of luxaud's pcm_soft_limit
 * (above -2 dBFS) on the 32-bit sum, so nothing can clip or wrap. Silence stays exactly silent.
 * Cost (qemu-mipsel -cpu 74Kf, instructions per stereo frame, -march=74kc): 395 with the
 * defaults (19 M/s at 48 kHz, about 2-3 % of the 74Kc at 1 GHz), 505 in night mode (the live
 * settings add about 5; Voice's band about 36); the earlier bass 100 without EQ, limiter and
 * night was 189.
 * Live settings: luxsound_process looks at luxsound_conf's file every 0.5 s (with the volume file)
 * and takes over the dsp switch, bass, EQ, shelf and tone when it changed (luxsound_change: new
 * gains ramp, new stages or another dsp mode come in a 5 ms dip, so neither clicks); dsp=0 then
 * passes the sound through.
 * Header only. Host tests: test_luxsound.c; renders: luxaud/tools/luxsound_wav.c.
 *
 *   struct luxsound_cfg c;  luxsound_defaults(&c);  c.eq_db[0] = 40;	(dB * 10)
 *   struct luxsound s;  luxsound_init(&s, &c);
 *   luxsound_process(&s, pcm, frames);		in place
 *   luxsound_reset(&s) after a seek (the filters; the level and the gain are kept). */
#ifndef LUXSOUND_H
#define LUXSOUND_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/stat.h>

#define LUXSOUND_RATE	48000
#define LUXSOUND_SUB	4800			/* 100 ms: one level update */
#define LUXSOUND_WIN	300			/* blocks in the level average (30 s) */
#define LUXSOUND_FS2	(1ULL << 30)		/* mean square of a full-scale stereo sine */
#define LUXSOUND_VOLUME	"/var/lib/luxmips/volume"	/* luxvol's "step muted" */
#define LUXSOUND_NEQ	4			/* peaking EQ bands */
#define LUXSOUND_CR	512			/* frames a change of gains ramps over (32 steps of 16) */
#define LUXSOUND_XF	256			/* frames of each half of a dip (luxsound_change) */

struct luxsound_cfg {
	int bass;		/* harmonics added, percent (0 = none, up to 200) */
	int bass_hz;		/* the music is high-passed below this, Hz (0 = not) */
	int level;		/* 1 = level the loudness */
	int target;		/* level target, dB (LUFS-like) */
	int boost, cut;		/* gain limits, dB */
	int start_q8;		/* the gain the levelling starts from, dB * 256 */
	int eq_hz[LUXSOUND_NEQ];	/* peaking EQ bands: centre Hz (0 = none), */
	int eq_db[LUXSOUND_NEQ];	/* gain dB * 10 (-120..120), */
	int eq_q[LUXSOUND_NEQ];		/* Q * 10 (1..100) */
	int treble_hz, treble_db;	/* high shelf: corner Hz (0 = none), gain dB * 10 (-120..120) */
	int limit;		/* 1 = peak limiter before the knee */
	int night;		/* 1 = night mode (dsp=2): dialogue presence, compressor, -3 dBFS */
	int dsp;		/* 0 = none of it (luxsound_process passes the sound), 1 = on, 2 = night */
	int tone_bass, tone_treble;	/* Settings > Sound's bass and treble, -10..10 (luxsound_tone) */
	int tone_voice;		/* 1 = Settings > Sound's Voice mode: dialogue presence */
	const char *volume;	/* luxvol's state file (NULL: no ceiling for the amplifier) */
	const char *conf, *prefix;	/* luxsound_conf's file (NULL: none) and environment prefix */
};

/* one biquad: Q28 coefficients (a0 = 1), and its state in one channel */
struct luxsound_bq {
	int32_t b0, b1, b2, a1, a2;
};

struct luxsound_bqs {
	int32_t x1, x2, y1, y2;
	uint32_t e;			/* the bits the last output dropped (error feedback) */
};

struct luxsound_vb {
	int32_t rk, rum, bk, blp;	/* one-poles of the bass: 25 Hz high, 150 Hz low */
	int32_t env, ehold;		/* peak envelope of the bass, frames it is held */
	int32_t hf, hq, hlp, hbp;	/* harmonic band-pass */
	int32_t amt;			/* harmonic mix, Q12 */
	int32_t amq, dam;		/* the same in Q28 as applied, and its step per frame in a ramp */
};

struct luxsound {
	struct luxsound_cfg cfg;
	int32_t f, q;			/* main state-variable filter, Q28 */
	int32_t lp[2], bp[2];		/* its state, samples * 256 */
	struct luxsound_vb vb;
	struct luxsound_bq eq[LUXSOUND_NEQ], tr, dl;	/* EQ bands in use, high shelf, night's dialogue */
	struct luxsound_bqs eqs[LUXSOUND_NEQ][2], trs[2], dls[2];
	int neq;			/* EQ bands in use */
	int eqi[LUXSOUND_NEQ];		/* the band of cfg each of them is */
	unsigned sig;			/* the stages in use (luxsound_design) */
	int dsp;			/* what runs: 0 = nothing (the sound passes), 1 = on, 2 = night */
	/* a change of gains on its way (luxsound_change): the stages and the harmonics' mix it
	 * started from and goes to, frames left */
	struct luxsound_bq rf[LUXSOUND_NEQ + 2], rt[LUXSOUND_NEQ + 2];
	int32_t amf, amt_t;
	int cr;
	/* a dip for other stages or another dsp mode: the settings at its bottom, frames left down
	 * and up */
	struct luxsound_cfg pend;
	int pendf, xf, xin;
	/* luxsound_conf's file as last read: modified (s, ns), size, inode */
	int64_t cmt, csz;
	long cmtn;
	uint64_t cino;
	int32_t lg, ceil;		/* peak limiter gain, Q28; its ceiling, samples * 256 */
	/* night: compressor on the mean power of both channels, a gain per 32 frames */
	int64_t npw, nenv;		/* power: this block's sum, the envelope ((16-bit units)^2) */
	int32_t nt, ndt;		/* applied gain (level + compressor), Q24, and its step per frame */
	int nn;				/* frames into the block */
	int ncomp_q8;			/* the compressor's last gain, dB * 256 (for tests) */
	int zr;				/* frames of digital silence in a row */
	/* the volume's ceiling: luxvol's file, frames since it was read */
	const char *volpath;
	int vfr;
	int32_t tceil;			/* the ceiling the limiter is heading to */
	/* level */
	int32_t sh[2];			/* 1.5 kHz one-pole of the meter (high-passed input), samples */
	uint64_t acc, sub[4];		/* energy: this 100 ms, the last four */
	uint32_t pk, hold;		/* peak before the gain: this 100 ms, held */
	int n, nsub, nblk;
	uint64_t est;			/* gated mean square, (16-bit units)^2 */
	int level_q8;			/* est in dB * 256 (0 = full-scale sine) */
	int gain_q8;			/* gain the ramp is heading to, dB * 256 */
	int32_t g, dg;			/* applied gain and its step per frame, Q28 */
};

/* (a * b) >> 28; the DSP ASE takes it from the accumulator in one instruction */
static inline int32_t luxsound_mul(int32_t a, int32_t b)
{
#if defined(__mips_dsp)
	return __builtin_mips_extr_w(__builtin_mips_mult(a, b), 28);
#else
	return (int32_t)(((int64_t)a * b) >> 28);
#endif
}

/* 10 log10(x) * 256 for x >= 1 */
static inline int luxsound_db_q8(uint64_t x)
{
	static const int32_t lg[17] = {
		0, 5732, 11136, 16248, 21098, 25711, 30109, 34312, 38336,
		42196, 45904, 49472, 52911, 56229, 59434, 62534, 65536
	};
	int e = 63 - __builtin_clzll(x | 1);
	uint32_t m = (uint32_t)((e >= 16 ? x >> (e - 16) : x << (16 - e)) & 0xffff);
	int i = (int)(m >> 12);
	int32_t l2 = (e << 16) + lg[i] + (int32_t)(((lg[i + 1] - lg[i]) * (int32_t)(m & 0xfff)) >> 12);

	return (int)(((int64_t)l2 * 771) >> 16);	/* 10 log10(2) * 256 = 770.6 */
}

/* 10^(db / 20) in Q28, for -24..+12 dB */
static inline int32_t luxsound_lin_q28(int db_q8)
{
	static const int32_t ex[17] = {
		268435456, 280320109, 292730940, 305691246, 319225354, 333358668,
		348117717, 363530205, 379625062, 396432500, 413984066, 432312707,
		451452825, 471440350, 492312797, 514109347, 536870912
	};
	int32_t l2 = db_q8 * 10885 / 256;	/* log2, Q16: 65536 / (20 log10(2) * 256) = 42.52 */
	int ip = l2 >> 16, i = (l2 >> 12) & 15;
	int32_t v = ex[i] + (int32_t)(((int64_t)(ex[i + 1] - ex[i]) * (l2 & 0xfff)) >> 12);

	if (ip < -4)
		ip = -4;
	if (ip > 1)
		ip = 1;
	return ip >= 0 ? v << ip : v >> -ip;
}

/* 10^(db / 20) in Q24, for -48..+42 dB */
static inline int32_t luxsound_lin_q24(int db_q8)
{
	int32_t v;
	int ip;

	if (db_q8 < -48 * 256)
		db_q8 = -48 * 256;
	if (db_q8 > 42 * 256)
		db_q8 = 42 * 256;
	ip = (db_q8 * 10885 / 256) >> 16;		/* whole octaves */
	v = luxsound_lin_q28(db_q8 - (int)((int64_t)ip * 65536 * 256 / 10885));	/* 1..2 left, Q28 */
	ip -= 4;
	return ip >= 0 ? v << ip : v >> -ip;
}

/* Night mode (listening tests of 2026-12-08): +4 dB at 2.5 kHz,
 * Q 0.8; a compressor on the mean power of both channels (one-pole envelope, attack 5 ms,
 * release 400 ms, per 32-frame block): above -16 dBFS ratio 6, between -45 and -17 dBFS an
 * upward lift of ratio 3 (tapered to none over 12 dB below -45: noise stays down, no step on
 * fades), +6 dB makeup; ceiling -3 dBFS.
 * dB * 256 below; the envelope coefficients are per block, Q16. */
#define LUXSOUND_NB		32
#define LUXSOUND_N_THR		(-16 * 256)
#define LUXSOUND_N_UP		(-17 * 256)
#define LUXSOUND_N_FLOOR	(-45 * 256)
#define LUXSOUND_N_MK		(6 * 256)
#define LUXSOUND_N_ATT		8181		/* 1 - exp(-32 / 240) */
#define LUXSOUND_N_REL		109		/* 1 - exp(-32 / 19200) */
#define LUXSOUND_CEIL		(29204 * 256)	/* -1 dBFS */
#define LUXSOUND_N_CEIL		(23197 * 256)	/* -3 dBFS */

/* coefficients, Q28: w = 2 pi hz / rate */
static inline int64_t luxsound_w(int hz)
{
	return (int64_t)hz * 1686629713LL / LUXSOUND_RATE;
}

static inline int32_t luxsound_svf_f(int hz)	/* 2 sin(w / 2) */
{
	int64_t w = luxsound_w(hz), w3 = ((w * w) >> 28) * w >> 28;

	return (int32_t)(w - w3 / 24);
}

static inline int32_t luxsound_pole(int hz)	/* 1 - exp(-w) */
{
	int64_t w = luxsound_w(hz), w2 = (w * w) >> 28, w3 = (w2 * w) >> 28, w4 = (w3 * w) >> 28;

	return (int32_t)(w - w2 / 2 + w3 / 6 - w4 / 24);
}

/* sin and cos of w (Q28, 0..pi) in Q28: Taylor series in 64 bits, error a few units */
static inline void luxsound_sincos(int64_t w, int64_t *sn, int64_t *cs)
{
	int64_t t = 1LL << 28, s = 0, c = 0;

	for (int n = 0; n < 40 && t; n++) {
		switch (n & 3) {
		case 0: c += t; break;
		case 1: s += t; break;
		case 2: c -= t; break;
		default: s -= t; break;
		}
		t = ((t * w) >> 28) / (n + 1);
	}
	*sn = s;
	*cs = c;
}

/* RBJ cookbook biquads, all Q28 (a0 divided out): shelf = 0 a peaking EQ (q10 = Q * 10),
 * 1 a high shelf of slope 1; db10 = gain dB * 10. Returns 0, or -1 when a coefficient would
 * not fit. */
static inline int luxsound_bq_design(struct luxsound_bq *bq, int shelf, int hz, int db10, int q10)
{
	const int64_t one = 1LL << 28;
	int64_t sn, cs, A = luxsound_lin_q28(db10 * 128 / 10), b[3], a[3];

	luxsound_sincos(luxsound_w(hz), &sn, &cs);
	if (!shelf) {
		int64_t al = sn * 5 / q10, alA = (al * A) >> 28, al_A = al * one / A;	/* sin w / 2Q */

		b[0] = one + alA;
		b[1] = -2 * cs;
		b[2] = one - alA;
		a[0] = one + al_A;
		a[1] = -2 * cs;
		a[2] = one - al_A;
	} else {
		int64_t sq = luxsound_lin_q28(db10 * 64 / 10);	/* sqrt(A) */
		int64_t al2 = 2 * ((((sn * 189812531) >> 28) * sq) >> 28);	/* 2 sqrt(A) sin w / sqrt 2 */
		int64_t ap = A + one, am = A - one, amc = (am * cs) >> 28, apc = (ap * cs) >> 28;

		b[0] = (A * (ap + amc + al2)) >> 28;
		b[1] = (-2 * A * (am + apc)) >> 28;
		b[2] = (A * (ap + amc - al2)) >> 28;
		a[0] = ap - amc + al2;
		a[1] = 2 * (am - apc);
		a[2] = ap - amc - al2;
	}
	for (int i = 0; i < 3; i++) {
		b[i] = b[i] * one / a[0];
		if (b[i] > INT32_MAX || b[i] < -INT32_MAX)
			return -1;
	}
	bq->b0 = (int32_t)b[0];
	bq->b1 = (int32_t)b[1];
	bq->b2 = (int32_t)b[2];
	bq->a1 = (int32_t)(a[1] * one / a[0]);
	bq->a2 = (int32_t)(a[2] * one / a[0]);
	return 0;
}

static inline void luxsound_defaults(struct luxsound_cfg *c)
{
	c->bass = 150;
	c->bass_hz = 110;
	c->level = 1;
	c->target = -6;
	c->boost = 6;
	c->cut = 9;
	c->start_q8 = 0;
	/* the speaker (2026-12-08 measurements and blind tests): its lowest usable octave up, its
	 * box resonance at 250-315 Hz down, its dip at 6-8 kHz filled, and some air */
	static const int eq[LUXSOUND_NEQ][3] = { { 150, 60, 10 }, { 300, -25, 14 }, { 6500, 40, 10 }, { 0, 0, 10 } };

	for (int i = 0; i < LUXSOUND_NEQ; i++) {
		c->eq_hz[i] = eq[i][0];
		c->eq_db[i] = eq[i][1];
		c->eq_q[i] = eq[i][2];
	}
	c->treble_hz = 5000;
	c->treble_db = 30;
	c->limit = 1;
	c->night = 0;
	c->dsp = 1;
	c->tone_bass = c->tone_treble = c->tone_voice = 0;
	c->volume = LUXSOUND_VOLUME;
	c->conf = c->prefix = NULL;
}

/* Settings > Sound's tone for this speaker (the menu writes it here with the dsp on and sends
 * the driver's 300 Hz / 5 kHz shelves "0 0", as those lift what the speaker cannot play):
 * tone_bass scales the first EQ band (the speaker's 150 Hz one) and the harmonics down to none
 * at -10 and lifts them by 0.4 dB a step, and up to 200 %, at +10; tone_treble moves the shelf
 * by the driver's 1.2 dB a step (within -12..+12 dB); tone_voice puts dialogue presence
 * (+3 dB at 2.5 kHz, Q 0.8) on night's +4 dB there or alone. dB * 10, bass percent. */
struct luxsound_eff {
	int eq_db[LUXSOUND_NEQ], treble_db, dl_db, bass;
};

static inline void luxsound_tone(const struct luxsound_cfg *c, struct luxsound_eff *e)
{
	int b = c->tone_bass < -10 ? -10 : c->tone_bass > 10 ? 10 : c->tone_bass;
	int t = c->tone_treble < -10 ? -10 : c->tone_treble > 10 ? 10 : c->tone_treble;
	int bass = c->bass < 0 ? 0 : c->bass > 200 ? 200 : c->bass;

	for (int i = 0; i < LUXSOUND_NEQ; i++)
		e->eq_db[i] = c->eq_db[i];
	if (b < 0) {
		e->eq_db[0] = c->eq_db[0] * (10 + b) / 10;
		bass = bass * (10 + b) / 10;
	} else if (b > 0) {
		e->eq_db[0] = c->eq_db[0] + 4 * b > 120 ? 120 : c->eq_db[0] + 4 * b;
		bass += (200 - bass) * b / 10;
	}
	e->bass = bass;
	e->treble_db = c->treble_db + 12 * t;
	e->treble_db = e->treble_db > 120 ? 120 : e->treble_db < -120 ? -120 : e->treble_db;
	e->dl_db = (c->night ? 40 : 0) + (c->tone_voice ? 30 : 0);
}

/* The stages for c with its tone: the EQ bands in use (by c's own gains: one the tone takes to
 * 0 dB keeps running, flat), packed into bq[0..*neq) with their bands in eqi; the shelf in
 * bq[LUXSOUND_NEQ], the dialogue band in bq[LUXSOUND_NEQ + 1]; the harmonics' mix (Q12, the
 * band-pass's 0.78 peak made up). Returns which are in use (bits 0..3 EQ bands, 4 the shelf,
 * 5 the dialogue band, 6 the harmonics): luxsound_change ramps gains, a dip changes these. */
static inline unsigned luxsound_design(const struct luxsound_cfg *c, struct luxsound_bq *bq, int *eqi, int *neq,
				       int32_t *amt)
{
	struct luxsound_eff e;
	unsigned sig = 0;
	int k = 0;

	luxsound_tone(c, &e);
	memset(bq, 0, (LUXSOUND_NEQ + 2) * sizeof(*bq));
	for (int i = 0; i < LUXSOUND_NEQ; i++) {
		if (c->eq_db[i] < -120 || c->eq_db[i] > 120 || !c->eq_db[i] || c->eq_q[i] < 1 || c->eq_q[i] > 100 ||
		    c->eq_hz[i] < 20 || c->eq_hz[i] > 20000 ||
		    luxsound_bq_design(&bq[k], 0, c->eq_hz[i], e.eq_db[i], c->eq_q[i]))
			continue;
		eqi[k++] = i;
		sig |= 1u << i;
	}
	*neq = k;
	if (c->treble_hz >= 1000 && c->treble_hz <= 20000 && c->treble_db >= -120 && c->treble_db <= 120 &&
	    (c->treble_db || c->tone_treble) && !luxsound_bq_design(&bq[LUXSOUND_NEQ], 1, c->treble_hz, e.treble_db, 10))
		sig |= 16;
	if (e.dl_db && !luxsound_bq_design(&bq[LUXSOUND_NEQ + 1], 0, 2500, e.dl_db, 8))
		sig |= 32;
	*amt = (int32_t)(((int64_t)e.bass * 4096 / 100 * 344148020) >> 28);
	if (c->bass > 0)		/* (runs at a mix of 0 when the tone takes it all away) */
		sig |= 64;
	return sig;
}

static inline void luxsound_reset(struct luxsound *s)
{
	s->lp[0] = s->lp[1] = s->bp[0] = s->bp[1] = 0;
	s->vb.rum = s->vb.blp = s->vb.env = s->vb.ehold = s->vb.hlp = s->vb.hbp = 0;
	memset(s->eqs, 0, sizeof(s->eqs));
	memset(s->trs, 0, sizeof(s->trs));
	memset(s->dls, 0, sizeof(s->dls));
}

static inline void luxsound_vol_check(struct luxsound *s, int frames);

/* the stages for s->cfg at once (no ramp); a dialogue band new in use starts from silence */
static inline void luxsound_stages(struct luxsound *s)
{
	struct luxsound_bq bq[LUXSOUND_NEQ + 2];
	unsigned sig = luxsound_design(&s->cfg, bq, s->eqi, &s->neq, &s->vb.amt);

	for (int k = 0; k < s->neq; k++)
		s->eq[k] = bq[k];
	s->tr = bq[LUXSOUND_NEQ];
	s->dl = bq[LUXSOUND_NEQ + 1];
	s->vb.amq = s->vb.amt << 16;
	s->vb.dam = 0;
	if ((sig ^ s->sig) & 32)
		memset(s->dls, 0, sizeof(s->dls));
	s->sig = sig;
	s->cr = 0;
}

/* night's compressor from the start, and the ceiling for the mode */
static inline void luxsound_night_init(struct luxsound *s)
{
	s->volpath = s->cfg.volume;
	s->vfr = 24000;				/* read the volume file now */
	luxsound_vol_check(s, 0);
	s->ceil = s->tceil;
	memset(s->dls, 0, sizeof(s->dls));
	s->npw = s->nenv = 0;
	s->nn = 0;
	s->ncomp_q8 = 0;
	s->nt = luxsound_lin_q24(s->gain_q8 + LUXSOUND_N_MK);
	s->ndt = 0;
}

/* night mode on or off at once (luxsound_change does it in a dip); the rest keeps its state */
static inline void luxsound_night(struct luxsound *s, int on)
{
	s->cfg.night = on != 0;
	s->dsp = s->cfg.dsp = on ? 2 : 1;
	luxsound_stages(s);
	luxsound_night_init(s);
}

/* luxsound_conf's file as it is now, to see a change */
static inline void luxsound_stamp(struct luxsound *s)
{
	struct stat st;

	if (!s->cfg.conf || stat(s->cfg.conf, &st))
		memset(&st, 0, sizeof(st));
	s->cmt = (int64_t)st.st_mtim.tv_sec;
	s->cmtn = (long)st.st_mtim.tv_nsec;
	s->csz = (int64_t)st.st_size;
	s->cino = (uint64_t)st.st_ino;
}

static inline void luxsound_init(struct luxsound *s, const struct luxsound_cfg *c)
{
	memset(s, 0, sizeof(*s));
	s->cfg = *c;
	if (s->cfg.bass < 0)
		s->cfg.bass = 0;
	if (s->cfg.bass > 200)
		s->cfg.bass = 200;
	if (s->cfg.bass_hz < 0 || s->cfg.bass_hz > 400)
		s->cfg.bass_hz = 0;
	if (s->cfg.boost < 0 || s->cfg.boost > 12)
		s->cfg.boost = 6;
	if (s->cfg.cut < 0 || s->cfg.cut > 24)
		s->cfg.cut = 9;
	if (s->cfg.target < -40 || s->cfg.target > 0)
		s->cfg.target = -6;
	/* the harmonics are taken from the band under bass_hz, or under 110 Hz if it is kept */
	s->f = luxsound_svf_f(s->cfg.bass_hz ? s->cfg.bass_hz : 110);
	s->q = 379625062;			/* sqrt(2): Butterworth */
	s->vb.rk = luxsound_pole(25);
	s->vb.bk = luxsound_pole(150);
	s->vb.hf = luxsound_svf_f(274);		/* 150..500 Hz: centre 274, Q 0.78 */
	s->vb.hq = 344148020;			/* 1 / 0.78 */
	s->gain_q8 = s->cfg.level ? s->cfg.start_q8 : 0;
	if (s->gain_q8 > s->cfg.boost * 256)
		s->gain_q8 = s->cfg.boost * 256;
	if (s->gain_q8 < -s->cfg.cut * 256)
		s->gain_q8 = -s->cfg.cut * 256;
	s->g = luxsound_lin_q28(s->gain_q8);
	/* the EQ bands, the shelf and the dialogue band: off when 0 dB or out of range */
	if (s->cfg.dsp == 2)
		s->cfg.night = 1;
	s->dsp = s->cfg.dsp = s->cfg.night ? 2 : s->cfg.dsp > 0;
	luxsound_stages(s);
	s->lg = 1 << 28;
	luxsound_night_init(s);
	luxsound_stamp(s);
}

/* the harmonics of one bass sample (mono, samples * 256) */
static inline int32_t luxsound_harm(struct luxsound_vb *v, int32_t b)
{
	int32_t a, sh, d, u, u2, t2, t3, t4, h, o, hh;

	v->blp += luxsound_mul(v->bk, b - v->blp);
	v->rum += luxsound_mul(v->rk, v->blp - v->rum);
	b = v->blp - v->rum;
	a = b < 0 ? -b : b;
	if (a >= v->env) {
		v->env = a;
		v->ehold = 960;			/* 20 ms: a half period of 25 Hz */
	} else if (v->ehold) {
		v->ehold--;
	} else {
		v->env -= (v->env >> 11) + 1;	/* 43 ms */
	}
	if (v->env < 256)
		v->env = 256;
	/* u = b / env in Q14, |u| <= 1 */
	sh = __builtin_clz((uint32_t)v->env) - 2;
	d = (v->env << sh) >> 14;
	u = b * (1 << sh) / d;
	if (u > 16384)
		u = 16384;
	if (u < -16384)
		u = -16384;
	u2 = (u * u) >> 14;
	t2 = 2 * u2 - 16384;
	t3 = (u * (4 * u2 - 3 * 16384)) >> 14;
	t4 = ((t2 * t2) >> 13) - 16384;
	h = (16384 * t2 + 9830 * t3 + 4915 * t4) >> 14;	/* 1, 0.6, 0.3 */
	o = (int32_t)(((int64_t)v->env * h) >> 14);
	if (v->env == 256)
		o = 0;			/* no bass: nothing, not a hiss of T2's -1 */
	v->hlp += luxsound_mul(v->hf, v->hbp);
	hh = o - v->hlp - luxsound_mul(v->hq, v->hbp);
	v->hbp += luxsound_mul(v->hf, hh);
	return luxsound_mul(v->hbp, v->amq);
}

/* every 100 ms: a 400 ms block into the gated average, and the next gain step */
static inline void luxsound_block(struct luxsound *s)
{
	int want, step;

	s->sub[s->nsub & 3] = s->acc;
	s->nsub++;
	s->acc = 0;
	s->hold -= s->hold >> 7;		/* ~0.7 dB/s */
	if (s->pk > s->hold)
		s->hold = s->pk;
	s->pk = 0;
	s->n = 0;
	if (!s->cfg.level || s->nsub < 4)
		goto ramp;
	{
		uint64_t ms = (s->sub[0] + s->sub[1] + s->sub[2] + s->sub[3]) / (4 * LUXSOUND_SUB);

		if (ms < (LUXSOUND_FS2 >> 20) || (s->nblk && ms * 10 < s->est))
			goto ramp;		/* under -60 dB or 10 dB under the music so far */
		s->nblk++;
		s->est = (uint64_t)((int64_t)s->est + ((int64_t)ms - (int64_t)s->est) /
				    (s->nblk < LUXSOUND_WIN ? s->nblk : LUXSOUND_WIN));
		s->level_q8 = luxsound_db_q8(s->est) - luxsound_db_q8(LUXSOUND_FS2);
	}
	want = s->cfg.target * 256 - s->level_q8;
	if (s->hold) {
		/* no boost that lifts the peaks over -1 dBFS (29204) */
		int room = luxsound_db_q8(29204ULL * 29204) - luxsound_db_q8((uint64_t)s->hold * s->hold);

		if (want > 0 && want > room)
			want = room > 0 ? room : 0;
	}
	if (want > s->cfg.boost * 256)
		want = s->cfg.boost * 256;
	if (want < -s->cfg.cut * 256)
		want = -s->cfg.cut * 256;
	step = want - s->gain_q8;
	/* a new track (each is a new luxaud) finds its level in the first 4 s, then it stays */
	if (step > (s->nblk < 40 ? 77 : 26))	/* 3 dB/s, then 1 dB/s */
		step = s->nblk < 40 ? 77 : 26;
	if (step < (s->nblk < 40 ? -102 : -51))	/* 4 dB/s, then 2 dB/s */
		step = s->nblk < 40 ? -102 : -51;
	s->gain_q8 += step;
ramp:
	s->dg = (luxsound_lin_q28(s->gain_q8) - s->g) / LUXSOUND_SUB;
}

static inline int16_t luxsound_knee(int32_t v)
{
	int32_t d;

	if (v > 26000) {
		d = v - 26000 > 300000 ? 300000 : v - 26000;
		return (int16_t)(26000 + d * 5800 / (d + 5800));
	}
	if (v < -26000) {
		d = -v - 26000 > 300000 ? 300000 : -v - 26000;
		return (int16_t)-(26000 + d * 5800 / (d + 5800));
	}
	return (int16_t)v;
}

/* the peak limiter on one frame (samples * 256, after the gain): at once down to what keeps the
 * louder channel at the ceiling, back up with an 85 ms time constant */
static inline int32_t luxsound_limit(int32_t lg, int32_t a, int32_t ceil)
{
	if (lg < (1 << 28))
		lg += ((1 << 28) - lg + 4095) >> 12;
	if (luxsound_mul(a, lg) > ceil)		/* Q15 from a 32-bit division, then Q28 */
		lg = (int32_t)((((ceil >> 8) << 15) / ((a >> 8) + 1)) << 13);
	return lg;
}

/* night: every 32 frames the envelope, the compressor's gain on top of the level gain, and the
 * step that ramps the applied gain there in the next 32 frames */
static inline void luxsound_night_block(struct luxsound *s, int32_t g)
{
	int64_t p = s->npw / (2 * LUXSOUND_NB), e = s->nenv;
	int lvl, c = 0, l, tot;

	e += ((p - e) * (p > e ? LUXSOUND_N_ATT : LUXSOUND_N_REL)) >> 16;
	s->nenv = e;
	s->npw = 0;
	/* the level gain in dB (g is Q28), and the level the compressor sees after it */
	lvl = luxsound_db_q8((uint64_t)((int64_t)g * g)) - luxsound_db_q8(1ULL << 56);
	l = e > 0 ? luxsound_db_q8((uint64_t)e) - luxsound_db_q8(1ULL << 30) + lvl : -200 * 256;
	if (l > LUXSOUND_N_THR)
		c = -(l - LUXSOUND_N_THR) * 5 / 6;
	if (l > LUXSOUND_N_FLOOR && l < LUXSOUND_N_UP)
		c += (LUXSOUND_N_UP - l) * 2 / 3;
	else if (l > LUXSOUND_N_FLOOR - 12 * 256 && l <= LUXSOUND_N_FLOOR)	/* tapered over 12 dB below */
		c += (LUXSOUND_N_UP - LUXSOUND_N_FLOOR) * 2 / 3 * (l - (LUXSOUND_N_FLOOR - 12 * 256)) / (12 * 256);
	s->ncomp_q8 = c;
	tot = lvl + c + LUXSOUND_N_MK;
	s->ndt = (luxsound_lin_q24(tot) - s->nt) / LUXSOUND_NB;
}

/* one biquad over one channel of y (stride 2), coefficients and state in registers */
static inline void luxsound_bq_block(const struct luxsound_bq *c, struct luxsound_bqs *z, int32_t *y, int n)
{
	const int32_t b0 = c->b0, b1 = c->b1, b2 = c->b2, a1 = c->a1, a2 = c->a2;
	int32_t x1 = z->x1, x2 = z->x2, y1 = z->y1, y2 = z->y2;
	uint32_t e = z->e;	/* the remainder the last output dropped (Q28; signed with the DSP ASE) */

	for (int i = 0; i < n; i++) {
		int32_t x = y[2 * i], o;
#if defined(__mips_dsp)
		/* the accumulator: the last remainder, five products, then rounded and saturated to
		 * 32 bits (what comes after holds it within +-2^28); the new remainder is -2^27..2^27 */
		int64_t a = __builtin_mips_mult((int32_t)e, 1);

		a = __builtin_mips_madd(a, b0, x);
		a = __builtin_mips_madd(a, b1, x1);
		a = __builtin_mips_madd(a, b2, x2);
		a = __builtin_mips_msub(a, a1, y1);
		a = __builtin_mips_msub(a, a2, y2);
		o = __builtin_mips_extr_rs_w(a, 28);
		e = (uint32_t)((int32_t)((uint32_t)a << 4) >> 4);
#else
		int64_t a = (int64_t)b0 * x + (int64_t)b1 * x1 + (int64_t)b2 * x2 -
			    (int64_t)a1 * y1 - (int64_t)a2 * y2 + e;
		int32_t hi = (int32_t)(a >> 32);

		o = (int32_t)(a >> 28);
		e = (uint32_t)a & 0x0fffffff;
		if (hi >= (1 << 24) || hi < -(1 << 24)) {	/* |a >> 28| >= 2^28: held there */
			o = hi < 0 ? -(1 << 28) : (1 << 28);
			e = 0;
		}
#endif
		x2 = x1;
		x1 = x;
		y2 = y1;
		y1 = o;
		y[2 * i] = o;
	}
	z->x1 = x1;
	z->x2 = x2;
	z->y1 = y1;
	z->y2 = y2;
	z->e = e;
}

/* The speaker's amplifier clips at high system volume (measured 2026-12-08: at luxvol step 30,
 * +12 dB, a sine stops growing above -15 dBFS; the clip point is -3 dBFS - the step's gain).
 * The ceiling is held 1 dB under it: -4 dBFS - gain, when that is under the normal ceiling.
 * luxvol.h's dB * 10 of steps 23..30 (under 23 the normal ceiling is lower anyway). */
static inline int32_t luxsound_vol_ceil(struct luxsound *s, int32_t normal)
{
	static const int16_t ddb[8] = { -55, -28, 0, 24, 48, 72, 96, 120 };	/* steps 23..30 */
	int vol = -1, muted = 0, db_q8;
	FILE *f;

	if (!s->volpath || !(f = fopen(s->volpath, "re")))
		return normal;
	if (fscanf(f, "%d %d", &vol, &muted) < 1)
		vol = -1;
	fclose(f);
	if (vol < 23 || vol > 30 || muted)
		return normal;
	db_q8 = -4 * 256 - ddb[vol - 23] * 256 / 10;
	if (db_q8 < -24 * 256)
		db_q8 = -24 * 256;
	return luxsound_lin_q28(db_q8) >> 5 < normal ? luxsound_lin_q28(db_q8) >> 5 : normal;
}

/* the volume file again every 500 ms (a small file in the page cache: open, read, close) */
static inline void luxsound_vol_check(struct luxsound *s, int frames)
{
	if ((s->vfr += frames) < 24000)
		return;
	s->vfr = 0;
	s->tceil = luxsound_vol_ceil(s, s->cfg.night ? LUXSOUND_N_CEIL : LUXSOUND_CEIL);
}

static inline int32_t luxsound_lerp(int32_t f, int32_t t, int64_t p)
{
	return f + (int32_t)(((int64_t)t - f) * p / LUXSOUND_CR);
}

/* a change of gains on its way: the stages in use and the harmonics' mix as they are after the
 * next n frames (a straight line in LUXSOUND_CR frames: inside the stable triangle of a1, a2 all
 * along, as both ends are) */
static inline void luxsound_ramp(struct luxsound *s, int n)
{
	int64_t p;

	s->cr = s->cr > n ? s->cr - n : 0;
	p = LUXSOUND_CR - s->cr;
	for (int k = 0; k < LUXSOUND_NEQ + 2; k++) {
		struct luxsound_bq *b = k < s->neq ? &s->eq[k] : k == LUXSOUND_NEQ && (s->sig & 16) ? &s->tr :
					k == LUXSOUND_NEQ + 1 && (s->sig & 32) ? &s->dl : NULL;
		const struct luxsound_bq *f = &s->rf[k], *t = &s->rt[k];

		if (!b)
			continue;
		b->b0 = luxsound_lerp(f->b0, t->b0, p);
		b->b1 = luxsound_lerp(f->b1, t->b1, p);
		b->b2 = luxsound_lerp(f->b2, t->b2, p);
		b->a1 = luxsound_lerp(f->a1, t->a1, p);
		b->a2 = luxsound_lerp(f->a2, t->a2, p);
	}
	s->vb.amt = luxsound_lerp(s->amf, s->amt_t, p);
	s->vb.dam = ((s->vb.amt << 16) - s->vb.amq) / n;	/* the harmonics' mix sample by sample */
}

/* Up to the next 100 ms mark, in pieces of up to 256 frames and three passes over each, so
 * each pass keeps its state in registers: the high-pass, the meter and the harmonics into y;
 * the biquads, one channel at a time; the gain, the limiter and the knee back into pcm. */
#define LUXSOUND_PIECE	256
static inline __attribute__((always_inline)) void luxsound_run_t(struct luxsound *s, int16_t *pcm, int frames, const int night)
{
	const int hp = s->cfg.bass_hz != 0, harm = (s->sig & 64) != 0, filt = hp || harm;
	const int32_t f = s->f, q = s->q, dg = s->dg, tceil = s->tceil;
	const int lim = s->cfg.limit || tceil < (night ? LUXSOUND_N_CEIL : LUXSOUND_CEIL);
	int32_t y[2 * LUXSOUND_PIECE];

	while (frames > 0) {
		int n = frames < LUXSOUND_PIECE ? frames : LUXSOUND_PIECE;

		if (s->cr) {		/* a change of gains: 16 frames at a time */
			n = n < 16 ? n : 16;
			luxsound_ramp(s, n);
		}
		int32_t lp0 = s->lp[0], lp1 = s->lp[1], bp0 = s->bp[0], bp1 = s->bp[1];
		int32_t sh0 = s->sh[0], sh1 = s->sh[1];
		uint64_t acc = s->acc;

		/* 1: high-pass, the meter on its output (before the harmonics and the EQ: +4 dB above
		 * 1.5 kHz, one-pole 0.178, shelf 0.585, Q12), the harmonics */
		{
			struct luxsound_vb v = s->vb;

			for (int i = 0; i < n; i++) {
				int32_t y0 = pcm[2 * i] * 256, y1 = pcm[2 * i + 1] * 256, h0 = y0, h1 = y1, m, k;

				if (filt) {
					lp0 += luxsound_mul(f, bp0);
					h0 = y0 - lp0 - luxsound_mul(q, bp0);
					bp0 += luxsound_mul(f, h0);
					lp1 += luxsound_mul(f, bp1);
					h1 = y1 - lp1 - luxsound_mul(q, bp1);
					bp1 += luxsound_mul(f, h1);
				}
				m = h0 >> 8;
				sh0 += ((m - sh0) * 729) >> 12;
				k = m + (((m - sh0) * 2397) >> 12);
				acc += (uint64_t)((int64_t)k * k);
				m = h1 >> 8;
				sh1 += ((m - sh1) * 729) >> 12;
				k = m + (((m - sh1) * 2397) >> 12);
				acc += (uint64_t)((int64_t)k * k);
				if (hp) {
					y0 = h0;
					y1 = h1;
				}
				if (harm) {
					int32_t hm = luxsound_harm(&v, (lp0 + lp1) >> 1);

					y0 += hm;
					y1 += hm;
					v.amq += v.dam;
				}
				y[2 * i] = y0;
				y[2 * i + 1] = y1;
			}
			if (v.dam && !s->cr) {	/* the end of a ramp: exactly there */
				v.amq = v.amt << 16;
				v.dam = 0;
			}
			s->vb = v;
		}
		s->lp[0] = lp0;
		s->lp[1] = lp1;
		s->bp[0] = bp0;
		s->bp[1] = bp1;
		s->sh[0] = sh0;
		s->sh[1] = sh1;
		s->acc = acc;
		/* 2: EQ bands, shelf (the dialogue presence of night and Voice comes with 3) */
		for (int b = 0; b < s->neq; b++) {
			luxsound_bq_block(&s->eq[b], &s->eqs[b][0], y, n);
			luxsound_bq_block(&s->eq[b], &s->eqs[b][1], y + 1, n);
		}
		if (s->sig & 16) {
			luxsound_bq_block(&s->tr, &s->trs[0], y, n);
			luxsound_bq_block(&s->tr, &s->trs[1], y + 1, n);
		}
		/* 3: the peak the level gain may lift (no further than -1 dBFS), the gain (night: the
		 * level gain and the compressor's), the peak limiter, the knee */
		{
			int32_t g = s->g, lg = s->lg, ceil = s->ceil;
			uint32_t pk = s->pk;

			if (s->sig & 32) {
				luxsound_bq_block(&s->dl, &s->dls[0], y, n);
				luxsound_bq_block(&s->dl, &s->dls[1], y + 1, n);
			}
			for (int i = 0; i < n; i++) {
				int32_t y0 = y[2 * i], y1 = y[2 * i + 1], a, k;

				a = y0 < 0 ? -y0 : y0;
				k = y1 < 0 ? -y1 : y1;
				a = k > a ? k : a;
				pk = (uint32_t)(a >> 8) > pk ? (uint32_t)(a >> 8) : pk;
				if (night) {
					int64_t o0, o1;
					int32_t m = y0 >> 8;

					k = y1 >> 8;
					s->npw += (int64_t)m * m + (int64_t)k * k;
					o0 = ((int64_t)y0 * s->nt) >> 24;
					o1 = ((int64_t)y1 * s->nt) >> 24;
					y0 = (int32_t)(o0 > (1 << 30) ? (1 << 30) : o0 < -(1 << 30) ? -(1 << 30) : o0);
					y1 = (int32_t)(o1 > (1 << 30) ? (1 << 30) : o1 < -(1 << 30) ? -(1 << 30) : o1);
					s->nt += s->ndt;
					if (++s->nn == LUXSOUND_NB) {
						s->nn = 0;
						luxsound_night_block(s, g);
					}
				} else {
					y0 = luxsound_mul(y0 > (1 << 28) ? (1 << 28) : y0 < -(1 << 28) ? -(1 << 28) : y0, g);
					y1 = luxsound_mul(y1 > (1 << 28) ? (1 << 28) : y1 < -(1 << 28) ? -(1 << 28) : y1, g);
				}
				g += dg;
				if (lim) {
					if (ceil != tceil) {	/* the volume's ceiling moves in ~20 ms */
						int32_t d = tceil - ceil;

						ceil = d > 1023 || d < -1023 ? ceil + (d >> 10) : tceil;
					}
					a = y0 < 0 ? -y0 : y0;
					k = y1 < 0 ? -y1 : y1;
					lg = luxsound_limit(lg, k > a ? k : a, ceil);
					if (lg != (1 << 28)) {
						y0 = luxsound_mul(y0, lg);
						y1 = luxsound_mul(y1, lg);
					}
				}
				pcm[2 * i] = luxsound_knee((y0 + 128) >> 8);
				pcm[2 * i + 1] = luxsound_knee((y1 + 128) >> 8);
			}
			s->g = g;
			s->lg = lg;
			s->ceil = ceil;
			s->pk = pk;
		}
		pcm += 2 * n;
		frames -= n;
	}
}

static inline void luxsound_run(struct luxsound *s, int16_t *pcm, int frames)
{
	if (s->dsp == 2)
		luxsound_run_t(s, pcm, frames, 1);
	else
		luxsound_run_t(s, pcm, frames, 0);
}

/* "-2.5" -> -25 with tenths, -2 without */
static inline int luxsound_num(const char *v, int tenths)
{
	int neg = 0, n = 0, f = 0;

	while (*v == ' ' || *v == '\t')
		v++;
	if (*v == '-' || *v == '+')
		neg = *v++ == '-';
	while (*v >= '0' && *v <= '9' && n < 100000)
		n = n * 10 + *v++ - '0';
	if (*v == '.' && v[1] >= '0' && v[1] <= '9')
		f = v[1] - '0';
	n = tenths ? n * 10 + f : n;
	return neg ? -n : n;
}

static inline void luxsound_key(struct luxsound_cfg *c, int *dsp, const char *k, const char *val)
{
	int v = luxsound_num(val, 0);

	if (!strcmp(k, "dsp")) *dsp = v, c->dsp = v < 0 ? 0 : v > 2 ? 2 : v, c->night = v == 2;
	else if (!strcmp(k, "bass")) c->bass = v;
	else if (!strcmp(k, "bass_hz")) c->bass_hz = v;
	else if (!strcmp(k, "level")) c->level = v;
	else if (!strcmp(k, "level_target")) c->target = v;
	else if (!strcmp(k, "level_boost")) c->boost = v;
	else if (!strcmp(k, "level_cut")) c->cut = v;
	else if (!strcmp(k, "treble_hz")) c->treble_hz = v;
	else if (!strcmp(k, "treble_db")) c->treble_db = luxsound_num(val, 1);
	else if (!strcmp(k, "limit")) c->limit = v;
	else if (!strcmp(k, "tone_bass")) c->tone_bass = v;
	else if (!strcmp(k, "tone_treble")) c->tone_treble = v;
	else if (!strcmp(k, "tone_voice")) c->tone_voice = v;
	else if (!strncmp(k, "eq", 2) && k[2] >= '1' && k[2] < '1' + LUXSOUND_NEQ && k[3] == '_') {
		int b = k[2] - '1';

		if (!strcmp(k + 4, "hz")) c->eq_hz[b] = v;
		else if (!strcmp(k + 4, "db")) c->eq_db[b] = luxsound_num(val, 1);
		else if (!strcmp(k + 4, "q")) c->eq_q[b] = luxsound_num(val, 1);
	}
}

/* Settings from a key = value file and PREFIX_KEY environment variables (the environment
 * wins); starts from the defaults; returns the dsp switch (0 = none of this, only the caller's
 * own limiter; 1 = on; 2 = night, which also sets cfg.night). Keys: dsp, bass, bass_hz, level,
 * level_target, level_boost, level_cut, eq1_hz .. eq4_hz, eq1_db .. eq4_db, eq1_q .. eq4_q,
 * treble_hz, treble_db, limit, tone_bass, tone_treble, tone_voice; *_db and *_q take one decimal
 * ("-2.5", "1.4"). The file and the prefix are kept in cfg: luxsound_process reads them again
 * when the file changes. */
static inline int luxsound_conf(struct luxsound_cfg *c, const char *path, const char *prefix)
{
	static const char *const luxsound_keys[] = {
		"dsp", "bass", "bass_hz", "level", "level_target", "level_boost", "level_cut",
		"eq1_hz", "eq1_db", "eq1_q", "eq2_hz", "eq2_db", "eq2_q", "eq3_hz", "eq3_db", "eq3_q",
		"eq4_hz", "eq4_db", "eq4_q", "treble_hz", "treble_db", "limit", "tone_bass", "tone_treble", "tone_voice"
	};
	char ln[160], k[32], v[32], env[64];
	int dsp = 1;
	FILE *f;

	luxsound_defaults(c);
	if (path && (f = fopen(path, "re"))) {
		while (fgets(ln, sizeof(ln), f))
			if (sscanf(ln, " %31[a-z0-9_] = %31[-+.0-9]", k, v) == 2)
				luxsound_key(c, &dsp, k, v);
		fclose(f);
	}
	for (unsigned i = 0; i < sizeof(luxsound_keys) / sizeof(luxsound_keys[0]); i++) {
		int n = snprintf(env, sizeof(env), "%s_%s", prefix, luxsound_keys[i]);
		const char *e;

		for (int j = 0; j < n && j < (int)sizeof(env); j++)
			if (env[j] >= 'a' && env[j] <= 'z') env[j] = (char)(env[j] - 32);
		if ((e = getenv(env)) && e[0])
			luxsound_key(c, &dsp, luxsound_keys[i], e);
	}
	c->conf = path;
	c->prefix = prefix;
	return dsp;
}

/* the bottom of a dip: the new settings in silence (the filters from zero when they had not run
 * or the EQ bands or the harmonics changed; a new shelf from zero), then back up */
static inline void luxsound_switch(struct luxsound *s)
{
	unsigned old = s->sig;
	int was = s->dsp;

	s->cfg = s->pend;
	s->pendf = 0;
	s->dsp = s->cfg.dsp;
	luxsound_stages(s);
	if (!was || ((old ^ s->sig) & 0x4f))
		luxsound_reset(s);
	else if ((old ^ s->sig) & 16)
		memset(s->trs, 0, sizeof(s->trs));
	luxsound_night_init(s);
	if (s->dsp == 2 && was && s->nsub)	/* the compressor from the last 100 ms of the meter */
		s->nenv = (int64_t)(s->sub[(s->nsub - 1) & 3] / (2 * LUXSOUND_SUB));
	s->xin = LUXSOUND_XF;
}

/* new gains for the same stages: from where they are now to s->cfg's in LUXSOUND_CR frames */
static inline void luxsound_retune(struct luxsound *s)
{
	int eqi[LUXSOUND_NEQ], neq;

	luxsound_design(&s->cfg, s->rt, eqi, &neq, &s->amt_t);
	for (int k = 0; k < s->neq; k++)
		s->rf[k] = s->eq[k];
	s->rf[LUXSOUND_NEQ] = s->tr;
	s->rf[LUXSOUND_NEQ + 1] = s->dl;
	s->amf = s->vb.amt;
	s->cr = LUXSOUND_CR;
}

/* New settings while playing (luxsound_conf's file again, luxsound_dsp): the dsp switch, bass,
 * the EQ, the shelf and the tone are taken over; the rest (the levelling the caller chose, the
 * high-pass) stays. New gains for the stages in use ramp there in LUXSOUND_CR frames (11 ms);
 * other stages or another dsp mode come in a dip: LUXSOUND_XF frames down, the switch in
 * silence, as many back up (5 + 5 ms), so neither clicks. */
static inline void luxsound_change(struct luxsound *s, const struct luxsound_cfg *n)
{
	struct luxsound_cfg c = s->pendf ? s->pend : s->cfg;
	struct luxsound_bq bq[LUXSOUND_NEQ + 2];
	int eqi[LUXSOUND_NEQ], neq;
	int32_t amt;

	c.dsp = n->dsp == 2 || n->night ? 2 : n->dsp > 0;
	c.night = c.dsp == 2;
	c.bass = n->bass < 0 ? 0 : n->bass > 200 ? 200 : n->bass;
	memcpy(c.eq_hz, n->eq_hz, sizeof(c.eq_hz));
	memcpy(c.eq_db, n->eq_db, sizeof(c.eq_db));
	memcpy(c.eq_q, n->eq_q, sizeof(c.eq_q));
	c.treble_hz = n->treble_hz;
	c.treble_db = n->treble_db;
	c.tone_bass = n->tone_bass;
	c.tone_treble = n->tone_treble;
	c.tone_voice = n->tone_voice;
	if (!s->pendf && c.dsp == s->dsp &&
	    (!s->dsp || luxsound_design(&c, bq, eqi, &neq, &amt) == s->sig)) {
		s->cfg = c;
		if (s->dsp)
			luxsound_retune(s);
		else
			luxsound_stages(s);	/* nothing of it is heard */
		return;
	}
	s->pend = c;
	s->pendf = 1;
	if (!s->xf) {			/* down from where a dip coming up is */
		s->xf = s->xin ? LUXSOUND_XF - s->xin : LUXSOUND_XF;
		s->xin = 0;
		if (!s->xf)
			luxsound_switch(s);
	}
}

/* luxsound_conf's file again when it changed (Settings > Sound writes it) */
static inline void luxsound_conf_check(struct luxsound *s)
{
	struct luxsound_cfg c;
	int64_t mt = s->cmt, sz = s->csz;
	long mtn = s->cmtn;
	uint64_t ino = s->cino;

	luxsound_stamp(s);
	if (mt == s->cmt && mtn == s->cmtn && sz == s->csz && ino == s->cino)
		return;
	luxsound_conf(&c, s->cfg.conf, s->cfg.prefix);
	luxsound_change(s, &c);
}

/* the dsp switch while playing (luxaud's "dsp N" from the menu): the file again at once, d over it */
static inline void luxsound_dsp(struct luxsound *s, int d)
{
	struct luxsound_cfg c = s->pendf ? s->pend : s->cfg;

	if (s->cfg.conf) {
		luxsound_stamp(s);
		luxsound_conf(&c, s->cfg.conf, s->cfg.prefix);
	}
	c.dsp = d < 0 ? 0 : d > 2 ? 2 : d;
	c.night = c.dsp == 2;
	luxsound_change(s, &c);
}

/* n frames of a dip (no more than what is left of its half): down to silence, the switch, up */
static inline void luxsound_fade(struct luxsound *s, int16_t *pcm, int n)
{
	const int down = s->xf != 0;
	int g = down ? s->xf : LUXSOUND_XF - s->xin;	/* of LUXSOUND_XF */

	for (int i = 0; i < n; i++) {
		g += down ? -1 : 1;
		pcm[2 * i] = (int16_t)(pcm[2 * i] * g / LUXSOUND_XF);
		pcm[2 * i + 1] = (int16_t)(pcm[2 * i + 1] * g / LUXSOUND_XF);
	}
	if (!down) {
		s->xin -= n;
	} else if (!(s->xf -= n)) {
		luxsound_switch(s);
	}
}

/* |H| of one biquad at hz, dB * 256 (for pictures: the menu's curve of what the stages do) */
static inline int luxsound_bq_db(const struct luxsound_bq *b, int hz)
{
	int64_t sn, cs, s2, c2, br, bi, ar, ai;

	luxsound_sincos(luxsound_w(hz), &sn, &cs);
	c2 = 2 * ((cs * cs) >> 28) - (1LL << 28);
	s2 = 2 * ((sn * cs) >> 28);
	/* B(e^-jw) = b0 + b1 e^-jw + b2 e^-2jw, Q28, then Q26 so the squares fit */
	br = (b->b0 + ((b->b1 * cs) >> 28) + ((b->b2 * c2) >> 28)) >> 2;
	bi = (((b->b1 * sn) >> 28) + ((b->b2 * s2) >> 28)) >> 2;
	ar = ((1LL << 28) + ((b->a1 * cs) >> 28) + ((b->a2 * c2) >> 28)) >> 2;
	ai = (((b->a1 * sn) >> 28) + ((b->a2 * s2) >> 28)) >> 2;
	return luxsound_db_q8((uint64_t)(br * br + bi * bi)) - luxsound_db_q8((uint64_t)(ar * ar + ai * ai));
}

/* the response of the EQ, the shelf and the dialogue band in use at hz, dB * 256 (the
 * high-pass and the harmonics left out) */
static inline int luxsound_resp_db(const struct luxsound *s, int hz)
{
	int d = 0;

	for (int k = 0; k < s->neq; k++)
		d += luxsound_bq_db(&s->eq[k], hz);
	if (s->sig & 16)
		d += luxsound_bq_db(&s->tr, hz);
	if (s->sig & 32)
		d += luxsound_bq_db(&s->dl, hz);
	return d;
}

static inline void luxsound_process(struct luxsound *s, int16_t *pcm, int frames)
{
	/* after 100 ms of digital silence the filters start from zero: their last fractions (a
	 * dead band of the state-variable filter, a few 1/256 of a sample) never leave otherwise,
	 * and the gain (night: up to +36 dB) could make them an audible step */
	{
		const uint32_t *w = (const uint32_t *)(const void *)pcm;
		uint32_t any = 0;

		for (int i = 0; i < frames; i++)
			any |= w[i];
		if (any) {
			s->zr = 0;
		} else if (s->zr < 4800 && (s->zr += frames) >= 4800) {
			s->lp[0] = s->lp[1] = s->bp[0] = s->bp[1] = s->sh[0] = s->sh[1] = 0;
			luxsound_reset(s);
		}
	}
	if (s->cfg.conf && s->vfr + frames >= 24000)
		luxsound_conf_check(s);		/* every 500 ms, as the volume file */
	luxsound_vol_check(s, frames);
	while (frames > 0) {
		int n = frames;

		if (s->dsp && LUXSOUND_SUB - s->n < n)
			n = LUXSOUND_SUB - s->n;
		if (s->xf && s->xf < n)
			n = s->xf;
		else if (s->xin && s->xin < n)
			n = s->xin;
		if (s->dsp) {
			luxsound_run(s, pcm, n);
			s->n += n;
			if (s->n == LUXSOUND_SUB)
				luxsound_block(s);
		}
		if (s->xf || s->xin)
			luxsound_fade(s, pcm, n);
		pcm += 2 * n;
		frames -= n;
	}
}
#endif
