/* SPDX-License-Identifier: GPL-2.0-or-later */
/* luxspd sound: SPD's sound effects and music, mixed with integers (48 kHz stereo S16) into
 * `vf-play -` over a pipe, like luxcube and luxdoom. vf-play owns the ALSA device and the
 * companion chip; loudness is the system volume (luxvol, in the system panel), so no -v.
 *
 * Effects: the build converts SPD's MP3s to mu-law WAV (8 bits, mono 22050 Hz: 1.4 MB for all);
 * they are loaded once into memory (SPD loads all of them at start), expanded through a table
 * while mixing, and played on up to 12 voices, resampled with a 16.16 step (also SPD's pitch
 * changes). 16-bit PCM WAVs work too. Music: SPD's Ogg Vorbis tracks, re-encoded by the build
 * to mono 22050 Hz, decoded while playing by Tremor (Xiph's integer-only Vorbis decoder) in
 * the mixer thread, a few KiB at a time. Only playing tracks hold a decoder.
 *
 * The mixer is silent while the system panel is open (ls_quiet; music keeps its place).
 * LUXSPD_SOUND=0: no sound (vf-play costs CPU even when idle). LUXSPD_AUDIO_OUT=<file>: the mix
 * goes to a raw S16LE 48 kHz stereo file at real-time pace (laptop tests). */
#include "luxspd.h"
#include "../luxgame.h"	/* luxgame_vf_play */
#include <ivorbisfile.h>

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/wait.h>
#include <unistd.h>

#define RATE	48000
#define NVOICE	12
#define NSOUND	128
#define NMUSIC	16
#define CHUNK	256		/* frames per write: 5.3 ms */
#define UNITY	65536		/* volumes and pitch from Java: 16.16 */

volatile int ls_quiet;

struct sound { int16_t *data; uint8_t *ulaw; uint32_t frames; int rate, channels, used; };
static int16_t ulaw_table[256];

static void ulaw_init(void)
{
	int i;

	for (i = 0; i < 256; i++) {
		int u = ~i & 0xFF, t = ((u & 0x0F) << 3) + 0x84;

		t <<= (u & 0x70) >> 4;
		ulaw_table[i] = (int16_t)((u & 0x80) ? 0x84 - t : t - 0x84);
	}
}
/* pos is 48.16: with 32 bits the position wrapped after 65536 source frames (3 s at 22050 Hz) and
 * a longer effect (descend.wav: 4.8 s, the gong when a level is entered) never ended */
struct voice { int sound; uint64_t pos; uint32_t step, frames; int vol_l, vol_r, loop, active, serial; };

/* sample * volume (16.16, up to 4.0): in 64 bits, because SPD plays some effects louder than 1.0
 * (lightning, gas, burning at 2.0) and a 32-bit product of a loud sample overflowed: those came
 * out quieter, with the sign flipped, instead of clipping */
static inline int32_t gain16(int smp, int vol)
{
	return (int32_t)((int64_t)smp * vol >> 16);
}
struct music {
	char path[256];
	int used, want_play, playing, looping, volume, finished, seek_ms;
	OggVorbis_File vf;
	int open, channels, rate;
	int16_t buf[2048];		/* decoded, interleaved */
	int buf_n, buf_pos;		/* in samples */
	uint32_t frac;			/* 16.16 position between decoded frames */
	int64_t played_frames;		/* at RATE */
};

static struct sound sounds[NSOUND];
static struct voice voices[NVOICE];
static struct music musics[NMUSIC];
static int voice_serial;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;	/* voices[], musics[]: game vs mixer thread */
static pthread_t mixer;
static int out_fd = -1, running, to_file, tried;
static pid_t player;

/*########################################################################################################################*
*--------------------------------------------------------Mixer-------------------------------------------------------------*
*#########################################################################################################################*/
static int music_fill(struct music *m)
{
	int bitstream, n;

	if (!m->open) {
		FILE *f = fopen(m->path, "rb");
		vorbis_info *vi;

		if (!f || ov_open(f, &m->vf, NULL, 0) < 0) {
			if (f)
				fclose(f);
			fprintf(stderr, LS_NAME ": cannot play %s\n", m->path);
			m->want_play = m->playing = 0;
			m->finished = 1;
			return -1;
		}
		vi = ov_info(&m->vf, -1);
		m->channels = vi->channels;
		m->rate = (int)vi->rate;
		m->open = 1;
		m->buf_n = m->buf_pos = 0;
		m->frac = 0;
		if (m->seek_ms > 0)
			ov_time_seek(&m->vf, m->seek_ms);
		m->seek_ms = 0;
	}
	n = (int)ov_read(&m->vf, (char *)m->buf, (int)sizeof(m->buf), &bitstream);
	if (n <= 0) {			/* end of the track */
		if (m->looping && ov_time_seek(&m->vf, 0) == 0)
			return 0;
		m->want_play = m->playing = 0;
		m->finished = 1;
		ov_clear(&m->vf);
		m->open = 0;
		m->played_frames = 0;
		return -1;
	}
	m->buf_n = n / 2;
	m->buf_pos = 0;
	return 0;
}

