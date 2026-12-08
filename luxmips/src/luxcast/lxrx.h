/* SPDX-License-Identifier: GPL-2.0-only */
/* lxrx: the receiver core of LuxMIPS casting — decode, display and sound for any network source.
 *
 * Feed it compressed video (H.264 access units in Annex-B, or JPEG frames) and audio (PCM, AAC or
 * Opus packets), each with the sender's presentation timestamp; it decodes video on the SoC's
 * hardware H.264 decoder (vfh264) or libjpeg-turbo, shows it on the display engine's video plane
 * (scaled and letterboxed in hardware, vertically flipped for the upside-down panel), plays audio
 * directly through snd-vf320 (system volume) and keeps both on one clock with a small adaptive
 * jitter buffer. Used by luxcastd (LXC2 casts from the laptop and the Android app, ScreenStream
 * MJPEG pulls), luxplay-rx, luxyoutube, luxdlna and the AirPlay renderers. See README.md,
 * "Receiver core API".
 *
 * Threads: the caller feeds from one thread (H.264 is decoded synchronously in lxrx_video_frame:
 * ~4-10 ms of hardware time); lxrx runs a presenter thread (flips at the due time, one per vsync)
 * and an audio thread (decode + ALSA, SCHED_FIFO). All lxrx_* calls are from the caller's thread.
 *
 * Timestamps: pts_us in the sender's clock (any base, microseconds, monotonic per stream; audio
 * and video in the same clock). arrival_us = lxrx_now_us() when the data arrived (0 = now).
 * Playback time = pts + (smallest arrival - pts seen recently) + latency, so a frame that took the
 * fastest path is shown `latency` after it arrived; latency adapts to the measured jitter unless
 * fixed in the options. Physical memory used: 0x05400000-0x07000000 (the luxplay window, after the
 * vfrt audio and menu areas), so only one lxrx (or luxplay) may run at a time: lxrx_open() takes
 * /run/lxrx.lock. */
#ifndef LXRX_H
#define LXRX_H
#include <stddef.h>
#include <stdint.h>

enum { LXRX_H264 = 1, LXRX_MJPEG = 2 };				/* video codecs */
enum { LXRX_PCM_S16LE = 1, LXRX_AAC = 2, LXRX_OPUS = 3, LXRX_PCM_S16BE = 4 };	/* audio codecs */

enum lxrx_event_type {
	LXRX_EV_SHOWN = 1,	/* a video frame reached the screen (latched by the engine) */
	LXRX_EV_DROPPED,	/* a decoded frame was replaced by a newer one before it was shown */
	LXRX_EV_DECODE_ERROR,	/* hardware decode error: the caller should ask the sender for an IDR */
	LXRX_EV_KEY,		/* remote key pressed (Linux KEY_* code in `key`); BACK = user wants out */
};

struct lxrx_event {
	int type;
	int64_t pts_us;		/* the frame's pts */
	int64_t t_us;		/* lxrx_now_us() when it happened */
	int key;
};

struct lxrx_opts {
	int latency_ms;		/* < 0 (default -1): adaptive; >= 0: fixed buffer after the fastest arrival */
	int sync;		/* 1 (default): video waits for the audio cushion so both play in sync;
				 * 0: each stream as early as it can (lowest video latency, audio may lag) */
	int audio_offset_ms;	/* added to the audio path (positive = play audio later), default 0 */
	int local_keys;		/* emit file player keys directly; Cast owns its on-screen controls */
	int no_screen;		/* decode and time only, no VT / plane (tests, benchmarks) */
	void (*event)(void *arg, const struct lxrx_event *e);	/* from lxrx's threads: keep it short */
	void *event_arg;
	const char *label;	/* for the log, e.g. "laptop 192.0.2.227" */
	int hold_screen;	/* lxrx_close() keeps the VT (cleared, plane off): the caller goes on with
				 * it (luxyoutube: seek, next video) and gives it back with lxs_release() */
};

