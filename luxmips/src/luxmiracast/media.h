/* SPDX-License-Identifier: GPL-2.0-only */
/* luxmiracast media path: RTP/MPEG-TS from a Wi-Fi Display source -> hardware H.264 -> video plane,
 * LPCM/AAC -> vf-play. One media session at a time, run by its own thread. */
#ifndef MC_MEDIA_H
#define MC_MEDIA_H
#include <stdint.h>

enum mc_audio { MC_AUDIO_NONE, MC_AUDIO_LPCM, MC_AUDIO_AAC };

struct mc_media_cfg {
	int rtp_port;			/* UDP port the source streams to */
	int sound;			/* 0: decode audio but discard it (night / tests), 1: vf-play */
	int video_only;			/* ignore audio transport packets altogether */
	int volume;			/* vf-play -v; < 0: system volume */
	int log_frames;			/* per-frame timing lines on stderr */
	int early_au;			/* finish a video PES at its stuffed last TS packet (saves a frame) */
};

struct mc_media_stats {
	uint32_t frames, dropped, decode_errors, lost_packets, packets, idr_requests;
	uint64_t bytes;
	uint16_t width, height;
	uint32_t fps_x10;		/* shown frames per second over the last second, x10 */
	uint32_t lat_us_avg;		/* first packet of a frame -> plane flip, last second */
	uint32_t lat_us_max;
	uint32_t audio_pes;
	uint64_t pcm_frames;		/* stereo frames delivered to the player pipe */
	char audio[8];			/* "LPCM", "AAC", "none" */
	int active;			/* the thread is running */
	int64_t last_rx_ms;		/* monotonic time of the last RTP packet (0 = none yet) */
};

int mc_media_init(void);			/* map the hardware (root, /dev/mem); once */
int mc_media_start(const struct mc_media_cfg *cfg);
void mc_media_stop(void);			/* ends the thread, plane off */
int mc_media_take_idr_request(void);		/* 1 once per needed IDR request (rate limited) */
int mc_media_wake_fd(void);			/* readable when an IDR request is pending */
void mc_media_get_stats(struct mc_media_stats *s);
int64_t mc_now_ms(void);
int64_t mc_now_us(void);

#endif
