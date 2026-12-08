/* SPDX-License-Identifier: GPL-2.0-only */
/* luxaud: multi-format audio player + real-time 24-band integer FFT analyzer for LuxMIPS.
 *
 * Usage: luxaud <audio_file> [state_file]
 * Stdin commands (one per line): pause | resume | seek <ms> | quit
 * Output: 48 kHz S16_LE stereo piped to /usr/local/bin/vf-play - (or silent if LUXAUD_NULL=1).
 * Shared state: mmap'd struct luxaud_state at state_file (default /run/luxaud.state).
 *
 * Audio quality & real-time architecture:
 *   - 16-tap Kaiser sinc resampling + triangular dithering (alias-free 44.1 -> 48 kHz)
 *   - Pure-integer soft-knee headroom limiter (prevents harsh clipping on loud masters)
 *   - Decoupled 65536-frame (~1.36 s) PCM ring + writer thread (immune to USB/MTP jitter)
 *   - Time-aligned 46.8 Hz 256-pt integer FFT + kick/snare onset detection on writer side
 *   - Sound for the small speaker (../luxsound.h): virtual bass and loudness levelling
 *
 * Chain: decoder -> swresample (48 kHz S16) -> luxsound (high-pass + virtual bass, EQ, treble
 * shelf, levelling, peak limiter, then the soft knee, which has to come after anything that adds
 * level; with dsp=0 only pcm_soft_limit) -> luxtempo when the speed is not 100 % (its cross-fades mix two signals
 * already under the knee, so they stay under it; luxsound before it sees media time and its
 * filters run on continuous sound) -> ring -> vf-play (started with VF_PLAY_DSP=0: the sound is
 * already done here, vf-play must not run its own luxsound stage on it a second time).
 *
 * luxsound settings: /etc/luxaud.conf, "key=value" lines, '#' comments, read at each track and
 * again within 0.5 s when the file changes (dsp, bass, the EQ, the shelf and the tone: luxsound.h);
 * the environment overrides them (LUXAUD_DSP, LUXAUD_BASS, LUXAUD_BASS_HZ, LUXAUD_LEVEL, ...):
 *   dsp=1           0 = none of it, only the soft limiter; 2 = night (dialogue presence, a
 *                   compressor that lifts quiet passages and holds loud ones down, -3 dBFS)
 *   bass=150        virtual bass: harmonics of the removed low bass, percent (0..200, 0 = none)
 *   bass_hz=110     the music is high-passed below this, Hz (0 = keep the low bass)
 *   eq1_hz=150 eq1_db=6 eq1_q=1.0     peaking EQ bands 1..4 (dB -12..12 with one decimal,
 *   eq2_hz=300 eq2_db=-2.5 eq2_q=1.4  0 dB or 0 Hz = band off; Q 0.1..10): the speaker
 *   eq3_hz=6500 eq3_db=4 eq3_q=1.0    correction; eq4 is free
 *   treble_hz=5000 treble_db=3        high shelf (dB -12..12, 0 = none)
 *   limit=1         peak limiter at -1 dBFS before the soft knee (0 = the knee only); lower at
 *                   high system volume (/var/lib/luxmips/volume), where the amplifier clips
 *   level=1         loudness levelling between tracks (0 = off)
 *   level_target=-6 dB, LUFS-like, measured on the high-passed input before the harmonics and
 *                   the EQ (a loud master reads about -4..-6)
 *   level_boost=6   most it lifts a quiet track, dB (never lifts peaks over -1 dBFS)
 *   level_cut=9     most it lowers a loud track, dB
 *   tone_bass=0 tone_treble=0 tone_voice=0   Settings > Sound's levels (-10..10) and Voice mode,
 *                   written by the menu with dsp on (the driver's shelves are flat then)
 * A track starts from the gain the last one ended with (/run/luxaud.level), never above 0 dB. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/dict.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>

#include "luxaud_proto.h"
#include "../luxmtp/mtp_stream.h"

struct mtp_avio_ctx {
	struct mtp_stream ms;
	uint64_t pos;
};

static int mtp_avio_read(void *opaque, uint8_t *buf, int buf_size)
{
	struct mtp_avio_ctx *c = (struct mtp_avio_ctx *)opaque;
	if (c->pos >= c->ms.file_size) return AVERROR_EOF;
	ssize_t n = mtp_stream_pread(&c->ms, buf, (size_t)buf_size, c->pos);
	if (n < 0) return AVERROR(EIO);
	if (n == 0) return AVERROR_EOF;
	c->pos += (uint64_t)n;
	return (int)n;
}

static int64_t mtp_avio_seek(void *opaque, int64_t offset, int whence)
{
	struct mtp_avio_ctx *c = (struct mtp_avio_ctx *)opaque;
	if (whence == AVSEEK_SIZE) return (int64_t)c->ms.file_size;
	int64_t np = 0;
	if (whence == SEEK_SET) np = offset;
	else if (whence == SEEK_CUR) np = (int64_t)c->pos + offset;
	else if (whence == SEEK_END) np = (int64_t)c->ms.file_size + offset;
	else return -1;
	if (np < 0) np = 0;
	if ((uint64_t)np > c->ms.file_size) np = (int64_t)c->ms.file_size;
	c->pos = (uint64_t)np;
	return np;
}

#define OUT_RATE    48000
#include "../luxtempo.h"
#include "../luxsound.h"
static int g_speed = 100;	/* percent; "speed N" on the control pipe (50..200) */
static int g_speed_req = -1;
#define FFT_N       256
#define FFT_BITS    8
#define RING_FRAMES 65536u /* ~1.36 s stereo S16 cushion (256 KiB) */
#define RING_MASK   (RING_FRAMES - 1u)
#define WRITE_CHUNK 1024u  /* 21.3 ms per write -> 46.8 Hz time-aligned FFT! */