static void music_close(struct music *m)
{
	if (m->open)
		ov_clear(&m->vf);
	m->open = 0;
	m->buf_n = m->buf_pos = 0;
}

/* adds one chunk of the track to mix[] (stereo, 32-bit) */
static void music_mix(struct music *m, int32_t *mix, int frames)
{
	int f;

	for (f = 0; f < frames; f++) {
		int ch = m->channels > 1 ? 2 : 1, l, r;

		while (m->buf_pos + ch > m->buf_n || !m->open) {
			if (music_fill(m))
				return;
		}
		l = m->buf[m->buf_pos];
		r = ch == 2 ? m->buf[m->buf_pos + 1] : l;
		mix[2 * f] += l * m->volume >> 16;
		mix[2 * f + 1] += r * m->volume >> 16;
		m->frac += (uint32_t)(((uint64_t)m->rate << 16) / RATE);
		while (m->frac >= 0x10000) {
			m->frac -= 0x10000;
			m->buf_pos += ch;
			if (m->buf_pos + ch > m->buf_n && music_fill(m))
				return;
		}
	}
	m->played_frames += frames;
}

static void *mix_loop(void *arg)
{
	int16_t out[CHUNK * 2];
	int32_t mix[CHUNK * 2];
	struct timespec next;
	int i;

	(void)arg;
	clock_gettime(CLOCK_MONOTONIC, &next);
	while (running) {
		int f, v;

		memset(mix, 0, sizeof(mix));
		pthread_mutex_lock(&lock);
		if (!ls_quiet) {
			for (v = 0; v < NVOICE; v++) {
				struct voice *vo = &voices[v];
				const struct sound *s;

				if (!vo->active)
					continue;
				s = &sounds[vo->sound];
				if (!s->used || (!s->data && !s->ulaw)) {
					vo->active = 0;
					continue;
				}
				for (f = 0; f < CHUNK; f++) {
					uint32_t i0 = (uint32_t)(vo->pos >> 16);

					if (i0 >= s->frames) {
						if (vo->loop) {
							vo->pos -= (uint64_t)s->frames << 16;
							i0 = (uint32_t)(vo->pos >> 16);
						} else {
							vo->active = 0;
							break;
						}
					}
					if (s->ulaw) {
						int smp = ulaw_table[s->ulaw[i0]];

						mix[2 * f] += gain16(smp, vo->vol_l);
						mix[2 * f + 1] += gain16(smp, vo->vol_r);
					} else if (s->channels == 2) {
						mix[2 * f] += gain16(s->data[2 * i0], vo->vol_l);
						mix[2 * f + 1] += gain16(s->data[2 * i0 + 1], vo->vol_r);
					} else {
						int smp = s->data[i0];

						mix[2 * f] += gain16(smp, vo->vol_l);
						mix[2 * f + 1] += gain16(smp, vo->vol_r);
					}
					vo->pos += vo->step;
				}
			}
		}
		pthread_mutex_unlock(&lock);
		/* music: decoded here, one track at a time under the lock (the game thread only takes it
		 * for rare control calls, so it seldom waits for a decode) */
		for (i = 0; i < NMUSIC; i++) {
			struct music *m = &musics[i];

			pthread_mutex_lock(&lock);
			if (m->used && !m->want_play && m->open && !m->playing)
				music_close(m);		/* stopped */
			if (m->used && m->want_play && !ls_quiet) {
				m->playing = 1;
				music_mix(m, mix, CHUNK);
			}
			pthread_mutex_unlock(&lock);
		}
		for (f = 0; f < CHUNK * 2; f++)
			out[f] = (int16_t)(mix[f] > 32767 ? 32767 : mix[f] < -32768 ? -32768 : mix[f]);
		if (write(out_fd, out, sizeof(out)) != (ssize_t)sizeof(out))
			break;			/* vf-play went away: stay silent */
		if (to_file) {			/* a file does not block: keep real-time pace */
			next.tv_nsec += (long)((long long)CHUNK * 1000000000LL / RATE);
			if (next.tv_nsec >= 1000000000L) {
				next.tv_nsec -= 1000000000L;
				next.tv_sec++;
			}
			clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
		}
	}
	return NULL;
}

