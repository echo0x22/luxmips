/* SPDX-License-Identifier: GPL-2.0-only */
/* vf-play: play a WAV (or raw 48 kHz S16 stereo) file through snd-vf320.
 *
 * snd-vf320 only accepts 48 kHz S16_LE stereo, RW interleaved, 256-frame
 * periods in a 1024-frame ring and transfers in 8-frame units; this tool
 * converts mono/any-rate PCM16 to that and drives the AC6955F companion on
 * ttyS1 (C7 mute, C8 source=FIBER) the way the vendor firmware does.
 *
 *   vf-play [-v 0..100] [-n] [-k] FILE|-
 *     -v  ALSA "PCM Playback Volume" (default: leave as is)
 *     -n  do not talk to the companion (assume it is already routed/unmuted)
 *     -k  keep the companion unmuted afterwards (no trailing C7=1)
 *
 * A pipe (or FIFO) is played as a live stream: partial reads, and a 60 ms cushion before the
 * ring starts and whenever an underrun stops it. VF_PLAY_XRUNS=1 lists when underruns happened.
 * A live stream also waits up to 2 s for a PCM that another player still holds; a file is
 * dropped at once.
 *
 * Everything played goes through the projector's sound stage for its small speaker
 * (luxmips/src/luxsound.h: virtual bass, EQ, treble shelf, peak limiter, soft knee) after the
 * resampler, at 48 kHz, with the settings of /etc/luxaud.conf read when the stream starts and
 * VF_PLAY_* variables over them (VF_PLAY_DSP=0: none; luxaud sets it, it ran luxsound itself).
 * dsp=0 there turns it off; dsp=2 is night mode. No loudness levelling (games, films and
 * casting keep their own dynamics) unless VF_PLAY_LEVEL=1 or night mode.
 */
#define _GNU_SOURCE
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sound/asound.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t stop_requested;
static void on_signal(int sig) { (void)sig; stop_requested = 1; }

static void msleep(unsigned ms)
{
	struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
	while (nanosleep(&t, &t) && errno == EINTR && !stop_requested)
		;
}

#include "../include/vf_playback.h"
#include "../../../../luxmips/src/luxsound.h"

#define UNIT_FRAMES 8		/* snd-vf320 transfers whole 8-frame units */
/* A live stream starts, and restarts after an underrun, only with 60 ms in hand: 21 ms fill
 * the ring and the rest waits here. Restarting with a few milliseconds each time turns one
 * shortage into a burst of underruns, heard as a buzz. */
#define CUSHION_FRAMES 2880
#define IN_FRAMES 2048		/* input frames read at a time */
#define OUT_FRAMES (IN_FRAMES * 6 + 16)	/* 8 kHz is resampled 6x; 16 frames spare for rounding */

/* Write whole 8-frame units; recover from XRUN by PREPARE. Returns the frames written, or -1.
 * With hold set, an underrun ends the call after PREPARE: the caller collects a cushion before
 * it starts the ring again, instead of restarting it with the few milliseconds in hand. */
static int pcm_write(int fd, const int16_t *buf, unsigned frames, unsigned *xruns, int hold)
{
	unsigned done = 0;

	while (frames && !stop_requested) {
		struct snd_xferi x = { .buf = (void *)buf, .frames = frames };
		int rc = ioctl(fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x);

		if (rc < 0 && errno == EPIPE) {
			(*xruns)++;
			if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE))
				return -1;
			if (hold)
				break;
			continue;
		}
		if (rc < 0 && errno != EAGAIN && errno != EINTR)
			return -1;
		if (rc == 0 && x.result > 0) {
			buf += x.result * 2;
			frames -= (unsigned)x.result;
			done += (unsigned)x.result;
			continue;
		}
		{
			struct pollfd p = { fd, POLLOUT, 0 };

			(void)poll(&p, 1, 50);
		}
	}
	return (int)done;
}

/* ---- input ----------------------------------------------------------- */