struct lxrx_stats {
	uint32_t v_in, v_shown, v_dropped, v_errors;	/* video frames received / shown / replaced / bad */
	uint32_t a_in, a_late, a_underruns;		/* audio packets in, packets dropped late, ALSA xruns */
	int fps_x10;					/* shown frames per second (last ~2 s) x10 */
	int latency_ms;					/* current buffer after the fastest arrival */
	int jitter_ms;					/* recent arrival jitter (peak) */
	int decode_us;					/* last hardware decode time */
	int audio_queue_ms;				/* audio waiting in the ALSA ring + queue */
	int audio_scpu;					/* 1: decoded on the second CPU (vfrt) */
	int audio_dec_us, audio_dec_us_max;		/* its round trip per packet, average / max */
	int width, height;
	int64_t last_shown_pts, last_shown_t;
	int v_lag_ms, v_lag_max_ms;			/* how long after its time a frame reached the screen: recent average, worst */
	uint64_t alsa_frames_written;	/* actual PCM device writes, including silence */
	uint64_t alsa_non_silent_writes; /* accepted hardware writes containing nonzero PCM */
};

struct lxrx;

int64_t lxrx_now_us(void);			/* CLOCK_MONOTONIC in microseconds */
void lxrx_opts_default(struct lxrx_opts *o);
/* Maps the hardware and takes the lock; nothing on screen yet. NULL + message in lxrx_error. */
struct lxrx *lxrx_open(const struct lxrx_opts *o);
extern char lxrx_error[160];

/* Select the file clock before the first video_start. Submit packets paced by their DTS and
 * pass presentation timestamps in CLOCK_MONOTONIC microseconds. Uses latency_ms or 120 ms
 * when adaptive latency was requested. Live senders use the default network clock. */
void lxrx_file_clock(struct lxrx *r, int enabled);

/* A file played faster or slower (percent, 50..200; default 100): the caller scales its
 * timestamps, the receiver keeps the sound's pitch (luxtempo.h). Before lxrx_audio_start. */
void lxrx_audio_tempo(struct lxrx *r, int percent);

/* Video: (re)start a stream. w/h are a hint (0 = from the stream). Takes the screen at the first
 * call (VT switch: LuxMenu or the console let go, the plane goes on with a black picture). */
int lxrx_video_start(struct lxrx *r, int codec, int w, int h);
/* One access unit (Annex-B, SPS/PPS in front of IDRs) or one JPEG. Returns 0, 1 = no picture
 * (parameter sets only), < 0 = error (LXRX_EV_DECODE_ERROR is sent too; feeding may continue). */
int lxrx_video_frame(struct lxrx *r, const uint8_t *data, size_t len, int64_t pts_us, int64_t arrival_us);

/* Poll after the last H.264 access unit. Flush the reference reorder buffer on its decoder
 * thread. Returns 1 after the final presented frame, 0 while draining, -1 on failure. */
int lxrx_video_drain(struct lxrx *r);
int lxrx_video_room(struct lxrx *r);	/* free slots in the queue of compressed frames */
int lxrx_video_backlog_ms(struct lxrx *r);	/* how far the decoder is behind its queue */
void lxrx_video_resync(struct lxrx *r);		/* drop the queue; a key frame comes next */

/* Audio: codec + format. cfg = AudioSpecificConfig (AAC) or OpusHead/nothing (Opus); AAC without
 * cfg expects ADTS. Output is always 48 kHz stereo (PCM of another rate is resampled linearly). */
int lxrx_audio_start(struct lxrx *r, int codec, int rate, int channels, const uint8_t *cfg, size_t cfg_len);
int lxrx_audio_frame(struct lxrx *r, const uint8_t *data, size_t len, int64_t pts_us, int64_t arrival_us);
void lxrx_audio_stop(struct lxrx *r);

void lxrx_stats(struct lxrx *r, struct lxrx_stats *s);
/* Overlay text in the top-left corner of the graphics layer (H.264 only; NULL hides it). */
void lxrx_hud(struct lxrx *r, const char *text);
/* Ends everything: audio off, plane off, screen back to its previous owner, lock released. */
void lxrx_close(struct lxrx *r);
#endif