static volatile sig_atomic_t g_stop;
static void on_sig(int s) { (void)s; g_stop = 1; }

/* Pure-integer Q15 256-point radix-2 FFT tables (ultra-fast on 74Kc MIPS, ~0.03 ms/update). */
static int16_t fft_cos[FFT_N / 2];
static int16_t fft_sin[FFT_N / 2];
static int16_t fft_hann[FFT_N];
static uint16_t fft_bitrev[FFT_N];

/* 24 logarithmic frequency bands mapped onto 128 FFT bins (187.5 Hz / bin at 48 kHz). */
static const uint16_t band_edges[LUXAUD_BANDS + 1] = {
	1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 12, 14,
	16, 19, 22, 26, 31, 37, 44, 53, 64, 77, 93, 110, 127
};

/* Gentle perceptual tilt (Q8: 256 = 1.0x) so sub-bass is controlled and highs stay lively. */
static const uint16_t band_gain[LUXAUD_BANDS] = {
	170, 185, 200, 215, 225, 235, 245, 255,
	265, 275, 285, 295, 310, 325, 340, 360,
	380, 405, 430, 460, 490, 520, 550, 580
};

static void fft_init_tables(void)
{
	const double pi = 3.14159265358979323846;
	for (int i = 0; i < FFT_N / 2; i++) {
		double a = -2.0 * pi * i / FFT_N;
		fft_cos[i] = (int16_t)lrint(cos(a) * 32767.0);
		fft_sin[i] = (int16_t)lrint(sin(a) * 32767.0);
	}
	for (int i = 0; i < FFT_N; i++) {
		double w = 0.5 * (1.0 - cos(2.0 * pi * i / (FFT_N - 1)));
		fft_hann[i] = (int16_t)lrint(w * 32767.0);
		uint16_t r = 0, x = (uint16_t)i;
		for (int b = 0; b < FFT_BITS; b++) { r = (uint16_t)((r << 1) | (x & 1)); x >>= 1; }
		fft_bitrev[i] = r;
	}
}

static uint32_t isqrt64(uint64_t v)
{
	uint64_t r = 0, bit = 1ULL << 62;
	while (bit > v) bit >>= 2;
	while (bit) {
		if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
		else r >>= 1;
		bit >>= 2;
	}
	return (uint32_t)r;
}

/* Fast integer log2 * 16 (fixed-point 4.4) for smooth dB scaling. */
static int ilog2_q4(uint32_t v)
{
	if (v <= 1) return 0;
	int b = 31 - __builtin_clz(v);
	uint32_t frac = (b >= 4) ? ((v >> (b - 4)) & 0xF) : ((v << (4 - b)) & 0xF);
	return (b << 4) + (int)frac;
}

/* Pure-integer soft-knee mastering limiter: keeps dynamics clean below -2 dBFS (26000)
 * and smoothly compresses peaks toward 31800 so hot masters never clip harshly on the DAC. */
static void pcm_soft_limit(int16_t *pcm, int frames)
{
	int n = frames * 2;
	for (int i = 0; i < n; i++) {
		int32_t v = pcm[i];
		if (v > 26000) {
			int32_t d = v - 26000;
			v = 26000 + (d * 5800) / (d + 5800);
			pcm[i] = (int16_t)v;
		} else if (v < -26000) {
			int32_t d = -v - 26000;
			v = -(26000 + (d * 5800) / (d + 5800));
			pcm[i] = (int16_t)v;
		}
	}
}

/* ------------------------------------------------------------------ luxsound settings */
#define SOUND_CONF  "/etc/luxaud.conf"
#define SOUND_LEVEL "/run/luxaud.level"
static struct luxsound g_sound;
static int g_dsp = 1;

static void sound_setup(void)
{
	struct luxsound_cfg c;
	int v;
	FILE *f;

	g_dsp = luxsound_conf(&c, SOUND_CONF, "LUXAUD");
	if ((f = fopen(SOUND_LEVEL, "re"))) {
		if (fscanf(f, "%d", &v) == 1)
			c.start_q8 = v < 0 ? v : 0;
		fclose(f);
	}
	luxsound_init(&g_sound, &c);
}

/* the gain this track ended with, for the next one (after 5 s of music measured) */
static void sound_save(void)
{
	FILE *f;

	if (!g_dsp || !g_sound.cfg.level || g_sound.nblk < 50) return;
	if ((f = fopen(SOUND_LEVEL, "we"))) {
		fprintf(f, "%d\n", g_sound.gain_q8);
		fclose(f);
	}
}

/* with dsp=0 luxsound passes the sound (and still sees the file change) */
static void sound_apply(int16_t *pcm, int frames)
{
	luxsound_process(&g_sound, pcm, frames);
	g_dsp = g_sound.dsp;
	if (!g_dsp) pcm_soft_limit(pcm, frames);
}

static int16_t ring_mono[FFT_N];
static int ring_pos;
/* The player's 64 columns need finer bass than 187.5 Hz bins: a second, 1024-point FFT
 * (46.9 Hz per bin at 48 kHz) over the same samples, about 0.15 ms per update on the 74Kc. */
#define FINE_N    1024
#define FINE_BITS 10
static int16_t fine_cos[FINE_N / 2], fine_sin[FINE_N / 2], fine_hann[FINE_N];
static uint16_t fine_rev[FINE_N];
static int16_t fine_ring[FINE_N];
static int fine_pos;
static uint8_t fine_smooth[LUXAUD_FINE];
static const uint16_t fine_edges[LUXAUD_FINE + 1] = {
	1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 
	17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 
	33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 46, 50, 55, 60, 66, 72, 
	79, 87, 95, 104, 114, 125, 137, 150, 164, 180, 197, 216, 237, 259, 284, 311, 
	341
};

