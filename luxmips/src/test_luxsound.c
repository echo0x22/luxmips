/* SPDX-License-Identifier: GPL-2.0-only */
/* luxsound.h on the laptop: filter responses, harmonics of a 60 Hz sine, full-scale squares
 * (built with -fsanitize=undefined: any 32-bit overflow stops the test), levelling of a quiet
 * and a loud track, no clicks; the EQ and the shelf against their double-precision design,
 * full-scale squares and noise through the strongest settings, a leveller that does not hear
 * the added bass, the peak limiter, night mode, the amplifier's ceiling at high volume, Settings >
 * Sound's tone (tone_bass, tone_treble, tone_voice) and new settings from the file while playing.
 *   cc -O2 -Wall -fsanitize=undefined -fno-sanitize-recover=all -o test_luxsound test_luxsound.c -lm && ./test_luxsound */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "luxsound.h"

#define RATE	48000
static int fail;

static void check(int ok, const char *fmt, double a, double b)
{
	printf("%s ", ok ? "PASS" : "FAIL");
	printf(fmt, a, b);
	printf("\n");
	fail |= !ok;
}

static void noeq(struct luxsound_cfg *c)
{
	for (int i = 0; i < LUXSOUND_NEQ; i++)
		c->eq_db[i] = 0;
}

/* tests 1-6 look at the high-pass, the harmonics and the levelling alone: EQ and shelf off */
static struct luxsound_cfg cfg(int bass, int hz, int level)
{
	struct luxsound_cfg c;

	luxsound_defaults(&c);
	c.bass = bass;
	c.bass_hz = hz;
	c.level = level;
	noeq(&c);
	c.treble_db = 0;
	return c;
}

/* the RBJ cookbook design in double: b[3], a[3] with a[0] = 1 */
static void design(int shelf, double hz, double gdb, double q, double *b, double *a)
{
	double A = pow(10, gdb / 40), w = 2 * M_PI * hz / RATE, c = cos(w), sn = sin(w), a0;

	if (!shelf) {
		double al = sn / (2 * q);

		b[0] = 1 + al * A; b[1] = -2 * c; b[2] = 1 - al * A;
		a0 = 1 + al / A; a[1] = -2 * c; a[2] = 1 - al / A;
	} else {
		double al = sn / 2 * sqrt(2), s = 2 * sqrt(A) * al;

		b[0] = A * ((A + 1) + (A - 1) * c + s); b[1] = -2 * A * ((A - 1) + (A + 1) * c);
		b[2] = A * ((A + 1) + (A - 1) * c - s);
		a0 = (A + 1) - (A - 1) * c + s; a[1] = 2 * ((A - 1) - (A + 1) * c); a[2] = (A + 1) - (A - 1) * c - s;
	}
	for (int i = 0; i < 3; i++)
		b[i] /= a0;
	a[1] /= a0;
	a[2] /= a0;
	a[0] = 1;
}

/* |H| in dB at hz */
static double resp(const double *b, const double *a, double hz)
{
	double w = 2 * M_PI * hz / RATE;
	double nr = b[0] + b[1] * cos(w) + b[2] * cos(2 * w), ni = -b[1] * sin(w) - b[2] * sin(2 * w);
	double dr = 1 + a[1] * cos(w) + a[2] * cos(2 * w), di = -a[1] * sin(w) - a[2] * sin(2 * w);

	return 10 * log10((nr * nr + ni * ni) / (dr * dr + di * di));
}

/* noise: uniform, one-pole band lo..hi (coefficients), rms dBFS in each channel */
static void noise(int16_t *t, int n, double klo, double khi, double lvl, uint32_t *r)
{
	double lp = 0, hp = 0, e = 0, *w = malloc((size_t)n * sizeof(*w));

	for (int i = 0; i < n; i++) {
		*r = *r * 1664525u + 1013904223u;
		lp += khi * ((int32_t)*r / 2147483648.0 - lp);
		hp += klo * (lp - hp);
		w[i] = lp - hp;
		e += w[i] * w[i];
	}
	for (int i = 0; i < n; i++)
		t[2 * i] = t[2 * i + 1] = (int16_t)fmax(-32768, fmin(32767,
				lrint(w[i] / sqrt(e / n) * 32768 * pow(10, lvl / 20.0))));
	free(w);
}

static void sine(int16_t *p, int n, double hz, double amp)
{
	for (int i = 0; i < n; i++)
		p[2 * i] = p[2 * i + 1] = (int16_t)lrint(amp * sin(2 * M_PI * hz * i / RATE));
}

/* amplitude of one frequency in the left channel of p[from..n) (Goertzel) */
static double tone(const int16_t *p, int from, int n, double hz)
{
	double w = 2 * M_PI * hz / RATE, c = 2 * cos(w), s1 = 0, s2 = 0, s0;

	for (int i = from; i < n; i++) {
		s0 = p[2 * i] + c * s1 - s2;
		s2 = s1;
		s1 = s0;
	}
	return 2 * sqrt(s1 * s1 + s2 * s2 - c * s1 * s2) / (n - from);
}

static double rms(const int16_t *p, int from, int n)
{
	double e = 0;

	for (int i = from; i < n; i++)
		e += (double)p[2 * i] * p[2 * i] + (double)p[2 * i + 1] * p[2 * i + 1];
	return sqrt(e / (2.0 * (n - from)));
}

static double db(double r) { return 20 * log10(r); }

/* the defaults with tone (bass, treble, voice), no levelling, no volume file */
static struct luxsound_cfg tcfg(int tb, int tt, int voice)
{
	struct luxsound_cfg c;

