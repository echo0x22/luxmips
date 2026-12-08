/* SPDX-License-Identifier: GPL-2.0-only */
/* lxmedia: play a network URL (HTTP MP4/MPEG-TS/HLS/MJPEG, RTSP) through lxrx. libavformat
 * demuxes; lxrx decodes and shows. Used by luxcastd's phone page and by luxdlna. */
#ifndef LXMEDIA_H
#define LXMEDIA_H

#include <stddef.h>
#include <stdint.h>

struct lxrx;
/* Pull url until it ends or stop(arg) returns nonzero. stop() interrupts network reads and
 * pacing; report(arg) runs about twice a second. duration(), if supplied, runs once when the
 * input opens; the value is microseconds, or zero for unknown/live media. Returns 0 (also when
 * stopped) or a negative AVERROR with a message in error. */
int lxmedia_pull(struct lxrx *rx, const char *url, int with_audio, int (*stop)(void *),
                 void (*report)(void *), void (*duration)(void *, int64_t), void *arg, char *error, size_t error_size);
#endif