struct source {
	int fd;
	unsigned rate, channels;
	uint64_t remaining;	/* bytes of PCM left; UINT64_MAX = until EOF */
	int stream;		/* a pipe fed in real time: take what is there, never wait for a full buffer */
	uint8_t *mem;		/* whole clip preloaded (short files), else NULL */
	size_t mem_size, mem_pos;
	uint8_t spill[12];	/* headerless input: audio read while probing for RIFF */
	unsigned spilled;	/* bytes in spill[] not yet played */
};

static int read_full(int fd, void *p, size_t n)
{
	size_t done = 0;

	while (done < n) {
		ssize_t r = read(fd, (char *)p + done, n - done);

		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			break;
		done += (size_t)r;
	}
	return (int)done;
}

/* The ALSA ring is 21 ms deep: a cold-cache read from USB in the middle of
 * playback underruns it. Short clips are therefore read completely first. */
static void source_preload(struct source *s)
{
	if (s->remaining == UINT64_MAX || s->remaining > (16u << 20))
		return;
	s->mem = malloc((size_t)s->remaining);
	if (!s->mem)
		return;
	s->mem_size = (size_t)read_full(s->fd, s->mem, (size_t)s->remaining);
	s->mem_pos = 0;
}

/* A live producer (an emulator, a game) writes a few milliseconds at a time. Waiting for a full
 * 2048-frame buffer (46 ms at 44.1 kHz) while the ALSA ring holds 21 ms starves the ring once per
 * buffer whenever the pipe has no backlog, which is heard as a low buzz. */
static int read_some(int fd, void *p, size_t n)
{
	for (;;) {
		ssize_t r = read(fd, p, n);

		if (r < 0 && errno == EINTR && !stop_requested)
			continue;
		return r < 0 ? 0 : (int)r;
	}
}

/* Up to n bytes of PCM, never past the end of a sized WAV data chunk. */
static int source_read(struct source *s, void *p, size_t n)
{
	int got;

	if (s->remaining != UINT64_MAX && n > s->remaining)
		n = (size_t)s->remaining;
	if (!n)
		return 0;
	if (!s->mem) {
		got = s->stream ? read_some(s->fd, p, n) : read_full(s->fd, p, n);
	} else {
		if (n > s->mem_size - s->mem_pos)
			n = s->mem_size - s->mem_pos;
		memcpy(p, s->mem + s->mem_pos, n);
		s->mem_pos += n;
		got = (int)n;
	}
	if (got > 0 && s->remaining != UINT64_MAX)
		s->remaining -= (uint64_t)got;
	return got;
}

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static unsigned le16(const uint8_t *p) { return p[0] | p[1] << 8; }

/* RIFF/WAVE PCM16 or headerless 48 kHz stereo (its first 12 bytes, already consumed, are kept
 * in spill). Returns 0, or -1. */
static int source_open(struct source *s, const char *path)
{
	uint8_t h[12], c[8], fmt[16];

	s->fd = strcmp(path, "-") ? open(path, O_RDONLY | O_CLOEXEC) : 0;
	if (s->fd < 0)
		return -1;
	s->rate = 48000;
	s->channels = 2;
	s->remaining = UINT64_MAX;
	s->mem = NULL;
	s->mem_size = s->mem_pos = 0;
	s->spilled = 0;
	{
		struct stat st;

		s->stream = !fstat(s->fd, &st) && S_ISFIFO(st.st_mode);
	}
	if (read_full(s->fd, h, 12) != 12)
		return -1;
	if (memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) {
		memcpy(s->spill, h, 12);
		s->spilled = 12;
		return 0;
	}
	for (;;) {
		uint32_t size;

		if (read_full(s->fd, c, 8) != 8)
			return -1;
		size = le32(c + 4);
		if (!memcmp(c, "fmt ", 4)) {
			if (size < 16 || read_full(s->fd, fmt, 16) != 16)
				return -1;
			if ((le16(fmt) != 1 && le16(fmt) != 0xfffe) || le16(fmt + 14) != 16) {
				fprintf(stderr, "vf-play: only 16-bit PCM WAV is supported\n");
				return -1;
			}
			s->channels = le16(fmt + 2);
			s->rate = le32(fmt + 4);
			size -= 16;
		} else if (!memcmp(c, "data", 4)) {
			s->remaining = size ? size : UINT64_MAX;
			break;
		}
		size += size & 1;
		while (size) {	/* skip: stdin may not seek */
			uint8_t junk[256];
			int n = read_full(s->fd, junk, size < sizeof(junk) ? size : sizeof(junk));

			if (n <= 0)
				return -1;
			size -= (uint32_t)n;
		}
	}
	if (s->channels < 1 || s->channels > 2 || s->rate < 8000 || s->rate > 192000) {
		fprintf(stderr, "vf-play: unsupported %u Hz / %u ch\n", s->rate, s->channels);
		return -1;
	}
	return 0;
}