static int start_player(void)
{
	const char *file = getenv("LUXSPD_AUDIO_OUT"), *on = getenv("LUXSPD_SOUND");

	if (on && !strcmp(on, "0"))
		return -1;
	if (file && *file) {
		out_fd = open(file, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
		to_file = 1;
		return out_fd < 0 ? -1 : 0;
	}
	if (ls_standin)
		return -1;
	out_fd = luxgame_vf_play(NULL, &player);
	return out_fd < 0 ? -1 : 0;
}

static int audio_start(void)
{
	if (running)
		return 1;
	if (tried)			/* failed once: do not fork again for every sound */
		return 0;
	tried = 1;
	if (start_player())
		return 0;
	signal(SIGPIPE, SIG_IGN);
	running = 1;
	if (pthread_create(&mixer, NULL, mix_loop, NULL)) {
		running = 0;
		close(out_fd);
		return 0;
	}
	fprintf(stderr, LS_NAME ": sound through %s\n", to_file ? getenv("LUXSPD_AUDIO_OUT") : "vf-play -");
	return 1;
}

void ls_audio_shutdown(void)
{
	int i;

	if (running) {
		running = 0;
		pthread_join(mixer, NULL);
		close(out_fd);		/* vf-play sees EOF and ends */
		out_fd = -1;
		if (player > 0)
			waitpid(player, NULL, 0);
		player = 0;
	}
	for (i = 0; i < NMUSIC; i++)
		music_close(&musics[i]);
}

/*########################################################################################################################*
*----------------------------------------------------Sound effects-------------------------------------------------------*
*#########################################################################################################################*/
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* a 16-bit PCM WAV, whole */
int32_t ls_snd_load(void *path)
{
	FILE *f = fopen((const char *)path, "rb");
	uint8_t h[12], ck[8];
	int id, channels = 0, rate = 0, bits = 0, tag = 0;
	struct sound *s;

	if (!f) {
		fprintf(stderr, LS_NAME ": no sound %s\n", (const char *)path);
		return -1;
	}
	for (id = 0; id < NSOUND && sounds[id].used; id++)
		;
	if (id == NSOUND || fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) {
		fclose(f);
		return -1;
	}
	s = &sounds[id];
	while (fread(ck, 1, 8, f) == 8) {
		uint32_t len = le32(ck + 4);

		if (!memcmp(ck, "fmt ", 4)) {
			uint8_t fmt[16];

			if (len < 16 || fread(fmt, 1, 16, f) != 16)
				break;
			tag = le16(fmt);
			channels = le16(fmt + 2);
			rate = (int)le32(fmt + 4);
			bits = le16(fmt + 14);
			fseek(f, (long)(len - 16 + (len & 1)), SEEK_CUR);
		} else if (!memcmp(ck, "data", 4)) {
			int ulaw = tag == 7 && bits == 8 && channels == 1;
			void *buf;

			if ((!ulaw && (tag != 1 || bits != 16)) || channels < 1 || channels > 2 || rate <= 0)
				break;
			if (!ulaw_table[0])
				ulaw_init();
			buf = malloc(len);
			if (!buf || fread(buf, 1, len, f) != len) {
				free(buf);
				break;
			}
			if (ulaw)
				s->ulaw = buf;
			else
				s->data = buf;
			s->frames = len / (uint32_t)((ulaw ? 1 : 2) * channels);
			s->channels = channels;
			s->rate = rate;
			pthread_mutex_lock(&lock);
			s->used = 1;
			pthread_mutex_unlock(&lock);
			fclose(f);
			return id;
		} else {
			fseek(f, (long)(len + (len & 1)), SEEK_CUR);
		}
	}
	fclose(f);
	fprintf(stderr, LS_NAME ": %s is not a 16-bit PCM or mu-law WAV\n", (const char *)path);
	return -1;
}

void ls_snd_free(int32_t id)
{
	int v;

	if (id < 0 || id >= NSOUND || !sounds[id].used)
		return;
	pthread_mutex_lock(&lock);
	for (v = 0; v < NVOICE; v++)
		if (voices[v].sound == id)
			voices[v].active = 0;
	sounds[id].used = 0;
	free(sounds[id].data);
	free(sounds[id].ulaw);
	sounds[id].data = NULL;
	sounds[id].ulaw = NULL;
	pthread_mutex_unlock(&lock);
}

static void set_gain(struct voice *vo, int volume, int pan)
{
	int v = volume > 4 * UNITY ? 4 * UNITY : volume < 0 ? 0 : volume;

	pan = pan < -256 ? -256 : pan > 256 ? 256 : pan;
	vo->vol_l = pan > 0 ? (int)((int64_t)v * (256 - pan) >> 8) : v;
	vo->vol_r = pan < 0 ? (int)((int64_t)v * (256 + pan) >> 8) : v;
}

int32_t ls_snd_play(int32_t id, int32_t volume, int32_t pitch, int32_t pan, int32_t loop)
{
	struct voice *vo = NULL;
	int v, oldest = 0, handle;

	if (id < 0 || id >= NSOUND || !sounds[id].used || ls_quiet || !audio_start())
		return -1;
	pthread_mutex_lock(&lock);
	for (v = 0; v < NVOICE; v++) {
		if (!voices[v].active) {
			vo = &voices[v];
			break;
		}
		if (voices[v].serial - voices[oldest].serial < 0)
			oldest = v;
	}
	if (!vo)
		vo = &voices[oldest];		/* all busy: the oldest makes room */
	vo->sound = id;
	vo->pos = 0;
	vo->step = (uint32_t)((uint64_t)sounds[id].rate * (uint64_t)(pitch > 0 ? pitch : UNITY) / RATE);
	vo->loop = loop;
	set_gain(vo, volume, pan);
	vo->serial = ++voice_serial;
	vo->active = 1;
	handle = (int)(vo - voices) | (vo->serial & 0xFFFF) << 8;
	pthread_mutex_unlock(&lock);
	return handle;
}

static struct voice *voice_of(int handle)
{
	int v = handle & 0xFF;

	if (handle < 0 || v >= NVOICE || (voices[v].serial & 0xFFFF) != (handle >> 8 & 0xFFFF))
		return NULL;
	return &voices[v];
}

void ls_snd_stop(int32_t id, int32_t handle)
{
	int v;

	pthread_mutex_lock(&lock);
	if (handle >= 0) {
		struct voice *vo = voice_of(handle);

		if (vo)
			vo->active = 0;
	} else {
		for (v = 0; v < NVOICE; v++)
			if (voices[v].sound == id)
				voices[v].active = 0;
	}
	pthread_mutex_unlock(&lock);
}

void ls_snd_set(int32_t handle, int32_t what, int32_t value)
{
	struct voice *vo;

	pthread_mutex_lock(&lock);
	vo = voice_of(handle);
	if (vo) {
		if (what == 0)
			set_gain(vo, value, 0);
		else if (what == 1 && value > 0)
			vo->step = (uint32_t)((uint64_t)sounds[vo->sound].rate * (uint64_t)value / RATE);
		else if (what == 3)
			vo->loop = value;
	}
	pthread_mutex_unlock(&lock);
}

/*########################################################################################################################*
*--------------------------------------------------------Music-----------------------------------------------------------*
*#########################################################################################################################*/
int32_t ls_mus_open(void *path)
{
	int id;

	if (access((const char *)path, R_OK)) {
		fprintf(stderr, LS_NAME ": no music %s\n", (const char *)path);
		return -1;
	}
	pthread_mutex_lock(&lock);
	for (id = 0; id < NMUSIC && musics[id].used; id++)
		;
	if (id < NMUSIC) {
		struct music *m = &musics[id];

		memset(m, 0, sizeof(*m));
		snprintf(m->path, sizeof(m->path), "%s", (const char *)path);
		m->volume = UNITY;
		m->used = 1;
	} else {
		id = -1;
	}
	pthread_mutex_unlock(&lock);
	return id;
}

void ls_mus_close(int32_t id)
{
	if (id < 0 || id >= NMUSIC)
		return;
	pthread_mutex_lock(&lock);
	music_close(&musics[id]);
	musics[id].used = 0;
	pthread_mutex_unlock(&lock);
}

void ls_mus_ctl(int32_t id, int32_t op, int32_t arg)
{
	struct music *m;

	if (id < 0 || id >= NMUSIC || !musics[id].used)
		return;
	if (op == 0 && !audio_start())
		return;
	pthread_mutex_lock(&lock);
	m = &musics[id];
	switch (op) {
	case 0: m->want_play = 1; m->finished = 0; break;
	case 1: m->want_play = 0; m->playing = 0; break;		/* pause: the decoder keeps its place */
	case 2: m->want_play = 0; m->playing = 0; music_close(m); m->played_frames = 0; break;
	case 3: m->volume = arg; break;
	case 4: m->looping = arg; break;
	case 5:
		if (m->open)
			ov_time_seek(&m->vf, arg);
		else
			m->seek_ms = arg;
		m->buf_n = m->buf_pos = 0;
		m->played_frames = (int64_t)arg * RATE / 1000;
		break;
	}
	pthread_mutex_unlock(&lock);
}

int32_t ls_mus_get(int32_t id, int32_t what)
{
	struct music *m;
	int r = 0;

	if (id < 0 || id >= NMUSIC || !musics[id].used)
		return 0;
	pthread_mutex_lock(&lock);
	m = &musics[id];
	if (what == 0)
		r = m->want_play;
	else if (what == 1)
		r = (int)(m->played_frames * 1000 / RATE);
	else if (what == 2) {
		r = m->finished;
		m->finished = 0;
	}
	pthread_mutex_unlock(&lock);
	return r;
}