static void fine_init_tables(void)
{
	const double pi = 3.14159265358979323846;
	for (int i = 0; i < FINE_N / 2; i++) {
		double a = -2.0 * pi * i / FINE_N;
		fine_cos[i] = (int16_t)lrint(cos(a) * 32767.0);
		fine_sin[i] = (int16_t)lrint(sin(a) * 32767.0);
	}
	for (int i = 0; i < FINE_N; i++) {
		double w = 0.5 * (1.0 - cos(2.0 * pi * i / (FINE_N - 1)));
		fine_hann[i] = (int16_t)lrint(w * 32767.0);
		uint16_t r = 0, x = (uint16_t)i;
		for (int b = 0; b < FINE_BITS; b++) { r = (uint16_t)((r << 1) | (x & 1)); x >>= 1; }
		fine_rev[i] = r;
	}
}

static uint8_t smooth_bands[LUXAUD_BANDS];
static int32_t sub_ema = 40 << 8;
static int32_t hi_ema  = 40 << 8;
static int32_t kick_env;
static int32_t snare_env;

static void fine_analyze(const int16_t *pcm, int frames, struct luxaud_state *st)
{
	static int32_t re[FINE_N], im[FINE_N];

	for (int i = 0; i < frames; i++) {
		fine_ring[fine_pos] = (int16_t)(((int32_t)pcm[i * 2] + pcm[i * 2 + 1]) >> 1);
		fine_pos = (fine_pos + 1) & (FINE_N - 1);
	}
	for (int i = 0; i < FINE_N; i++) {
		int rev = fine_rev[i];
		re[rev] = ((int32_t)fine_ring[(fine_pos + i) & (FINE_N - 1)] * fine_hann[i]) >> 15;
		im[rev] = 0;
	}
	for (int len = 2; len <= FINE_N; len <<= 1) {
		int half = len >> 1, step = FINE_N / len;
		for (int i = 0; i < FINE_N; i += len) {
			int tw = 0;
			for (int j = 0; j < half; j++, tw += step) {
				int32_t wr = fine_cos[tw], wi = fine_sin[tw];
				int32_t ur = re[i + j], ui = im[i + j];
				int32_t vr = (int32_t)(((int64_t)re[i + j + half] * wr - (int64_t)im[i + j + half] * wi) >> 15);
				int32_t vi = (int32_t)(((int64_t)re[i + j + half] * wi + (int64_t)im[i + j + half] * wr) >> 15);
				re[i + j] = (ur + vr) >> 1;
				im[i + j] = (ui + vi) >> 1;
				re[i + j + half] = (ur - vr) >> 1;
				im[i + j + half] = (ui - vi) >> 1;
			}
		}
	}
	for (int b = 0; b < LUXAUD_FINE; b++) {
		uint64_t sum = 0;
		int cnt = 0;
		for (int k = fine_edges[b]; k < fine_edges[b + 1]; k++, cnt++)
			sum += isqrt64((uint64_t)((int64_t)re[k] * re[k] + (int64_t)im[k] * im[k]));
		/* the same tilt and logarithmic scale as the 24 bands: the bass held back, the treble lifted */
		uint32_t scaled = (uint32_t)(sum / (uint64_t)(cnt ? cnt : 1)) * (uint32_t)(170 + 410 * b / (LUXAUD_FINE - 1)) >> 8;
		int v = (ilog2_q4(scaled + 1) - 28) * 21 / 10;
		if (v < 0) v = 0;
		if (v > 255) v = 255;
		int cur = fine_smooth[b];
		fine_smooth[b] = (uint8_t)(v > cur ? (cur * 2 + v * 6) >> 3 : (cur * 5 + v * 3) >> 3);
		st->fine[b] = fine_smooth[b];
	}
	st->fine_n = LUXAUD_FINE;
}

