/* SPDX-License-Identifier: GPL-2.0-only */
/* luxcube sound effects: ClassiCube's audio backend as a small integer mixer (8 voices, 48 kHz
 * stereo S16) feeding `vf-play -` over a pipe, like luxdoom. vf-play owns the ALSA device and
 * the companion chip's mute/source sequence; loudness is the system volume (luxvol), so no -v.
 * The pipe is shrunk to 4 KiB so sounds lag the picture by tens of milliseconds.
 *
 * ClassiCube's sounds are 16-bit mono 32 kHz WAVs (dig/step); they are resampled with a 16.16
 * step (also covers the game's pitch changes). No sound while ClassiCube's menu or the system
 * panel is open (lc_quiet): playing voices are dropped and the mixer writes silence.
 *
 * LUXCUBE_SOUND=0 turns sound off (vf-play costs CPU even when idle). LUXCUBE_AUDIO_OUT=<file>
 * writes the mix to a raw S16LE 48 kHz stereo file at real-time pace instead (laptop tests). */
#include "Core.h"
#if CC_AUD_BACKEND == LC_BACKEND
#include "Audio.h"
#include "luxcube.h"
#include "../luxgame.h"	/* luxgame_vf_play */

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/wait.h>
#include <unistd.h>

#define RATE	48000
#define NVOICE	8
#define CHUNK	256		/* frames per write: 5.3 ms */

struct voice {
	const int16_t *data;
	uint32_t frames, pos, step;	/* pos/step: 16.16 source frames */
	int channels, gain;		/* gain: 0..256 */
	int active;
};
struct AudioContext { int count, voice, volume; };

#pragma GCC diagnostic ignored "-Wunused-function"	/* _AudioBase.h: helpers for other backends */
#include "_AudioBase.h"

static struct voice voices[NVOICE];
static int voices_used;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;	/* voices[]: game thread vs mixer thread */
static pthread_t mixer;
static int out_fd = -1, running, to_file, tried;
static pid_t player;