	luxsound_defaults(&c);
	c.level = 0;
	c.volume = "/nonexistent/volume";
	c.tone_bass = tb;
	c.tone_treble = tt;
	c.tone_voice = voice;
	return c;
}

/* the level of hz (dB) after the stages of tcfg(tb, tt, voice), a -26 dBFS sine */
static double tlevel(int tb, int tt, int voice, double hz)
{
	static int16_t b[RATE * 2];
	struct luxsound_cfg c = tcfg(tb, tt, voice);
	struct luxsound s;

	luxsound_init(&s, &c);
	sine(b, RATE, hz, 1640);
	luxsound_process(&s, b, RATE);
	return db(tone(b, RATE / 2, RATE, hz) / 1640);
}

/* 14. Settings > Sound's tone with the dsp on: the 150 Hz band moves 0.6 dB a step down to flat
 * at -10 and 0.4 dB a step up; the shelf 1.2 dB a step (to +12 dB at most): the response at
 * 150 Hz and 5 kHz against the double-precision design; -10 takes the harmonics away; Voice
 * puts +3 dB at 2.5 kHz; luxsound_resp_db (the menu's curve) against the design */
static void tone_tests(void)
{
	static const int st[] = { -10, -5, -1, 1, 5, 10 };
	static const double eqd[] = { 0, 3, 5.4, 6.4, 8, 10 }, trd[] = { -9, -3, 1.8, 4.2, 9, 12 };
	static int16_t b[RATE * 2];
	double base150 = tlevel(0, 0, 0, 150), base5k = tlevel(0, 0, 0, 5000), bq[3], aq[3], b0[3], a0[3];
	struct luxsound_cfg c;
	struct luxsound s;

	for (unsigned k = 0; k < sizeof(st) / sizeof(st[0]); k++) {
		double d150 = tlevel(st[k], 0, 0, 150) - base150, d5k = tlevel(0, st[k], 0, 5000) - base5k, w150, w5k;

		design(0, 150, eqd[k], 1.0, bq, aq);
		design(0, 150, 6, 1.0, b0, a0);
		w150 = resp(bq, aq, 150) - resp(b0, a0, 150);
		design(1, 5000, trd[k], 1, bq, aq);
		design(1, 5000, 3, 1, b0, a0);
		w5k = resp(bq, aq, 5000) - resp(b0, a0, 5000);
		printf("     tone %+3d: 150 Hz %+6.2f dB (design %+6.2f), 5 kHz %+6.2f dB (design %+6.2f)\n",
		       st[k], d150, w150, d5k, w5k);
		check(fabs(d150 - w150) < 0.15 && fabs(d5k - w5k) < 0.15,
		      "tone_bass moves 150 Hz by %+.2f dB, tone_treble 5 kHz by %+.2f dB, as designed", d150, d5k);
	}
	/* harmonics of a 60 Hz sine at -12 dBFS: there at 0, gone at -10 */
	for (int k = 0; k < 2; k++) {
		double amp = 32767 * pow(10, -12 / 20.0), a2, a3;

		c = tcfg(k ? -10 : 0, 0, 0);
		luxsound_init(&s, &c);
		sine(b, RATE, 60, amp);
		luxsound_process(&s, b, RATE);
		a2 = db(tone(b, RATE / 2, RATE, 120) / amp + 1e-9);
		a3 = db(tone(b, RATE / 2, RATE, 180) / amp + 1e-9);
		check(k ? a2 < -60 && a3 < -60 : a2 > -20 && a3 > -20,
		      k ? "tone_bass -10: no harmonics (120 Hz %.1f, 180 Hz %.1f dB)" : "tone_bass 0: harmonics (120 Hz %.1f, 180 Hz %.1f dB)", a2, a3);
	}
	{
		double d = tlevel(0, 0, 1, 2500) - tlevel(0, 0, 0, 2500);

		check(fabs(d - 3) < 0.15, "tone_voice: %+.2f dB at 2.5 kHz (want +3)%.0s", d, 0);
	}
	/* the menu's curve */
	{
		static const int hz[] = { 60, 100, 150, 225, 300, 849, 2500, 3200, 5000, 6500, 9000, 12000 };
		double worst = 0;

		c = tcfg(5, -3, 1);
		luxsound_init(&s, &c);
		for (unsigned k = 0; k < sizeof(hz) / sizeof(hz[0]); k++) {
			double w = 0;
			static const double band[4][3] = { { 150, 8, 1 }, { 300, -2.5, 1.4 }, { 6500, 4, 1 }, { 2500, 3, 0.8 } };

			for (int j = 0; j < 4; j++) {
				design(0, band[j][0], band[j][1], band[j][2], bq, aq);
				w += resp(bq, aq, hz[k]);
			}
			design(1, 5000, 3 - 3.6, 1, bq, aq);
			w += resp(bq, aq, hz[k]);
			worst = fmax(worst, fabs(luxsound_resp_db(&s, hz[k]) / 256.0 - w));
		}
		check(worst < 0.1, "luxsound_resp_db against the design: worst %.3f dB%.0s", worst, 0);
	}
	/* the keys from the file and the environment */
	{
		char path[] = "/tmp/luxsound-conf-XXXXXX";
		int fd = mkstemp(path), d;
		FILE *f = fdopen(fd, "w");

		fputs("dsp = 2\ntone_bass = -4\ntone_treble = 7\ntone_voice = 1\n", f);
		fclose(f);
		setenv("LUXTEST_TONE_TREBLE", "-2", 1);
		d = luxsound_conf(&c, path, "LUXTEST");
		unsetenv("LUXTEST_TONE_TREBLE");
		check(d == 2 && c.dsp == 2 && c.night && c.tone_bass == -4 && c.tone_treble == -2 && c.tone_voice == 1 &&
		      c.conf == path, "tone keys read: bass %.0f, treble %.0f (the environment's)", c.tone_bass, c.tone_treble);
		unlink(path);
	}
}