static void spectrum_analyze(const int16_t *pcm, int frames, struct luxaud_state *st)
{
	fine_analyze(pcm, frames, st);

	int32_t pl = 0, pr = 0;
	for (int i = 0; i < frames; i++) {
		int32_t l = pcm[i * 2], r = pcm[i * 2 + 1];
		int32_t al = l < 0 ? -l : l, ar = r < 0 ? -r : r;
		if (al > pl) pl = al;
		if (ar > pr) pr = ar;
		ring_mono[ring_pos] = (int16_t)((l + r) >> 1);
		ring_pos = (ring_pos + 1) & (FFT_N - 1);
	}

	int32_t re[FFT_N], im[FFT_N];
	for (int i = 0; i < FFT_N; i++) {
		int idx = (ring_pos + i) & (FFT_N - 1);
		int rev = fft_bitrev[i];
		re[rev] = ((int32_t)ring_mono[idx] * fft_hann[i]) >> 15;
		im[rev] = 0;
	}

	for (int len = 2; len <= FFT_N; len <<= 1) {
		int half = len >> 1;
		int step = FFT_N / len;
		for (int i = 0; i < FFT_N; i += len) {
			int tw = 0;
			for (int j = 0; j < half; j++, tw += step) {
				int32_t wr = fft_cos[tw], wi = fft_sin[tw];
				int32_t ur = re[i + j], ui = im[i + j];
				int32_t vr = (int32_t)(((int64_t)re[i + j + half] * wr - (int64_t)im[i + j + half] * wi) >> 15);
				int32_t vi = (int32_t)(((int64_t)re[i + j + half] * wi + (int64_t)im[i + j + half] * wr) >> 15);
				re[i + j] = (ur + vr) >> 1;
				im[i + j] = (ui + vi) >> 1;
				re[i + j + half] = (ur - vr) >> 1;
				im[i + j + half] = (ui - vi) >> 1;
			}
		}
	}

	int sub_sum = 0, hi_sum = 0;
	for (int b = 0; b < LUXAUD_BANDS; b++) {
		uint64_t sum = 0;
		int cnt = 0;
		for (int k = band_edges[b]; k < band_edges[b + 1]; k++) {
			uint64_t m2 = (uint64_t)((int64_t)re[k] * re[k] + (int64_t)im[k] * im[k]);
			sum += isqrt64(m2);
			cnt++;
		}
		uint32_t avg = cnt > 0 ? (uint32_t)(sum / (uint64_t)cnt) : 0;
		uint32_t scaled = (avg * band_gain[b]) >> 8;
		int lg = ilog2_q4(scaled + 1);
		int v = (lg - 28) * 21 / 10;
		if (v < 0) v = 0;
		if (v > 255) v = 255;
		if (b < 3) sub_sum += v;
		if (b >= 15 && b <= 19) hi_sum += v;
		int cur = smooth_bands[b];
		int nxt = v > cur ? ((cur * 2 + v * 6) >> 3) : ((cur * 5 + v * 3) >> 3);
		smooth_bands[b] = (uint8_t)nxt;
		st->bands[b] = (uint8_t)nxt;
	}

	/* Kick & snare transient onset detectors (drives Good Boy ripples, beams & star glints) */
	int sub_now = sub_sum / 3;
	int hi_now = hi_sum / 5;
	int sub_avg = sub_ema >> 8;
	int hi_avg = hi_ema >> 8;
	sub_ema = sub_ema - (sub_ema >> 4) + (sub_now << 4);
	hi_ema  = hi_ema  - (hi_ema  >> 4) + (hi_now  << 4);

	kick_env = (kick_env * 12) >> 4;
	if (sub_now > sub_avg + 18) {
		int p = (sub_now - sub_avg) * 4;
		if (p > 255) p = 255;
		if (p > kick_env) kick_env = p;
	}
	snare_env = (snare_env * 10) >> 4;
	if (hi_now > hi_avg + 16) {
		int p = (hi_now - hi_avg) * 4;
		if (p > 255) p = 255;
		if (p > snare_env) snare_env = p;
	}

	int vl = (pl * 255) / 32767;
	int vr = (pr * 255) / 32767;
	st->peak_l = (uint8_t)(vl > 255 ? 255 : vl);
	st->peak_r = (uint8_t)(vr > 255 ? 255 : vr);
	st->kick   = (uint8_t)(kick_env > 255 ? 255 : kick_env);
	st->snare  = (uint8_t)(snare_env > 255 ? 255 : snare_env);
	st->seq++;
}

/* ------------------------------------------------------------------ Decoupled Ring + vf-play Sink */
struct sink {
	int fd;
	pid_t pid;
	int null_mode;

	int16_t *ring; /* RING_FRAMES * 2 int16_t */
	uint32_t rpos, wpos, count;
	int paused;
	int eof;
	int quit;
	int err;
	uint64_t base_pos_ms;
	uint64_t played_frames;
	int speed;		/* percent of media time per played frame, set at each flush */
	struct luxaud_state *st;

	pthread_mutex_t mu;
	pthread_cond_t not_empty;
	pthread_cond_t not_full;
	pthread_t th;
	int th_on;
};

static int sink_spawn_pipe(struct sink *s)
{
	if (s->null_mode) return 0;
	if (s->fd >= 0) return 0;
	if (access("/usr/local/bin/vf-play", X_OK) != 0) {
		s->null_mode = 1;
		return 0;
	}
	int p[2];
	if (pipe2(p, O_CLOEXEC) < 0) return -1;
	pid_t pid = fork();
	if (pid < 0) { close(p[0]); close(p[1]); return -1; }
	if (pid == 0) {
		dup2(p[0], 0);
		int dn = open("/dev/null", O_RDWR);
		if (dn >= 0) { dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
		close(p[0]); close(p[1]);
		execl("/usr/local/bin/vf-play", "vf-play", "-", (char *)NULL);
		_exit(127);
	}
	close(p[0]);
	s->fd = p[1];
	s->pid = pid;
	return 0;
}

static void sink_kill_pipe(struct sink *s)
{
	if (s->fd >= 0) { close(s->fd); s->fd = -1; }
	if (s->pid > 0) {
		kill(s->pid, SIGTERM);
		int st;
		while (waitpid(s->pid, &st, 0) < 0 && errno == EINTR) {}
		s->pid = 0;
	}
}

static int sink_write_raw(struct sink *s, const int16_t *pcm, unsigned frames)
{
	if (s->null_mode) {
		struct timespec ts = { 0, (long)frames * 1000000000L / OUT_RATE };
		nanosleep(&ts, NULL);
		return 0;
	}
	if (s->fd < 0 && sink_spawn_pipe(s) < 0) return -1;
	const uint8_t *p = (const uint8_t *)pcm;
	size_t rem = (size_t)frames * 4;
	while (rem > 0 && !g_stop) {
		struct pollfd pf = { s->fd, POLLOUT, 0 };
		int pr = poll(&pf, 1, 50);
		if (pr < 0 && errno == EINTR) continue;
		if (pr <= 0) {
			pthread_mutex_lock(&s->mu);
			int abort_now = s->paused || s->quit;
			pthread_mutex_unlock(&s->mu);
			if (abort_now) return 0;
			continue;
		}
		ssize_t n = write(s->fd, p, rem);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) return -1;
		p += n;
		rem -= (size_t)n;
	}
	return g_stop ? -1 : 0;
}