/* ---- resampling and output --------------------------------------------- */

struct resampler {
	int16_t prev[2];	/* the last input frame */
	uint32_t phase, step;	/* 16.16 position between prev and the next frame; rate / 48000 */
};

/* Linear interpolation of mono or stereo input to 48 kHz stereo at out. Returns the frames
 * written there: at most frames * 48000 / rate + 1. */
static unsigned resample(struct resampler *r, const int16_t *in, unsigned frames, unsigned channels,
			 int16_t *out)
{
	int16_t prev[2] = { r->prev[0], r->prev[1] };
	uint32_t phase = r->phase, step = r->step;
	unsigned i, n = 0;

	for (i = 0; i < frames; i++) {
		int16_t cur[2];

		cur[0] = in[i * channels];
		cur[1] = channels == 2 ? in[i * 2 + 1] : cur[0];
		while (phase < 0x10000) {	/* linear interpolation prev -> cur */
			out[n * 2] = (int16_t)(prev[0] + (((int32_t)cur[0] - prev[0]) * (int32_t)(phase >> 2) >> 14));
			out[n * 2 + 1] = (int16_t)(prev[1] + (((int32_t)cur[1] - prev[1]) * (int32_t)(phase >> 2) >> 14));
			n++;
			phase += step;
		}
		phase -= 0x10000;
		prev[0] = cur[0];
		prev[1] = cur[1];
	}
	r->prev[0] = prev[0];
	r->prev[1] = prev[1];
	r->phase = phase;
	return n;
}

struct stats {
	uint64_t total;		/* frames the ring accepted */
	unsigned xruns;
	float xrun_at[48];	/* seconds of sound played when each of the first underruns happened */
	unsigned xrun_seen;
};

/* Hand the whole units of the pending frames in out[] to the ring and keep the rest. After a
 * held write (see pcm_write) need asks for a cushion before the ring starts again. Returns -1
 * when the PCM fails. */
static int flush(int pcm, int16_t *out, unsigned *pending, unsigned *need, int stream, struct stats *st)
{
	unsigned whole = *pending & ~(UNIT_FRAMES - 1u);
	unsigned before = st->xruns;
	/* Hold back after an underrun only when less than a cushion is in hand. */
	int hold = stream && whole < CUSHION_FRAMES;
	int wrote = pcm_write(pcm, out, whole, &st->xruns, hold);

	if (wrote < 0)
		return -1;
	*need = UNIT_FRAMES;
	if (st->xruns != before) {
		if (st->xrun_seen < sizeof(st->xrun_at) / sizeof(st->xrun_at[0]))
			st->xrun_at[st->xrun_seen++] = (float)((double)st->total / 48000.0);
		/* Only a held write left the ring stopped. With a cushion in hand pcm_write has
		 * restarted the ring with it already; holding the next frames back as well would starve
		 * the running ring again (a 16 kHz stream in 20 ms chunks underran every 60 ms). */
		if (hold)
			*need = CUSHION_FRAMES;
	}
	st->total += (unsigned)wrote;
	memmove(out, out + (unsigned)wrote * 2, (*pending - (unsigned)wrote) * 2 * sizeof(int16_t));
	*pending -= (unsigned)wrote;
	return 0;
}

/* Read, resample and write until the input ends or a stop is requested, then play the tail and
 * let the ring empty. Returns 0, or -1 when a write failed. */