/* 15. Settings changed in the file while a sine plays (1152-frame calls as the players make):
 * the new sound within 0.6 s, the change no larger a step between samples than the sine's own
 * before or after (new gains ramp; new stages and dsp modes come in a dip) */
static void live_case(const char *name, const char *from, const char *to, double hz, double amp, double want_db,
		      int same, int dyn)
{
	static int16_t b[RATE * 3 * 2], in[RATE * 3 * 2];
	const int n = RATE * 3, at = RATE;
	char path[] = "/tmp/luxsound-live-XXXXXX";
	int fd = mkstemp(path);
	struct luxsound_cfg c;
	struct luxsound s;
	double before, after, d0 = 0, d1 = 0, dx = 0, p0 = 1, p1 = 1, px = 1;
	FILE *f = fdopen(fd, "w");

	fputs(from, f);
	fclose(f);
	luxsound_conf(&c, path, "LUXTEST");
	c.level = 0;
	c.volume = "/nonexistent/volume";
	luxsound_init(&s, &c);
	sine(b, n, hz, amp);
	memcpy(in, b, sizeof(b));
	for (int i = 0; i < n; i += 1152) {
		if (i >= at && i < at + 1152) {
			f = fopen(path, "w");
			fputs(to, f);
			fclose(f);
		}
		luxsound_process(&s, b + 2 * i, n - i < 1152 ? n - i : 1152);
	}
	before = db(tone(b, at / 2, at, hz) / amp);
	after = db(tone(b, at + RATE * 6 / 10, n, hz) / amp);
	for (int i = 1; i < n; i++) {
		double d = abs(b[2 * i] - b[2 * i - 2]), p = abs(b[2 * i]);

		if (i > at / 2 && i < at)
			d0 = fmax(d0, d), p0 = fmax(p0, p);
		else if (i >= at && i < at + RATE * 6 / 10)
			dx = fmax(dx, d), px = fmax(px, p);
		else if (i >= at + RATE * 6 / 10)
			d1 = fmax(d1, d), p1 = fmax(p1, p);
	}
	printf("     %s: %+.2f -> %+.2f dB at %.0f Hz; largest step %.0f before, %.0f in the change, %.0f after\n",
	       name, before, after, hz, d0, dx, d1);
	/* night's compressor settles slowly after the switch (its 400 ms release): there the largest
	 * step against the largest sample in the same stretch */
	if (dyn)
		printf("     (step / peak: %.4f before, %.4f in the change, %.4f after)\n", d0 / p0, dx / px, d1 / p1);
	check((isnan(want_db) || fabs(after - before - want_db) < 0.2) &&
	      (dyn ? dx / px <= fmax(d0 / p0, d1 / p1) * 1.02 : dx <= fmax(d0, d1) * 1.02 + 2),
	      "live change: %+.2f dB (want %+.2f), no click", after - before, want_db);
	if (same) {
		int diff = 0;

		for (int i = at + RATE * 6 / 10; i < n; i++)
			diff |= b[2 * i] != in[2 * i];
		check(!diff, "dsp = 0 while playing: the sound passes untouched (%.0f)%.0s", diff, 0);
	}
	unlink(path);
}

static void live_tests(void)
{
	double bq[3], aq[3], b0[3], a0[3];

	design(1, 5000, 12, 1, bq, aq);
	design(1, 5000, -9, 1, b0, a0);
	live_case("tone_bass 0 -> 5", "dsp = 1\n", "dsp = 1\ntone_bass = 5\n", 150, 8000, 2, 0, 0);
	live_case("tone_bass 3 -> -2", "dsp = 1\ntone_bass = 3\n", "dsp = 1\ntone_bass = -2\n", 150, 8000, -2.4, 0, 0);
	live_case("tone_treble -10 -> 10", "dsp = 1\ntone_treble = -10\n", "dsp = 1\ntone_treble = 10\n", 5000, 4000,
		  resp(bq, aq, 5000) - resp(b0, a0, 5000), 0, 0);
	live_case("tone_voice 0 -> 1", "dsp = 1\n", "dsp = 1\ntone_voice = 1\n", 2500, 8000, 3, 0, 0);
	live_case("tone_bass -10 -> 0", "dsp = 1\ntone_bass = -10\n", "dsp = 1\n", 150, 8000, 6, 0, 0);
	live_case("dsp 1 -> 2 (night, voice)", "dsp = 1\n", "dsp = 2\ntone_voice = 1\n", 440, 3000, NAN, 0, 1);
	live_case("dsp 1 -> 0", "dsp = 1\n", "dsp = 0\n", 1000, 8000, 0, 1, 0);
	live_case("dsp 0 -> 1", "dsp = 0\n", "dsp = 1\n", 1000, 8000, 0, 0, 0);
	/* luxaud's "dsp N" (luxsound_dsp, no file): off within the call's 5 + 5 ms dip, then untouched */
	{
		static int16_t b[RATE * 2], in[RATE * 2];
		struct luxsound_cfg c = tcfg(0, 0, 0);
		struct luxsound s;
		int diff = 0;

		luxsound_init(&s, &c);
		sine(b, RATE, 1000, 8000);
		memcpy(in, b, sizeof(b));
		luxsound_process(&s, b, RATE / 2);
		luxsound_dsp(&s, 0);
		luxsound_process(&s, b + RATE, RATE / 2);
		for (int i = RATE / 2 + 2 * LUXSOUND_XF; i < RATE; i++)
			diff |= b[2 * i] != in[2 * i];
		check(!diff && s.dsp == 0, "luxsound_dsp(0): the sound passes after the dip (%.0f), dsp %.0f", diff, s.dsp);
	}
}