static void *sink_writer_main(void *arg)
{
	struct sink *s = (struct sink *)arg;
	int16_t chunk[WRITE_CHUNK * 2];

	for (;;) {
		pthread_mutex_lock(&s->mu);
		while (!s->quit && (s->paused || (s->count == 0 && !s->eof))) {
			if (s->paused) {
				/* Release ALSA cleanly while paused & decay spectrum smoothly */
				pthread_mutex_unlock(&s->mu);
				sink_kill_pipe(s);
				struct timespec ts = { 0, 25000000L };
				nanosleep(&ts, NULL);
				pthread_mutex_lock(&s->mu);
				if (s->paused && s->st) {
					int any = 0;
					for (int b = 0; b < LUXAUD_BANDS; b++) {
						if (smooth_bands[b] > 0) {
							smooth_bands[b] = (uint8_t)((smooth_bands[b] * 5) >> 3);
							s->st->bands[b] = smooth_bands[b];
							any = 1;
						}
					}
					s->st->peak_l = (uint8_t)((s->st->peak_l * 5) >> 3);
					s->st->peak_r = (uint8_t)((s->st->peak_r * 5) >> 3);
					s->st->kick   = (uint8_t)((s->st->kick   * 5) >> 3);
					s->st->snare  = (uint8_t)((s->st->snare  * 5) >> 3);
					if (any) s->st->seq++;
				}
				continue;
			}
			pthread_cond_wait(&s->not_empty, &s->mu);
		}
		if (s->quit || (s->count == 0 && s->eof)) {
			pthread_mutex_unlock(&s->mu);
			break;
		}
		uint32_t take = s->count < WRITE_CHUNK ? s->count : WRITE_CHUNK;
		uint32_t first = RING_FRAMES - s->rpos;
		if (first > take) first = take;
		memcpy(chunk, s->ring + s->rpos * 2, first * 4);
		if (take > first)
			memcpy(chunk + first * 2, s->ring, (take - first) * 4);
		s->rpos = (s->rpos + take) & RING_MASK;
		s->count -= take;
		uint64_t bpos = s->base_pos_ms;
		s->played_frames += take;
		uint64_t pfrm = s->played_frames;
		pthread_cond_signal(&s->not_full);
		pthread_mutex_unlock(&s->mu);

		if (sink_write_raw(s, chunk, take) < 0) {
			pthread_mutex_lock(&s->mu);
			s->err = 1;
			pthread_cond_broadcast(&s->not_full);
			pthread_mutex_unlock(&s->mu);
			break;
		}
		if (s->st) {
			s->st->pos_ms = (uint32_t)(bpos + (pfrm * 10ULL * (uint64_t)s->speed) / OUT_RATE);
			spectrum_analyze(chunk, (int)take, s->st);
		}
	}
	sink_kill_pipe(s);
	return NULL;
}

static int sink_open(struct sink *s, int null_mode, struct luxaud_state *st)
{
	memset(s, 0, sizeof(*s));
	s->speed = 100;
	s->fd = -1;
	s->null_mode = null_mode;
	s->st = st;
	s->ring = malloc((size_t)RING_FRAMES * 4);
	if (!s->ring) return -1;
	if (!null_mode && sink_spawn_pipe(s) < 0) {
		free(s->ring); s->ring = NULL; return -1;
	}
	pthread_mutex_init(&s->mu, NULL);
	pthread_cond_init(&s->not_empty, NULL);
	pthread_cond_init(&s->not_full, NULL);
	if (pthread_create(&s->th, NULL, sink_writer_main, s) != 0) {
		sink_kill_pipe(s);
		pthread_cond_destroy(&s->not_full);
		pthread_cond_destroy(&s->not_empty);
		pthread_mutex_destroy(&s->mu);
		free(s->ring); s->ring = NULL;
		return -1;
	}
	s->th_on = 1;
	return 0;
}

static void sink_flush(struct sink *s, uint64_t new_base_ms)
{
	pthread_mutex_lock(&s->mu);
	s->rpos = s->wpos = s->count = 0;
	s->base_pos_ms = new_base_ms;
	s->played_frames = 0;
	s->speed = g_speed;
	pthread_cond_broadcast(&s->not_full);
	pthread_mutex_unlock(&s->mu);
}

static void sink_set_paused(struct sink *s, int paused)
{
	pthread_mutex_lock(&s->mu);
	s->paused = paused;
	pthread_cond_broadcast(&s->not_empty);
	pthread_cond_broadcast(&s->not_full);
	pthread_mutex_unlock(&s->mu);
}

static int sink_push(struct sink *s, const int16_t *pcm, int frames)
{
	int off = 0;
	while (off < frames && !g_stop) {
		pthread_mutex_lock(&s->mu);
		while (!s->quit && !s->err && !g_stop && (s->paused || s->count >= RING_FRAMES - 1024)) {
			struct timespec ts;
			clock_gettime(CLOCK_REALTIME, &ts);
			ts.tv_nsec += 30000000L;
			if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
			pthread_cond_timedwait(&s->not_full, &s->mu, &ts);
			if (s->paused) { pthread_mutex_unlock(&s->mu); return 1; } /* let main loop poll commands */
		}
		if (s->quit || s->err || g_stop) {
			pthread_mutex_unlock(&s->mu);
			return -1;
		}
		uint32_t space = RING_FRAMES - s->count;
		uint32_t put = (uint32_t)(frames - off);
		if (put > space) put = space;
		uint32_t first = RING_FRAMES - s->wpos;
		if (first > put) first = put;
		memcpy(s->ring + s->wpos * 2, pcm + off * 2, first * 4);
		if (put > first)
			memcpy(s->ring, pcm + (off + (int)first) * 2, (put - first) * 4);
		s->wpos = (s->wpos + put) & RING_MASK;
		s->count += put;
		off += (int)put;
		pthread_cond_signal(&s->not_empty);
		pthread_mutex_unlock(&s->mu);
	}
	return g_stop ? -1 : 0;
}