static void *mix_loop(void *arg)
{
	int16_t buf[CHUNK * 2];
	struct timespec next;

	(void)arg;
	lc_real_clock_gettime(CLOCK_MONOTONIC, &next);	/* not the game's (pausable) clock */
	while (running) {
		int f, v;

		pthread_mutex_lock(&lock);
		if (lc_quiet)		/* LuxMIPS rule: no sound at all while paused */
			for (v = 0; v < NVOICE; v++)
				voices[v].active = 0;
		for (f = 0; f < CHUNK; f++) {
			int l = 0, r = 0;

			for (v = 0; v < NVOICE; v++) {
				struct voice *vo = &voices[v];
				uint32_t i;

				if (!vo->active)
					continue;
				i = vo->pos >> 16;
				if (vo->channels == 2) {
					l += vo->data[2 * i] * vo->gain >> 8;
					r += vo->data[2 * i + 1] * vo->gain >> 8;
				} else {
					int s = vo->data[i] * vo->gain >> 8;

					l += s;
					r += s;
				}
				vo->pos += vo->step;
				if ((vo->pos >> 16) >= vo->frames)
					vo->active = 0;
			}
			buf[2 * f] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
			buf[2 * f + 1] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
		}
		pthread_mutex_unlock(&lock);
		if (write(out_fd, buf, sizeof(buf)) != (ssize_t)sizeof(buf))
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
	const char *file = getenv("LUXCUBE_AUDIO_OUT"), *on = getenv("LUXCUBE_SOUND");

	if (on && !strcmp(on, "0"))
		return -1;
	if (file && *file) {
		out_fd = open(file, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
		to_file = 1;
		return out_fd < 0 ? -1 : 0;
	}
	out_fd = luxgame_vf_play(NULL, &player);
	return out_fd < 0 ? -1 : 0;
}

cc_bool AudioBackend_Init(void)
{
	if (running)
		return true;
	if (tried)			/* failed once: do not fork again for every sound */
		return false;
	tried = 1;
	if (start_player())
		return false;
	signal(SIGPIPE, SIG_IGN);
	running = 1;
	if (pthread_create(&mixer, NULL, mix_loop, NULL)) {
		running = 0;
		close(out_fd);
		return false;
	}
	fprintf(stderr, LC_NAME ": sound effects through %s\n", to_file ? getenv("LUXCUBE_AUDIO_OUT") : "vf-play -");
	return true;
}

void AudioBackend_Tick(void) { }

void lc_audio_shutdown(void)
{
	if (!running)
		return;
	running = 0;
	pthread_join(mixer, NULL);
	close(out_fd);			/* vf-play sees EOF and ends */
	out_fd = -1;
	if (player > 0)
		waitpid(player, NULL, 0);
	player = 0;
}

void AudioBackend_Free(void) { lc_audio_shutdown(); }

cc_result Audio_Init(struct AudioContext* ctx, int buffers)
{
	(void)buffers;
	if (!ctx->count) {
		if (voices_used >= NVOICE)
			return ERR_OUT_OF_MEMORY;
		ctx->voice = voices_used++;
	}
	ctx->count = 1;
	ctx->volume = 100;
	return 0;
}

void Audio_Close(struct AudioContext* ctx)
{
	if (ctx->count) {
		pthread_mutex_lock(&lock);
		voices[ctx->voice].active = 0;
		pthread_mutex_unlock(&lock);
	}
}

void Audio_SetVolume(struct AudioContext* ctx, int volume) { ctx->volume = volume; }

/* music is not built (CC_BUILD_NOMUSIC); the stream API only has to exist */
cc_result StreamContext_SetFormat(struct AudioContext* ctx, int channels, int sampleRate, int playbackRate)
{
	(void)ctx; (void)channels; (void)sampleRate; (void)playbackRate;
	return ERR_NOT_SUPPORTED;
}
cc_result StreamContext_Enqueue(struct AudioContext* ctx, struct AudioChunk* chunk) { (void)ctx; (void)chunk; return ERR_NOT_SUPPORTED; }
cc_result StreamContext_Play(struct AudioContext* ctx)  { (void)ctx; return ERR_NOT_SUPPORTED; }
cc_result StreamContext_Pause(struct AudioContext* ctx) { (void)ctx; return ERR_NOT_SUPPORTED; }
cc_result StreamContext_Update(struct AudioContext* ctx, int* inUse) { (void)ctx; *inUse = 0; return ERR_NOT_SUPPORTED; }

cc_bool SoundContext_FastPlay(struct AudioContext* ctx, struct AudioData* data) { (void)ctx; (void)data; return true; }

cc_result SoundContext_PlayData(struct AudioContext* ctx, struct AudioData* data)
{
	struct voice *vo = &voices[ctx->voice];
	int bytes = data->channels == 2 ? 4 : 2, rate = data->sampleRate * data->rate / 100;

	if (data->channels < 1 || data->channels > 2 || rate <= 0 || lc_quiet)
		return 0;
	pthread_mutex_lock(&lock);
	vo->data = (const int16_t *)data->chunk.data;
	vo->frames = data->chunk.size / (uint32_t)bytes;
	vo->channels = data->channels;
	vo->pos = 0;
	vo->step = (uint32_t)(((uint64_t)rate << 16) / RATE);
	vo->gain = ctx->volume * 256 / 100;
	vo->active = vo->frames > 0;
	pthread_mutex_unlock(&lock);
	return 0;
}

cc_result SoundContext_PollBusy(struct AudioContext* ctx, cc_bool* isBusy)
{
	*isBusy = voices[ctx->voice].active != 0;
	return 0;
}

cc_bool Audio_DescribeError(cc_result res, cc_string* dst) { (void)res; (void)dst; return false; }
#endif