static int play(struct source *src, int pcm, struct stats *st)
{
	static int16_t in[IN_FRAMES * 2], out[OUT_FRAMES * 2];
	struct resampler rs = { { 0, 0 }, 0, (uint32_t)(((uint64_t)src->rate << 16) / 48000) };
	unsigned frame_bytes = 2 * src->channels;
	unsigned pending = 0;	/* frames buffered in out[] */
	size_t carry = 0;	/* bytes of an incomplete input frame kept for the next read */
	unsigned need = src->stream ? CUSHION_FRAMES : UNIT_FRAMES;	/* frames in hand before a write */
	static struct luxsound snd;
	struct luxsound_cfg scfg;
	int dsp = luxsound_conf(&scfg, "/etc/luxaud.conf", "VF_PLAY");

	if (!getenv("VF_PLAY_LEVEL") && dsp != 2)
		scfg.level = 0;
	luxsound_init(&snd, &scfg);
	/* off at start still runs the (passing) stage, so Settings can turn it on live; not when
	 * VF_PLAY_DSP forced it off (luxaud: the music was processed already) */
	int dsp_live = dsp || !getenv("VF_PLAY_DSP");

	while (!stop_requested) {
		/* out[] may already hold a cushion: read no more input than still fits after resampling. */
		size_t room = (OUT_FRAMES - pending - 16) * (size_t)src->rate / 48000;
		size_t want = (room < IN_FRAMES ? room : IN_FRAMES) * frame_bytes, have = carry;
		unsigned frames;
		int n;

		if (src->spilled) {	/* headerless input: first 12 bytes are audio */
			memcpy(in, src->spill, src->spilled);
			have = src->spilled;
			src->spilled = 0;
		}
		n = want > have ? source_read(src, (char *)in + have, want - have) : 0;
		have += (size_t)(n > 0 ? n : 0);
		frames = (unsigned)(have / frame_bytes);
		carry = have - (size_t)frames * frame_bytes;
		if (!frames && n <= 0)
			break;
		{
			unsigned got = resample(&rs, in, frames, src->channels, out + pending * 2);

			if (dsp_live && got)
				luxsound_process(&snd, out + pending * 2, (int)got);
			pending += got;
		}
		if (carry)
			memmove(in, (char *)in + (size_t)frames * frame_bytes, carry);
		if (pending >= need && flush(pcm, out, &pending, &need, src->stream, st)) {
			perror("vf-play: write");
			return -1;
		}
	}
	if (pending && !stop_requested) {	/* pad the tail to a whole unit */
		unsigned pad = (UNIT_FRAMES - (pending & (UNIT_FRAMES - 1))) & (UNIT_FRAMES - 1);

		memset(out + pending * 2, 0, pad * 2 * sizeof(int16_t));
		if (pcm_write(pcm, out, pending + pad, &st->xruns, 0) > 0)
			st->total += pending + pad;
	}
	if (!stop_requested) {	/* let the ring empty: it holds at most 1024 frames */
		(void)ioctl(pcm, SNDRV_PCM_IOCTL_DRAIN);
		msleep(40);
	}
	return 0;
}

/* ---- the device ------------------------------------------------------- */

struct audio {
	int ctl, pcm, tty;
};

/* The only PCM, opened without blocking. A menu click holds it for about half a second (its four
 * companion commands take most of that), and music started in that time found it busy and stayed
 * silent: so a live stream asks again for up to wait_ms. A file (a click, a chime) does not wait:
 * it is dropped when something else is playing. */
#define BUSY_WAIT_MS	2000
#define BUSY_STEP_MS	20

static int pcm_open(int wait_ms)
{
	for (;;) {
		int fd = open("/dev/snd/pcmC0D0p", O_WRONLY | O_NONBLOCK | O_CLOEXEC);

		if (fd >= 0 || (errno != EBUSY && errno != EAGAIN) || wait_ms <= 0 || stop_requested)
			return fd;
		msleep(BUSY_STEP_MS);
		wait_ms -= BUSY_STEP_MS;
		errno = EBUSY;
	}
}

/* Take the PCM, route the companion to FIBER and switch playback on. Returns -1 on failure;
 * audio_release() then closes whatever was opened. */
