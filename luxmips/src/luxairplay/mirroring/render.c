/* SPDX-License-Identifier: GPL-2.0-only */
/* Read framed Annex-B video and raw AAC-ELD on stdin. Only this process touches lxrx. */
#include <arpa/inet.h>
#include <stdatomic.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <libavcodec/avcodec.h>
#include "lxrx.h"
#include "video_stats.h"

static atomic_int shown;
struct mirror_audio {
    AVCodecContext *decoder;
    AVFrame *frame;
    int started;
    uint64_t packets, decoded, queued, queued_non_silent_packets;
};
static int audio_dir = -1;
static int64_t next_audio_sample;
static void audio_sample(struct mirror_audio *a, struct lxrx *rx, int force)
{
    int64_t now = lxrx_now_us();
    if (audio_dir < 0 || (!force && now < next_audio_sample)) return;
    next_audio_sample = now + 1000000;
    struct lxrx_stats stats = {0};
    if (rx) lxrx_stats(rx, &stats);
    const char *tmp = "luxairmirror.audio.tmp";
    int fd = openat(audio_dir, tmp, O_WRONLY|O_CREAT|O_TRUNC|O_NOFOLLOW|O_CLOEXEC, 0600);
    if (fd < 0) return;
    int n = dprintf(fd, "active=%d\neld_packets=%" PRIu64 "\ndecoded_frames=%" PRIu64
                    "\nqueued_frames=%" PRIu64 "\nalsa_frames_written=%" PRIu64
                    "\nqueued_non_silent_packets=%" PRIu64 "\nalsa_non_silent_writes=%" PRIu64 "\n",
                    a->started, a->packets, a->decoded, a->queued, stats.alsa_frames_written,
                    a->queued_non_silent_packets, stats.alsa_non_silent_writes);
    if (!close(fd) && n >= 0) renameat(audio_dir, tmp, audio_dir, "luxairmirror.audio");
}
static void audio_close(struct mirror_audio *a, struct lxrx *rx)
{
    if (a->started) lxrx_audio_stop(rx);
    a->started = 0;
    av_frame_free(&a->frame);
    avcodec_free_context(&a->decoder);
}
static int audio_open(struct mirror_audio *a)
{
    /* MPEG-4 ER AAC ELD, 44.1 kHz stereo, 480 samples, no SBR. */
    static const uint8_t asc[] = {0xf8, 0xe8, 0x50, 0x00};
    const AVCodec *codec = avcodec_find_decoder_by_name("aac");
    if (!codec || !(a->decoder = avcodec_alloc_context3(codec))) return -1;
    a->frame = av_frame_alloc();
    a->decoder->extradata = av_mallocz(sizeof(asc) + AV_INPUT_BUFFER_PADDING_SIZE);
    if (!a->frame || !a->decoder->extradata) return -1;
    memcpy(a->decoder->extradata, asc, sizeof(asc));
    a->decoder->extradata_size = sizeof(asc);
    a->decoder->sample_rate = 44100;
    av_channel_layout_default(&a->decoder->ch_layout, 2);
    return avcodec_open2(a->decoder, codec, NULL);
}
static void audio_frame(struct mirror_audio *a, struct lxrx *rx, uint8_t *buf,
                        size_t len, uint64_t pts, unsigned gain)
{
    a->packets++;
    if (!a->decoder && audio_open(a) < 0) { audio_close(a, rx); return; }
    AVPacket packet = {.data = buf, .size = len};
    if (avcodec_send_packet(a->decoder, &packet) < 0) return;
    AVFrame *f = a->frame;
    while (avcodec_receive_frame(a->decoder, f) == 0) {
        if (f->format == AV_SAMPLE_FMT_FLTP && f->ch_layout.nb_channels == 2 &&
            f->sample_rate == 44100 && f->nb_samples == 480) {
            int16_t pcm[480 * 2] = {0};
            int non_silent = 0;
            float scale = 2.0f * gain; /* normalized float to S16 at Q14 gain */
            if (gain) {
                for (int ch = 0; ch < 2; ch++) {
                    const float *plane = (const float *)f->extended_data[ch];
                    for (int i = 0; i < 480; i++) {
                        float v = plane[i] * scale;
                        pcm[2*i + ch] = v > 32767 ? 32767 : (v < -32768 ? -32768 : (int)v);
                        non_silent |= pcm[2*i + ch] != 0;
                    }
                }
            }
            a->decoded += 480;
            if (!a->started)
                a->started = lxrx_audio_start(rx, LXRX_PCM_S16LE, 44100, 2, NULL, 0) == 0;
            if (a->started && !lxrx_audio_frame(rx, (const uint8_t *)pcm, sizeof(pcm), pts, 0)) {
                a->queued += 480;
                a->queued_non_silent_packets += non_silent;
            }
        }
        av_frame_unref(f);
    }
}
static void presented(void *arg, const struct lxrx_event *event)
{
    if (event->type == LXRX_EV_SHOWN && !atomic_exchange(&shown, 1)) {
        if (write(STDOUT_FILENO, "P", 1) != 1) _exit(1);
    }
}