int main(void)
{
	const int n = RATE * 2;
	static int16_t buf[RATE * 2 * 2];
	struct luxsound s;
	struct luxsound_cfg c;

	/* 1. the high-pass alone: Butterworth at 110 Hz */
	static const double hzs[] = { 30, 55, 110, 220, 1000, 8000 }, want[] = { -24.4, -12.4, -3.0, -0.3, 0, 0 };
	for (unsigned k = 0; k < sizeof(hzs) / sizeof(hzs[0]); k++) {
		c = cfg(0, 110, 0);
		luxsound_init(&s, &c);
		sine(buf, n, hzs[k], 8000);
		luxsound_process(&s, buf, n);
		double g = db(tone(buf, RATE, n, hzs[k]) / 8000);
		printf("     high-pass %5.0f Hz: %6.2f dB (Butterworth %.1f)\n", hzs[k], g, want[k]);
		check(fabs(g - want[k]) < (hzs[k] < 50 ? 2.0 : 0.5), "high-pass gain %.2f dB, want %.1f", g, want[k]);
	}

	/* 2. impulse: it dies away, and silence stays silent */
	c = cfg(100, 110, 0);
	luxsound_init(&s, &c);
	memset(buf, 0, sizeof(buf));
	buf[0] = buf[1] = 16000;
	luxsound_process(&s, buf, n);
	{
		int tail = 0;
		double e = 0;

		for (int i = RATE / 5; i < n; i++)
			tail |= buf[2 * i] | buf[2 * i + 1];
		for (int i = 0; i < 4800; i++)
			e += abs(buf[2 * i]);
		check(tail == 0 && e > 16000, "impulse: %.0f after 200 ms (want 0), sum |h| %.0f", (double)tail, e);
	}
	luxsound_init(&s, &c);
	memset(buf, 0, sizeof(buf));
	luxsound_process(&s, buf, n);
	check(rms(buf, 0, n) == 0, "silence in, silence out (rms %.1f)%.0s", rms(buf, 0, n), 0);

	/* 3. harmonics of a 60 Hz sine at -12 dBFS and -24 dBFS: the 2nd..4th appear, linear in level */
	double h2[2] = { 0, 0 };
	for (int lvl = 0; lvl < 2; lvl++) {
		double amp = 32767 * pow(10, (lvl ? -24 : -12) / 20.0);

		c = cfg(100, 110, 0);
		luxsound_init(&s, &c);
		sine(buf, n, 60, amp);
		luxsound_process(&s, buf, n);
		double f1 = db(tone(buf, RATE, n, 60) / amp), a2 = db(tone(buf, RATE, n, 120) / amp);
		double a3 = db(tone(buf, RATE, n, 180) / amp), a4 = db(tone(buf, RATE, n, 240) / amp);
		double a5 = db(tone(buf, RATE, n, 300) / amp + 1e-9);
		printf("     60 Hz at %d dBFS, bass 100: 60 Hz %.1f, 120 Hz %.1f, 180 Hz %.1f, 240 Hz %.1f, 300 Hz %.1f dB\n",
		       lvl ? -24 : -12, f1, a2, a3, a4, a5);
		check(f1 < -9 && f1 > -13, "fundamental %.1f dB (high-passed: -10.6 expected)%.0s", f1, 0);
		check(a2 > -9 && a2 < 0 && a3 > -10 && a3 < 0 && a4 > -16 && a4 < -3,
		      "2nd %.1f dB, 3rd %.1f dB of the input level", a2, a3);
		check(a5 < a4 - 10, "no 5th: %.1f dB under the 4th %.1f", a5, a4);
		h2[lvl] = a2;
	}
	check(fabs(h2[0] - h2[1]) < 1.0, "harmonics follow the level linearly: %.2f vs %.2f dB", h2[0], h2[1]);
	/* a 1 kHz tone has no bass: nothing added at 2 or 3 kHz */
	c = cfg(100, 110, 0);
	luxsound_init(&s, &c);
	sine(buf, n, 1000, 16000);
	luxsound_process(&s, buf, n);
	check(tone(buf, RATE, n, 2000) < 16 && tone(buf, RATE, n, 3000) < 16,
	      "1 kHz tone at 16000: 2 kHz %.2f, 3 kHz %.2f (want 60 dB under it, < 16)", tone(buf, RATE, n, 2000), tone(buf, RATE, n, 3000));

	/* 4. full-scale squares (50 Hz, 1 kHz, Nyquist) with everything up: no overflow, no wrap */
	static const int periods[] = { 960, 48, 2 };
	for (unsigned k = 0; k < 3; k++) {
		int peak = 0, wrong = 0;

		c = cfg(200, 110, 1);
		c.boost = 12;
		c.start_q8 = 6 * 256;
		luxsound_init(&s, &c);
		for (int i = 0; i < n; i++)
			buf[2 * i] = buf[2 * i + 1] = (i % periods[k]) < periods[k] / 2 ? 32767 : -32768;
		luxsound_process(&s, buf, n);
		for (int i = 0; i < n; i++) {
			int v = buf[2 * i], ph = i % periods[k];

			peak = abs(v) > peak ? abs(v) : peak;
			/* 1 kHz: the middle of each half period keeps its sign */
			if (periods[k] == 48 && ((ph >= 8 && ph < 16 && v <= 0) || (ph >= 32 && ph < 40 && v >= 0)))
				wrong++;
		}
		check(peak <= 31800 && wrong == 0, "square period %.0f: peak %.0f", periods[k], peak);
		if (wrong)
			printf("     %d samples with the wrong sign\n", wrong);
	}

	/* 5. levelling: a quiet (-30 dBFS) and a loud (-10 dBFS) track, each a new luxaud starting
	 * from the gain the last one ended with (never above 0 dB), noise 200 Hz..4 kHz-ish */
	{
		static const int lv[] = { -10, -30, -10 };
		const int tn = RATE * 12;
		int16_t *t = malloc((size_t)tn * 4);
		int start = 0;
		double out[3];
		uint32_t r = 1;

		for (int k = 0; k < 3; k++) {
			double lp = 0, hp = 0, e = 0, *w = malloc((size_t)tn * sizeof(*w));
			int conv = -1;

			for (int i = 0; i < tn; i++) {	/* uniform noise, one-pole band 200 Hz..4 kHz */
				r = r * 1664525u + 1013904223u;
				lp += 0.41 * ((int32_t)r / 2147483648.0 - lp);
				hp += 0.026 * (lp - hp);
				w[i] = lp - hp;
				e += w[i] * w[i];
			}
			for (int i = 0; i < tn; i++)	/* lv dBFS rms in each channel */
				t[2 * i] = t[2 * i + 1] = (int16_t)fmax(-32768, fmin(32767,
						lrint(w[i] / sqrt(e / tn) * 32768 * pow(10, lv[k] / 20.0))));
			free(w);
			double in = db(rms(t, 0, tn) / 32768);
			c = cfg(60, 110, 1);
			c.start_q8 = start;
			luxsound_init(&s, &c);
			double gains[120];
			for (int b = 0; b < tn / 4800; b++) {
				luxsound_process(&s, t + b * 4800 * 2, 4800);
				gains[b] = s.gain_q8 / 256.0;
			}
			for (int b = 0; b < tn / 4800; b++)
				if (conv < 0 && fabs(gains[b] - gains[tn / 4800 - 1]) < 1.0)
					conv = b;
			out[k] = db(rms(t, tn - RATE * 2, tn) / 32768);
			printf("     track %d at %.1f dBFS: out %.1f dBFS, gain %+.2f dB (from %+.1f), within 1 dB of it after %.1f s, level %.1f\n",
			       k + 1, in, out[k], gains[tn / 4800 - 1], start / 256.0, conv / 10.0, s.level_q8 / 256.0);
			check(conv >= 0 && conv <= 60, "track %.0f converged within 6 s (%.1f s)", k + 1, conv / 10.0);
			start = s.gain_q8 < 0 ? s.gain_q8 : 0;
		}
		check(fabs(out[0] - out[1]) < 14.5 && fabs(out[2] - out[0]) < 0.5,
		      "loud vs quiet track: %.1f dB apart (20 dB before), loud track again within %.2f dB",
		      fabs(out[0] - out[1]), fabs(out[2] - out[0]));
		/* the noise reads 3.0 + 3.4 dB (stereo, shelf) above its rms */
		check(fabs(out[0] - (c.target - 3.01 - 3.4)) < 1.0, "loud track ends at %.1f dBFS rms (target: %.1f)",
		      out[0], c.target - 3.01 - 3.4);
		free(t);
	}

	/* 6. no clicks: a 1 kHz sine while the gain ramps 9 dB up, and 60 Hz kicks (bursts that
	 * start abruptly) through the virtual bass: no step beyond the signal's own slope */
	{
		int16_t *t = malloc((size_t)RATE * 10 * 4);
		double maxd = 0;

		c = cfg(60, 110, 1);
		c.start_q8 = -9 * 256;
		luxsound_init(&s, &c);
		sine(t, RATE * 10, 1000, 8000);
		luxsound_process(&s, t, RATE * 10);
		for (int i = 1; i < RATE * 10; i++)
			maxd = fmax(maxd, abs(t[2 * i] - t[2 * i - 2]));
		double bound = 2 * M_PI * 1000 / RATE * 8000 * pow(10, 6 / 20.0);
		check(maxd <= bound * 1.02 && s.gain_q8 > 0, "gain ramp: largest step %.0f, a sine at +6 dB has %.0f", maxd, bound);

		/* kicks: 60 Hz, 150 ms, 3 per second, at -6 dBFS, starting with a kink; a click is a
		 * spike of the second difference: the output's must stay under the input's */
		double ind = 0;
		for (int i = 0; i < RATE * 10; i++) {
			int ph = i % 16000;
			double v = ph < 7200 ? 16000 * sin(2 * M_PI * 60 * ph / RATE) * exp(-ph / 3000.0) : 0;

			t[2 * i] = t[2 * i + 1] = (int16_t)lrint(v);
			if (i > 1)
				ind = fmax(ind, fabs((double)t[2 * i] - 2 * t[2 * i - 2] + t[2 * i - 4]));
		}
		c = cfg(100, 110, 0);
		luxsound_init(&s, &c);
		luxsound_process(&s, t, RATE * 10);
		maxd = 0;
		for (int i = 2; i < RATE * 10; i++)
			maxd = fmax(maxd, abs(t[2 * i] - 2 * t[2 * i - 2] + t[2 * i - 4]));
		check(maxd <= ind, "kicks: largest second difference %.0f, input %.0f", maxd, ind);
		free(t);
	}

	/* 7. each EQ band and the shelf alone, then all of them (no high-pass, no harmonics, no
	 * levelling): sines at 3000 (+9 dB stays under the knee) against |H| of the double design */
	{
		static const double fq[] = { 75, 150, 300, 1000, 5000, 6500, 10000 };
		static const char *const what[] = { "EQ 150 Hz +6 dB Q 1    ", "EQ 300 Hz -2.5 dB Q 1.4",
						     "EQ 6.5 kHz +4 dB Q 1   ", "shelf 5 kHz +3 dB      ",
						     "all (the defaults)     " };
		double bb[4][3], aa[4][3];

		design(0, 150, 6, 1.0, bb[0], aa[0]);
		design(0, 300, -2.5, 1.4, bb[1], aa[1]);
		design(0, 6500, 4, 1.0, bb[2], aa[2]);
		design(1, 5000, 3, 0, bb[3], aa[3]);
		for (int which = 0; which < 5; which++) {
			for (unsigned k = 0; k < sizeof(fq) / sizeof(fq[0]); k++) {
				double want = 0;

				for (int j = 0; j < 4; j++)
					if (which == 4 || which == j)
						want += resp(bb[j], aa[j], fq[k]);
				luxsound_defaults(&c);
				c.bass = 0;
				c.bass_hz = 0;
				c.level = 0;
				for (int j = 0; j < 3; j++)
					if (which != 4 && which != j)
						c.eq_db[j] = 0;
				if (which != 4 && which != 3)
					c.treble_db = 0;
				luxsound_init(&s, &c);
				sine(buf, n, fq[k], 3000);
				luxsound_process(&s, buf, n);
				double g = db(tone(buf, RATE, n, fq[k]) / 3000);
				printf("     %s %5.0f Hz: %6.2f dB (design %6.2f)\n", what[which], fq[k], g, want);
				check(fabs(g - want) < 0.5, "response %.2f dB, design %.2f dB", g, want);
			}
		}
		/* the integer coefficients' response against the design's, over the range of the settings
		 * (worst: 0.1 dB at 20 Hz with Q 10, where Q28 runs out of resolution; 0.01 dB above 60 Hz) */
		static const int ehz[] = { 20, 60, 150, 1000, 5000, 15000, 20000 }, edb[] = { -120, -60, -25, -10, 10, 60, 120 }, eq10[] = { 1, 3, 10, 40, 100 };
		double worst = 0;
		int bad = 0;
		for (unsigned i = 0; i < 7; i++)
			for (unsigned j = 0; j < 7; j++)
				for (unsigned l = 0; l < 6; l++) {
					struct luxsound_bq q;
					double b[3], a[3];
					int shelf = l == 5;

					if (shelf && ehz[i] < 1000)
						continue;
					design(shelf, ehz[i], edb[j] / 10.0, shelf ? 0 : eq10[l] / 10.0, b, a);
					if (luxsound_bq_design(&q, shelf, ehz[i], edb[j], shelf ? 10 : eq10[l])) {
						bad++;
						continue;
					}
					double bi[3] = { q.b0 / 268435456.0, q.b1 / 268435456.0, q.b2 / 268435456.0 };
					double ai[3] = { 1, q.a1 / 268435456.0, q.a2 / 268435456.0 };
					for (double f = 20; f < 20000; f *= 1.05)
						worst = fmax(worst, fabs(resp(bi, ai, f) - resp(b, a, f)));
				}
		check(worst < 0.15 && !bad, "integer designs over the range: response within %.4f dB of the design (%.0f did not fit)", worst, bad);
	}

	/* 8. full-scale squares (50 Hz, 1 kHz, Nyquist) and full-scale noise through the strongest
	 * settings (bass 200, EQ +12 dB at Q 10 and Q 0.3 and at 60 Hz, the other bands, shelf +12 dB,
	 * gain +12 dB): no overflow
	 * (UBSan), nothing past the knee's 31800 */
	for (int k = 0; k < 8; k++) {
		int peak = 0;
		uint32_t r = 7;

		luxsound_defaults(&c);
		c.bass = 200;
		c.eq_db[0] = 120;
		c.eq_q[0] = k & 1 ? 3 : 100;
		c.eq_hz[0] = k & 1 ? 2000 : 150;
		c.eq_db[3] = 120;
		c.eq_hz[3] = 60;
		c.treble_hz = 1000;
		c.treble_db = 120;
		c.boost = 12;
		c.start_q8 = 12 * 256;
		c.limit = k < 4;
		luxsound_init(&s, &c);
		for (int i = 0; i < n; i++) {
			int per = (k & 3) < 3 ? (int[]){ 960, 48, 2 }[k & 3] : 0;

			r = r * 1664525u + 1013904223u;
			buf[2 * i] = buf[2 * i + 1] = per ? ((i % per) < per / 2 ? 32767 : -32768) : (r >> 31 ? 32767 : -32768);
		}
		luxsound_process(&s, buf, n);
		for (int i = 0; i < n * 2; i++)
			peak = abs(buf[i]) > peak ? abs(buf[i]) : peak;
		check(peak <= 31800, "strongest settings: peak %.0f%.0s", peak, 0);
		printf("     (%s, EQ at %d Hz Q %.1f, limiter %d: peak %d)\n", (const char *[]){ "50 Hz square", "1 kHz square", "Nyquist square", "noise" }[k & 3],
		       c.eq_hz[0], c.eq_q[0] / 10.0, c.limit, peak);
	}

	/* 9. the leveller measures the input: the added bass, EQ and shelf do not move its level or
	 * its gain (a loud track: the gain cuts, so the peaks' room does not enter) */
	{
		const int tn = RATE * 12;
		int16_t *t0 = malloc((size_t)tn * 4), *t1 = malloc((size_t)tn * 4);
		uint32_t r = 3;
		int lq[2], gq[2];

		noise(t0, tn, 0.004, 0.2, -8, &r);	/* 30 Hz..2 kHz-ish: much bass */
		memcpy(t1, t0, (size_t)tn * 4);
		for (int k = 0; k < 2; k++) {
			c = cfg(k ? 200 : 0, 110, 1);
			if (k) {
				luxsound_defaults(&c);
				c.bass = 200;
				c.eq_db[0] = 120;
				c.treble_db = 120;
			}
			luxsound_init(&s, &c);
			luxsound_process(&s, k ? t1 : t0, tn);
			lq[k] = s.level_q8;
			gq[k] = s.gain_q8;
		}
		printf("     bass-heavy track: level %.2f / %.2f dB, gain %+.2f / %+.2f dB (plain / bass 200 + EQ +12 + shelf +12)\n",
		       lq[0] / 256.0, lq[1] / 256.0, gq[0] / 256.0, gq[1] / 256.0);
		check(lq[0] == lq[1] && gq[0] == gq[1] && gq[0] < 0, "level %.2f dB and gain the same with and without the bass stage (gain %.2f)",
		      lq[0] / 256.0, gq[0] / 256.0);
		free(t0);
		free(t1);
	}

	/* 10. the peak limiter: a 150 Hz sine at -4 dBFS with the 150 Hz band (+6 dB there) rides
	 * at -1 dBFS without the knee's distortion; a quiet tone after it is back at full level */
	{
		double h3[2], pk[2];

		for (int k = 0; k < 2; k++) {
			int p = 0;

			luxsound_defaults(&c);
			c.bass = 0;
			c.bass_hz = 0;
			c.level = 0;
			c.treble_db = 0;
			c.eq_db[1] = c.eq_db[2] = 0;
			c.limit = !k;
			luxsound_init(&s, &c);
			sine(buf, n, 150, 32767 * pow(10, -4 / 20.0));
			luxsound_process(&s, buf, n);
			for (int i = RATE; i < n; i++)
				p = abs(buf[2 * i]) > p ? abs(buf[2 * i]) : p;
			pk[k] = p;
			h3[k] = db(tone(buf, RATE, n, 450) / tone(buf, RATE, n, 150));
		}
		printf("     150 Hz at -4 dBFS + EQ: limiter peak %.0f, 3rd harmonic %.1f dB; knee only: peak %.0f, %.1f dB\n",
		       pk[0], h3[0], pk[1], h3[1]);
		check(pk[0] <= 29204 && h3[0] < -30 && h3[0] < h3[1] - 6, "limiter: peak %.0f, 3rd harmonic %.1f dB", pk[0], h3[0]);
		/* loud 150 Hz for 1 s, then 1 kHz at 3000: within 0.1 dB of +0 dB after 0.6 s */
		luxsound_defaults(&c);
		c.bass = 0;
		c.bass_hz = 0;
		c.level = 0;
		c.treble_db = 0;
		c.eq_db[1] = c.eq_db[2] = 0;
		luxsound_init(&s, &c);
		sine(buf, RATE, 150, 30000);
		sine(buf + 2 * RATE, RATE, 1000, 3000);
		luxsound_process(&s, buf, n);
		double be[3], ae[3], back = db(tone(buf, RATE + RATE * 6 / 10, n, 1000) / 3000), want;

		design(0, 150, 6, 1.0, be, ae);
		want = resp(be, ae, 1000);
		check(fabs(back - want) < 0.1, "after the limiter let go: 1 kHz at %.2f dB (EQ there %.2f)", back, want);
	}

	/* 11. the defaults (EQ and shelf on): an impulse dies away and leaves exact silence (the
	 * error feedback leaves no offset or limit cycle at 150 Hz), silence stays silent */
	{
		int tail = 0;

		luxsound_defaults(&c);
		c.level = 0;
		luxsound_init(&s, &c);
		memset(buf, 0, sizeof(buf));
		buf[0] = buf[1] = 16000;
		for (int i = 100; i < 4900; i++)	/* and some music-like noise first */
			buf[2 * i] = buf[2 * i + 1] = (int16_t)((i * 7919 % 20000) - 10000);
		luxsound_process(&s, buf, n);
		for (int i = RATE / 2; i < n; i++)
			tail |= buf[2 * i] | buf[2 * i + 1];
		check(tail == 0, "defaults: %.0f left 0.4 s after the sound (want 0)%.0s", (double)tail, 0);
	}

	/* 12. night mode (dsp=2): speech-like sound (noise 300 Hz..3 kHz in 4 Hz syllables) at -21 and
	 * -31 dBFS and a -3 dBFS burst; the quiet speech comes within ~3 dB of the normal one, the
	 * burst at least 5 dB down relative to the speech; full-scale squares stay under -3 dBFS
	 * (UBSan: no overflow) and silence after sound is silent */
	{
		const int seg = RATE * 4, tn = seg * 3;
		int16_t *t = malloc((size_t)tn * 4);
		static const int lv[3] = { -21, -31, -3 };
		double out[2][3];
		uint32_t r = 11;

		for (int k = 0; k < 3; k++) {
			noise(t + 2 * k * seg, seg, 0.04, 0.33, 0, &r);
			for (int i = 0; i < seg; i++) {
				double e = 0.15 + 0.85 * pow(fabs(sin(M_PI * 4 * i / (double)RATE)), 2);

				t[2 * (k * seg + i)] = t[2 * (k * seg + i) + 1] = (int16_t)lrint(t[2 * (k * seg + i)] * e);
			}
			double g = pow(10, lv[k] / 20.0) * 32768 / rms(t + 2 * k * seg, 0, seg);
			for (int i = 0; i < seg; i++)
				t[2 * (k * seg + i)] = t[2 * (k * seg + i) + 1] = (int16_t)lrint(t[2 * (k * seg + i)] * g);
		}
		for (int night = 0; night < 2; night++) {
			int16_t *u = malloc((size_t)tn * 4);

			memcpy(u, t, (size_t)tn * 4);
			luxsound_defaults(&c);
			c.level = 0;
			c.night = night;
			luxsound_init(&s, &c);
			luxsound_process(&s, u, tn);
			for (int k = 0; k < 3; k++)	/* the last 2.5 s of each part */
				out[night][k] = db(rms(u + 2 * k * seg, RATE * 3 / 2, seg) / 32768);
			free(u);
		}
		printf("     night off: speech %.1f / %.1f dBFS, burst %.1f; night: %.1f / %.1f, burst %.1f dBFS\n",
		       out[0][0], out[0][1], out[0][2], out[1][0], out[1][1], out[1][2]);
		check(out[1][0] - out[1][1] < 4.0, "night: quiet speech %.1f dB under the normal (10 before; ratio 3: 3.3)%.0s", out[1][0] - out[1][1], 0);
		check((out[0][2] - out[0][0]) - (out[1][2] - out[1][0]) >= 5, "night: burst %.1f dB over the speech (%.1f before)",
		      out[1][2] - out[1][0], out[0][2] - out[0][0]);
		free(t);
		for (int k = 0; k < 4; k++) {
			int peak = 0;

			luxsound_defaults(&c);
			c.night = 1;
			c.bass = 200;
			c.eq_db[0] = 120;
			c.treble_db = 120;
			c.boost = 12;
			c.start_q8 = 12 * 256;
			c.limit = k < 3;
			luxsound_init(&s, &c);
			for (int i = 0; i < n; i++)
				buf[2 * i] = buf[2 * i + 1] = k == 1 ? (i < RATE / 2 ? 30 : 0) :
					(i % (k == 2 ? 48 : 960)) < (k == 2 ? 24 : 480) ? 32767 : -32768;
			for (int i = 0; i < n; i += 1152)	/* in a player's pieces: silence is seen per call */
				luxsound_process(&s, buf + 2 * i, n - i < 1152 ? n - i : 1152);
			for (int i = 0; i < n * 2; i++)
				peak = abs(buf[i]) > peak ? abs(buf[i]) : peak;
			if (k == 1) {
				int tail = 0;

				for (int i = RATE; i < n; i++)
					tail |= buf[2 * i];
				check(tail == 0 && peak > 0, "night: a quiet tone lifted (peak %.0f), then silence stays silent (%.0f)", peak, tail);
			} else if (k < 3) {
				check(peak <= 23197, "night, strongest settings: peak %.0f (ceiling -3 dBFS = 23197)%.0s", peak, 0);
			} else {
				check(peak <= 31800, "night without the limiter: peak %.0f (the knee)%.0s", peak, 0);
			}
		}
	}

	/* 13. the amplifier's ceiling from luxvol's file: at step 30 (+12 dB) -16 dBFS, at 22, muted
	 * or without the file the normal -1 dBFS; a change while playing is followed within 0.8 s
	 * (read every 0.5 s, then ~0.2 s to settle) and smoothly (no step larger than the sine's own) */
	{
		char path[] = "/tmp/luxsound-vol-XXXXXX";
		int fd = mkstemp(path);
		static const char *const st[] = { "30 0\n", "22 0\n", "30 1\n", NULL };
		static const double want[] = { 32768 * 0.158489, 29204, 29204, 29204 };	/* -16 dBFS */

		close(fd);
		for (int k = 0; k < 4; k++) {
			FILE *f = fopen(path, "w");
			int peak = 0;

			fputs(st[k] ? st[k] : "", f);
			fclose(f);
			luxsound_defaults(&c);
			c.level = 0;
			c.bass = 0;
			c.bass_hz = 0;
			noeq(&c);
			c.treble_db = 0;
			c.volume = st[k] ? path : "/nonexistent/volume";
			luxsound_init(&s, &c);
			sine(buf, n, 1000, 32767 * 0.5);
			luxsound_process(&s, buf, n);
			for (int i = RATE; i < n; i++)
				peak = abs(buf[2 * i]) > peak ? abs(buf[2 * i]) : peak;
			check(peak <= want[k] + 1 && peak >= want[k] * (k ? 0.5 : 0.97) - 1, "volume file case %.0f: peak %.0f",
			      k, peak);
			printf("     (%s: peak %d, ceiling %.0f)\n", st[k] ? st[k] : "no file\n", peak, want[k]);
		}
		/* playing at step 22, then the volume goes to 30 */
		{
			FILE *f = fopen(path, "w");
			int peak = 0;
			double maxd = 0;

			fputs("22 0\n", f);
			fclose(f);
			luxsound_defaults(&c);
			c.level = 0;
			c.bass = 0;
			c.bass_hz = 0;
			noeq(&c);
			c.treble_db = 0;
			c.volume = path;
			luxsound_init(&s, &c);
			sine(buf, n, 1000, 32767 * 0.5);
			for (int i = 0; i < n; i += 1152) {
				if (i >= RATE && i < RATE + 1152) {
					f = fopen(path, "w");
					fputs("30 0\n", f);
					fclose(f);
				}
				luxsound_process(&s, buf + 2 * i, n - i < 1152 ? n - i : 1152);
			}
			for (int i = RATE + RATE * 8 / 10; i < n; i++)
				peak = abs(buf[2 * i]) > peak ? abs(buf[2 * i]) : peak;
			for (int i = 1; i < n; i++)
				maxd = fmax(maxd, abs(buf[2 * i] - buf[2 * i - 2]));
			check(peak <= want[0] + 1 && maxd <= 2 * M_PI * 1000 / RATE * 16384 * 1.02,
			      "volume 22 -> 30 while playing: peak %.0f 0.8 s later, largest step %.0f", peak, maxd);
		}
		unlink(path);
	}
	tone_tests();
	live_tests();
	printf("%s\n", fail ? "FAILED" : "all passed");
	return fail;
}