static int audio_take(struct audio *a, int volume, int use_companion, int wait_ms)
{
	a->ctl = open("/dev/snd/controlC0", O_RDWR | O_CLOEXEC);
	a->pcm = pcm_open(wait_ms);
	if (a->ctl < 0 || a->pcm < 0 || ctl_set(a->ctl, "PCM Playback Switch", 0) || pcm_configure(a->pcm)) {
		perror("vf-play: ALSA");
		return -1;
	}
	if (volume >= 0 && ctl_set(a->ctl, "PCM Playback Volume", volume))
		perror("vf-play: volume");
	if (use_companion) {
		a->tty = companion_open();
		if (a->tty < 0)
			perror("vf-play: /dev/ttyS1 (continuing without companion)");
		companion_send(a->tty, 0xc7, 1, 1);	/* mute while switching */
		companion_send(a->tty, 0xc8, 1, 1);	/* source = FIBER (SPDIF from the SoC) */
		companion_send(a->tty, 0xc7, 0, 1);	/* unmute */
	}
	if (ctl_set(a->ctl, "PCM Playback Switch", 1)) {
		perror("vf-play: switch");
		return -1;
	}
	return 0;
}

/* Stop the PCM and switch playback off, mute the companion unless keep, close everything. A
 * player that never got the PCM leaves the switch alone: another stream may own it. */
static void audio_release(const struct audio *a, int keep)
{
	if (a->pcm >= 0) {
		(void)ioctl(a->pcm, SNDRV_PCM_IOCTL_DROP);
		if (a->ctl >= 0)
			(void)ctl_set(a->ctl, "PCM Playback Switch", 0);
	}
	if (a->tty >= 0) {
		if (!keep)
			companion_send(a->tty, 0xc7, 1, 1);
		close(a->tty);
	}
	/* Keep exclusive playback ownership until the last shared mute operation. */
	if (a->pcm >= 0)
		close(a->pcm);
	if (a->ctl >= 0)
		close(a->ctl);
}

static void report(const struct stats *st, int rc)
{
	if (st->xrun_seen && getenv("VF_PLAY_XRUNS")) {
		unsigned k;

		fprintf(stderr, "vf-play: underruns at");
		for (k = 0; k < st->xrun_seen; k++)
			fprintf(stderr, " %.1f", (double)st->xrun_at[k]);
		fprintf(stderr, " s\n");
	}
	fprintf(stderr, "vf-play: %llu frames (%.2f s), xruns=%u, result=%d\n",
		(unsigned long long)st->total, (double)st->total / 48000.0, st->xruns, rc);
}

int main(int argc, char **argv)
{
	struct source src;
	struct audio audio = { -1, -1, -1 };
	struct stats st = { 0 };
	struct sched_param rt = { .sched_priority = 20 };
	int volume = -1, use_companion = 1, keep = 0, opt, rc = 1;

	while ((opt = getopt(argc, argv, "v:nk")) != -1) {
		if (opt == 'v')
			volume = atoi(optarg);
		else if (opt == 'n')
			use_companion = 0;
		else if (opt == 'k')
			keep = 1;
		else
			goto usage;
	}
	if (optind + 1 != argc || volume > 100)
		goto usage;
	if (source_open(&src, argv[optind]) < 0) {
		perror("vf-play: input");
		return 1;
	}
	source_preload(&src);
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGHUP, on_signal);
	signal(SIGPIPE, SIG_IGN);

	if (audio_take(&audio, volume, use_companion, src.stream ? BUSY_WAIT_MS : 0))
		goto out;
	/* The ring is only 21 ms deep: do not let ordinary tasks starve us. */
	(void)mlockall(MCL_CURRENT | MCL_FUTURE);
	if (sched_setscheduler(0, SCHED_FIFO, &rt))
		perror("vf-play: SCHED_FIFO (continuing)");

	fprintf(stderr, "vf-play: %u Hz %u ch -> 48000 Hz stereo\n", src.rate, src.channels);
	if (!play(&src, audio.pcm, &st))
		rc = 0;
out:
	audio_release(&audio, keep);
	report(&st, rc);
	return rc;
usage:
	fprintf(stderr, "usage: vf-play [-v 0..100] [-n] [-k] FILE.wav|-\n");
	return 2;
}