static int finish(struct lxrx *rx)
{
    if (!rx) return 0;
    int done = 0;
    int64_t until = lxrx_now_us() + 2000000;
    while (lxrx_now_us() < until && (done = lxrx_video_drain(rx)) == 0)
        usleep(5000);
    struct lxrx_stats stats;
    lxrx_stats(rx, &stats);
    fprintf(stderr, "video %dx%d submitted=%u shown=%u dropped=%u errors=%u\n",
            stats.width, stats.height, stats.v_in, stats.v_shown, stats.v_dropped, stats.v_errors);
    video_stats_sample(rx, 0);
    lxrx_close(rx);
    return done == 1 && !stats.v_errors ? 0 : 1;
}
int main(void)
{
    struct lxrx *rx = NULL;
    struct mirror_audio audio = {0};
    unsigned char *buf = NULL;
    size_t capacity = 0;
    int error = 0;
    struct lxrx_opts options;
    const char *run = getenv("LUXMIRROR_RUN");
    audio_dir = open(run && *run ? run : "/run", O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    audio_sample(&audio, NULL, 1);
    av_log_set_level(AV_LOG_QUIET);
    video_stats_init();
    lxrx_opts_default(&options);
    options.sync = 0;
    options.event = presented;
    /* A fixed 80 ms buffer. The adaptive one follows the 90th percentile of arrival jitter, so at
     * 60 fps (16.7 ms per frame) about a third of a portrait mirror's frames arrived "late" and were
     * dropped on a busy Wi-Fi (measured over 15 s: 601 shown / 184 dropped; with 80 ms: 934 / 39).
     * LUXMIRROR_LATENCY_MS overrides it; -1 selects the adaptive buffer. */
    options.latency_ms = 80;
    {
        const char *latency = getenv("LUXMIRROR_LATENCY_MS");
        if (latency && *latency)
            options.latency_ms = atoi(latency);
    }
#ifdef LXRX_SIM
    options.no_screen = 1;
#endif
    for (;;) {
        uint32_t header[3];
        size_t count = fread(header, 1, sizeof(header), stdin);
        if (!count && feof(stdin)) break;
        if (count != sizeof(header)) { error = 1; break; }
        uint32_t tag = ntohl(header[0]);
        int is_audio = (tag >> 31) != 0;
        unsigned gain = (tag >> 16) & 0x7fff;
        size_t len = is_audio ? tag & 0xffff : tag;
        uint64_t pts = ((uint64_t)ntohl(header[1]) << 32) | ntohl(header[2]);
        if (!len) {
            audio_close(&audio, rx);
            if (rx) audio_sample(&audio, rx, 1);
            if (is_audio) continue; /* audio FLUSH keeps the video session open */
            error |= finish(rx);
            rx = NULL;
            atomic_store(&shown, 0);
            if (write(STDOUT_FILENO, "I", 1) != 1) return 1;
            continue;
        }
        if (len > 0x200000 - 512 || pts > INT64_MAX ||
            (is_audio && (len > 32768 || gain > 16384))) { error = 1; break; }
        if (len > capacity) {
            unsigned char *new_buf = realloc(buf, len + AV_INPUT_BUFFER_PADDING_SIZE);
            if (!new_buf) { error = 1; break; }
            buf = new_buf;
            capacity = len;
        }
        if (fread(buf, 1, len, stdin) != len) { error = 1; break; }
        if (is_audio) {
            memset(buf + len, 0, AV_INPUT_BUFFER_PADDING_SIZE);
            if (rx) audio_frame(&audio, rx, buf, len, pts, gain);
            if (rx) audio_sample(&audio, rx, audio.packets == 1);
            continue;
        }
        if (!rx) {
            memset(&audio, 0, sizeof(audio));
            rx = lxrx_open(&options);
            if (!rx || lxrx_video_start(rx, LXRX_H264, 0, 0)) {
                fprintf(stderr, "%s\n", lxrx_error);
                error = 1;
                break;
            }
        }
        audio_sample(&audio, rx, 0);
        if (lxrx_video_frame(rx, buf, len, (int64_t)pts, 0) < 0) { error = 1; break; }
        video_stats_sample(rx, 1);
    }
    free(buf);
    audio_close(&audio, rx);
    if (rx) audio_sample(&audio, rx, 1);
    if (audio_dir >= 0) close(audio_dir);
    return error | finish(rx);
}