static void sink_finish_and_close(struct sink *s, int drain)
{
	if (s->th_on) {
		pthread_mutex_lock(&s->mu);
		if (drain && !g_stop) s->eof = 1;
		else s->quit = 1;
		pthread_cond_broadcast(&s->not_empty);
		pthread_cond_broadcast(&s->not_full);
		pthread_mutex_unlock(&s->mu);
		pthread_join(s->th, NULL);
		s->th_on = 0;
		pthread_cond_destroy(&s->not_full);
		pthread_cond_destroy(&s->not_empty);
		pthread_mutex_destroy(&s->mu);
	}
	sink_kill_pipe(s);
	free(s->ring);
	s->ring = NULL;
}

static int g_ctl_pipe;

/* decoded PCM to the sink, through the tempo stage when the speed is not 100 % */
static struct luxtempo g_tempo;
static int sink_out(struct sink *s, const int16_t *pcm, int frames)
{
	static int16_t step[LUXTEMPO_OUT * 2];
	int n, r = 0;

	if (g_speed == 100)
		return sink_push(s, pcm, frames);
	g_tempo.speed = g_speed;
	if (luxtempo_feed(&g_tempo, pcm, frames) < 0)
		return -1;
	while ((n = luxtempo_take(&g_tempo, step)) > 0)
		if ((r = sink_push(s, step, n)) < 0)
			return r;
	return r;
}

/* Check non-blocking stdin commands: pause | resume | seek <ms> | speed <percent> | quit */
static int poll_cmd(int *paused, int64_t *seek_ms)
{
	if (!g_ctl_pipe) return 0;
	struct pollfd pf = { 0, POLLIN, 0 };
	if (poll(&pf, 1, 0) <= 0) return 0;
	if (pf.revents & (POLLHUP | POLLERR)) { g_stop = 1; return 1; }
	char buf[128];
	ssize_t n = read(0, buf, sizeof(buf) - 1);
	if (n <= 0) { g_stop = 1; return 1; }
	buf[n] = 0;
	char *save = NULL;
	for (char *ln = strtok_r(buf, "\r\n", &save); ln; ln = strtok_r(NULL, "\r\n", &save)) {
		if (!strcmp(ln, "pause")) *paused = 1;
		else if (!strcmp(ln, "resume")) *paused = 0;
		else if (!strcmp(ln, "quit") || !strcmp(ln, "stop")) { g_stop = 1; return 1; }
		else if (!strncmp(ln, "seek ", 5)) *seek_ms = strtoll(ln + 5, NULL, 10);
		else if (!strncmp(ln, "speed ", 6)) g_speed_req = atoi(ln + 6);
		else if (!strncmp(ln, "dsp ", 4)) {	/* the menu's sound switch (0 off, 1 on, 2 night), heard at once */
			int d = atoi(ln + 4);

			luxsound_dsp(&g_sound, d);	/* in a 10 ms dip, with the file's tone */
		}
	}
	return 0;
}

static void copy_tag(AVDictionary *d, const char *key, char *out, size_t cap)
{
	if (!d || out[0]) return;
	AVDictionaryEntry *e = av_dict_get(d, key, NULL, 0);
	if (e && e->value && e->value[0])
		snprintf(out, cap, "%s", e->value);
}

