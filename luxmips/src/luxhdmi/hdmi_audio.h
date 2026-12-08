/* SPDX-License-Identifier: GPL-2.0-only */
/* HDMI input audio (hdmi_audio.c): a worker thread copies the receiver's SPIN capture to the
 * board's playback device while luxhdmi watch shows the picture. hdmi_audio_source() starts or
 * stops it as the source's PCM comes and goes; hdmi_audio_stop() ends it before exit. */
#ifndef LUX_HDMI_AUDIO_H
#define LUX_HDMI_AUDIO_H
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

struct hdmi_audio {
	pthread_t thread;
	atomic_uint generation, seen_ms;
	atomic_int stop;
	uint32_t retry_ms;
	int started;
	int receiver_fd; /* immutable while the audio worker owns a capture */
};

void hdmi_audio_source(struct hdmi_audio *, int available);
void hdmi_audio_stop(struct hdmi_audio *);
#endif
