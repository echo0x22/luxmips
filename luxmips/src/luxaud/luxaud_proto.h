/* SPDX-License-Identifier: GPL-2.0-only */
/* Shared state protocol between luxaud (background decoder + FFT) and luxmenud (visualizer UI). */
#ifndef LUXAUD_PROTO_H
#define LUXAUD_PROTO_H
#include <stdint.h>

#define LUXAUD_MAGIC 0x4455414Cu /* "LAUD" */
#define LUXAUD_BANDS 24
#define LUXAUD_FINE 64	/* the music player's columns (luxmenu viz.c) */
#define LUXAUD_STATE_PATH "/run/luxaud.state"

enum {
	LUXAUD_INIT = 0,
	LUXAUD_PLAYING = 1,
	LUXAUD_PAUSED = 2,
	LUXAUD_EOF = 3,
	LUXAUD_ERR = 4,
};

struct luxaud_state {
	uint32_t magic;
	uint32_t seq;
	uint32_t state;
	uint32_t pos_ms;
	uint32_t dur_ms;
	uint32_t sample_rate;
	uint32_t channels;
	uint32_t bitrate_kbps;
	uint8_t  bands[LUXAUD_BANDS];
	uint8_t  peak_l;
	uint8_t  peak_r;
	uint8_t  kick;     /* 0..255 bass kick onset pulse (drives floor ripples & beams) */
	uint8_t  snare;    /* 0..255 snare/hi-hat transient pulse (drives star glints & sparkles) */
	char     title[96];
	char     artist[64];
	char     album[64];
	char     codec[32];
	/* since 2026-12-07 (a reader of an older file finds fine_n == 0 and uses bands[]) */
	uint8_t  fine[LUXAUD_FINE];	/* 0..255, 47 Hz..16 kHz in logarithmic steps, from a 1024-point FFT */
	uint8_t  fine_n;		/* LUXAUD_FINE once fine[] is being written */
};

#endif