int main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: luxaud <audio_file> [state_file]\n");
		return 2;
	}
	const char *path = argv[1];
	const char *stpath = argc >= 3 ? argv[2] : LUXAUD_STATE_PATH;
	int null_mode = getenv("LUXAUD_NULL") && !strcmp(getenv("LUXAUD_NULL"), "1");

	signal(SIGINT, on_sig);
	signal(SIGTERM, on_sig);
	signal(SIGPIPE, SIG_IGN);
	setenv("VF_PLAY_DSP", "0", 1);	/* for the vf-play we start: luxsound ran here */
	{
		struct stat ist;
		if (fstat(0, &ist) == 0 && S_ISFIFO(ist.st_mode)) {
			g_ctl_pipe = 1;
			fcntl(0, F_SETFL, fcntl(0, F_GETFL) | O_NONBLOCK);
		}
	}
	av_log_set_level(AV_LOG_QUIET);
	fft_init_tables();
	fine_init_tables();

	int sfd = open(stpath, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (sfd < 0) return 1;
	if (ftruncate(sfd, sizeof(struct luxaud_state)) < 0) { close(sfd); return 1; }
	struct luxaud_state *st = mmap(NULL, sizeof(*st), PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
	close(sfd);
	if (st == MAP_FAILED) return 1;
	memset(st, 0, sizeof(*st));
	st->magic = LUXAUD_MAGIC;
	st->state = LUXAUD_INIT;

	AVFormatContext *fmt = NULL;
	AVIOContext *avio = NULL;
	struct mtp_avio_ctx mctx;
	int is_mtp = !strncmp(path, "mtp://", 6);
	memset(&mctx, 0, sizeof(mctx));
	if (is_mtp) {
		if (mtp_stream_open(&mctx.ms, path) < 0) {
			st->state = LUXAUD_ERR;
			st->seq++;
			munmap(st, sizeof(*st));
			return 1;
		}
		mtp_stream_enable_prefetch(&mctx.ms);
		uint8_t *iobuf = av_malloc(32768);
		avio = avio_alloc_context(iobuf, 32768, 0, &mctx, mtp_avio_read, NULL, mtp_avio_seek);
		fmt = avformat_alloc_context();
		if (!avio || !fmt) {
			if (avio) { av_freep(&avio->buffer); avio_context_free(&avio); }
			else av_free(iobuf);
			if (fmt) avformat_free_context(fmt);
			mtp_stream_close(&mctx.ms);
			st->state = LUXAUD_ERR; st->seq++;
			munmap(st, sizeof(*st));
			return 1;
		}
		fmt->pb = avio;
		fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
	}
	if (avformat_open_input(&fmt, is_mtp ? NULL : path, NULL, NULL) < 0 ||
	    avformat_find_stream_info(fmt, NULL) < 0) {
		st->state = LUXAUD_ERR;
		st->seq++;
		if (fmt) avformat_close_input(&fmt);
		if (avio) { av_freep(&avio->buffer); avio_context_free(&avio); }
		if (is_mtp) mtp_stream_close(&mctx.ms);
		munmap(st, sizeof(*st));
		return 1;
	}

	int aidx = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
	if (aidx < 0) {
		st->state = LUXAUD_ERR;
		st->seq++;
		avformat_close_input(&fmt);
		if (avio) { av_freep(&avio->buffer); avio_context_free(&avio); }
		if (is_mtp) mtp_stream_close(&mctx.ms);
		munmap(st, sizeof(*st));
		return 1;
	}

	AVStream *as = fmt->streams[aidx];
	const AVCodec *codec = NULL;
	if (as->codecpar->codec_id == AV_CODEC_ID_AAC)
		codec = avcodec_find_decoder_by_name("aac_fixed");
	if (!codec) codec = avcodec_find_decoder(as->codecpar->codec_id);
	if (!codec) {
		st->state = LUXAUD_ERR;
		st->seq++;
		avformat_close_input(&fmt);
		if (avio) { av_freep(&avio->buffer); avio_context_free(&avio); }
		if (is_mtp) mtp_stream_close(&mctx.ms);
		munmap(st, sizeof(*st));
		return 1;
	}

	AVCodecContext *cc = avcodec_alloc_context3(codec);
	if (!cc || avcodec_parameters_to_context(cc, as->codecpar) < 0 ||
	    avcodec_open2(cc, codec, NULL) < 0) {
		st->state = LUXAUD_ERR;
		st->seq++;
		avcodec_free_context(&cc);
		avformat_close_input(&fmt);
		if (avio) { av_freep(&avio->buffer); avio_context_free(&avio); }
		if (is_mtp) mtp_stream_close(&mctx.ms);
		munmap(st, sizeof(*st));
		return 1;
	}

	copy_tag(fmt->metadata, "title",  st->title,  sizeof(st->title));
	copy_tag(as->metadata,  "title",  st->title,  sizeof(st->title));
	copy_tag(fmt->metadata, "artist", st->artist, sizeof(st->artist));
	copy_tag(as->metadata,  "artist", st->artist, sizeof(st->artist));
	copy_tag(fmt->metadata, "album",  st->album,  sizeof(st->album));
	copy_tag(as->metadata,  "album",  st->album,  sizeof(st->album));
	{
		const char *cn = codec->name ? codec->name : "audio";
		if (!strcmp(cn, "aac_fixed")) cn = "AAC";
		else if (!strcmp(cn, "mp3")) cn = "MP3";
		else if (!strcmp(cn, "flac")) cn = "FLAC";
		else if (!strcmp(cn, "opus")) cn = "OPUS";
		else if (!strcmp(cn, "vorbis")) cn = "OGG";
		else if (!strncmp(cn, "pcm_", 4)) cn = "PCM";
		else if (!strcmp(cn, "alac")) cn = "ALAC";
		snprintf(st->codec, sizeof(st->codec), "%s", cn);
	}
	st->sample_rate = (uint32_t)(cc->sample_rate > 0 ? cc->sample_rate : 48000);
	st->channels = (uint32_t)(cc->ch_layout.nb_channels > 0 ? cc->ch_layout.nb_channels : 2);
	int64_t br = cc->bit_rate > 0 ? cc->bit_rate : fmt->bit_rate;
	st->bitrate_kbps = br > 0 ? (uint32_t)(br / 1000) : 0;
	if (fmt->duration > 0)
		st->dur_ms = (uint32_t)(fmt->duration / 1000);
	else if (as->duration > 0 && as->time_base.den > 0)
		st->dur_ms = (uint32_t)(as->duration * 1000LL * as->time_base.num / as->time_base.den);

	/* High-precision 16-tap Kaiser sinc resampling + triangular dithering -> crystal-clear 48 kHz */
	SwrContext *swr = NULL;
	AVChannelLayout out_ch = AV_CHANNEL_LAYOUT_STEREO;
	if (swr_alloc_set_opts2(&swr, &out_ch, AV_SAMPLE_FMT_S16, OUT_RATE,
	                        &cc->ch_layout, cc->sample_fmt, cc->sample_rate, 0, NULL) < 0) {
		st->state = LUXAUD_ERR; st->seq++;
		swr_free(&swr); avcodec_free_context(&cc); avformat_close_input(&fmt);
		if (avio) { av_freep(&avio->buffer); avio_context_free(&avio); }
		if (is_mtp) mtp_stream_close(&mctx.ms);
		munmap(st, sizeof(*st));
		return 1;
	}
	av_opt_set_int(swr, "filter_size", 16, 0);
	av_opt_set_int(swr, "phase_shift", 8, 0);
	av_opt_set_int(swr, "linear_interp", 0, 0);
	av_opt_set_double(swr, "cutoff", 0.96, 0);
	/* 16-bit in, 16-bit out: an integer resampler (internal s16p). The default float internals
	 * and a dither cost half of the CPU on this soft-float build (49 % for a 320 kbit/s MP3 at
	 * 44.1 kHz), and at 1.5x speed the sound starved next to LuxMenu's picture. */
	if (av_get_bytes_per_sample(cc->sample_fmt) <= 2)
		av_opt_set_sample_fmt(swr, "internal_sample_fmt", AV_SAMPLE_FMT_S16P, 0);
	else
		av_opt_set_int(swr, "dither_method", SWR_DITHER_TRIANGULAR, 0);
	if (swr_init(swr) < 0) {
		st->state = LUXAUD_ERR; st->seq++;
		swr_free(&swr); avcodec_free_context(&cc); avformat_close_input(&fmt);
		if (avio) { av_freep(&avio->buffer); avio_context_free(&avio); }
		if (is_mtp) mtp_stream_close(&mctx.ms);
		munmap(st, sizeof(*st));
		return 1;
	}

	struct sink snk;
	if (sink_open(&snk, null_mode, st) < 0) {
		st->state = LUXAUD_ERR; st->seq++;
		swr_free(&swr); avcodec_free_context(&cc); avformat_close_input(&fmt);
		if (avio) { av_freep(&avio->buffer); avio_context_free(&avio); }
		if (is_mtp) mtp_stream_close(&mctx.ms);
		munmap(st, sizeof(*st));
		return 1;
	}

	AVPacket *pkt = av_packet_alloc();
	AVFrame *frm = av_frame_alloc();
	int16_t outbuf[16384 * 2];
	int paused = 0, was_paused = 0, had_audio = 0;
	int64_t seek_ms = -1;

	st->state = LUXAUD_PLAYING;
	st->seq++;

	luxtempo_init(&g_tempo);
	sound_setup();
	while (!g_stop) {
		poll_cmd(&paused, &seek_ms);
		if (g_stop) break;

		/* a new speed: start again where the listener is, so what is queued plays at one speed */
		if (g_speed_req >= 0) {
			int sp = g_speed_req < 50 ? 50 : g_speed_req > 200 ? 200 : g_speed_req;

			g_speed_req = -1;
			if (sp != g_speed) {
				g_speed = sp;
				if (seek_ms < 0)
					seek_ms = st->pos_ms;
			}
		}
		if (seek_ms >= 0) {
			int64_t target = seek_ms * 1000LL;
			if (target < 0) target = 0;
			if (st->dur_ms > 0 && target > (int64_t)st->dur_ms * 1000LL)
				target = (int64_t)st->dur_ms * 1000LL;
			if (av_seek_frame(fmt, -1, target, AVSEEK_FLAG_BACKWARD) >= 0) {
				avcodec_flush_buffers(cc);
				luxtempo_reset(&g_tempo);
				luxsound_reset(&g_sound);
				sink_flush(&snk, (uint64_t)(target / 1000));
				st->pos_ms = (uint32_t)(target / 1000);
			}
			seek_ms = -1;
		}

		if (paused != was_paused) {
			sink_set_paused(&snk, paused);
			st->state = paused ? LUXAUD_PAUSED : LUXAUD_PLAYING;
			st->seq++;
			was_paused = paused;
		}
		if (paused) {
			struct pollfd pf = { 0, POLLIN, 0 };
			poll(&pf, 1, 30);
			continue;
		}

		int r = av_read_frame(fmt, pkt);
		if (r < 0) {
			avcodec_send_packet(cc, NULL);
			while (!g_stop && avcodec_receive_frame(cc, frm) == 0) {
				uint8_t *op = (uint8_t *)outbuf;
				int nf = swr_convert(swr, &op, 16384, (const uint8_t **)frm->extended_data, frm->nb_samples);
				if (nf > 0) {
					had_audio = 1;
					sound_apply(outbuf, nf);
					sink_out(&snk, outbuf, nf);
				}
				av_frame_unref(frm);
			}
			break;
		}
		if (pkt->stream_index != aidx) { av_packet_unref(pkt); continue; }
		if (avcodec_send_packet(cc, pkt) < 0) { av_packet_unref(pkt); continue; }
		av_packet_unref(pkt);

		while (!g_stop && avcodec_receive_frame(cc, frm) == 0) {
			uint8_t *op = (uint8_t *)outbuf;
			int nf = swr_convert(swr, &op, 16384, (const uint8_t **)frm->extended_data, frm->nb_samples);
			if (nf > 0) {
				had_audio = 1;
				sound_apply(outbuf, nf);
				int pr = sink_out(&snk, outbuf, nf);
				if (pr < 0) { g_stop = 1; av_frame_unref(frm); break; }
			}
			av_frame_unref(frm);
			poll_cmd(&paused, &seek_ms);
			if (paused || seek_ms >= 0) break;
		}
	}

	sink_finish_and_close(&snk, had_audio && !g_stop);
	sound_save();
	av_frame_free(&frm);
	av_packet_free(&pkt);
	swr_free(&swr);
	avcodec_free_context(&cc);
	avformat_close_input(&fmt);
	if (avio) { av_freep(&avio->buffer); avio_context_free(&avio); }
	if (is_mtp) mtp_stream_close(&mctx.ms);

	st->state = g_stop ? LUXAUD_PAUSED : (had_audio ? LUXAUD_EOF : LUXAUD_ERR);
	st->seq++;
	munmap(st, sizeof(*st));
	return had_audio || g_stop ? 0 : 1;
}
