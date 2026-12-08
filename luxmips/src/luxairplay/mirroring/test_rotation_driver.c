/* File-only driver for test_rotation.py. The .inc files come from the pinned
 * UxPlay source under test. All access units are generated clear H.264. */
#include <arpa/inet.h>
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "raop.h"
#include "byteutils.h"

#define logger_log(...) ((void)0)
#define utils_data_to_string(...) NULL

struct fixture {
    raop_callbacks_t callbacks;
    raop_ntp_t *ntp;
};

static int geometry(void *cls, video_codec_t codec, unsigned short sw, unsigned short sh,
                    unsigned short x, unsigned short y, unsigned short w, unsigned short h)
{
    if (codec != VIDEO_CODEC_H264) return -1;
    fprintf(stderr, "%u %u %u %u %u %u\n", sw, sh, x, y, w, h);
    return 0;
}

static void frame(void *cls, raop_ntp_t *ntp, video_decode_struct *video)
{
    uint32_t header[] = {htonl(video->data_len), htonl(video->nal_count)};
    if (fwrite(header, sizeof(header), 1, stdout) != 1 ||
        fwrite(video->data, 1, video->data_len, stdout) != (size_t)video->data_len) exit(2);
}

static void idle(void *cls) {}

int main(void)
{
    struct fixture receiver = {.callbacks = {
        .video_process = frame, .video_set_codec_and_size = geometry,
        .video_pause = idle, .video_resume = idle
    }};
    struct fixture *raop_rtp_mirror = &receiver;
    video_codec_t codec = VIDEO_CODEC_UNKNOWN;
    uint64_t ntp_timestamp_nal = 0, ntp_timestamp_local = 0, ntp_timestamp_remote = 0;
    bool conn_reset = false, h265_video = false, logger_debug = false;
    bool video_stream_suspended = false, unsupported_codec = false;
    unsigned char nal_start_code[] = {0, 0, 0, 1};
#include "config_state.inc"

    for (;;) {
        uint32_t record[5];
        size_t count = fread(record, 1, sizeof(record), stdin);
        if (!count && feof(stdin)) break;
        if (count != sizeof(record)) return 2;
        uint32_t size = ntohl(record[0]), kind = ntohl(record[1]);
        if (!size || size > 1024 * 1024 || kind > 1) return 2;
        int payload_size = (int)size;
        uint64_t ntp_timestamp_raw = ntohl(record[2]);
        float dimensions[] = {(float)ntohl(record[3]), (float)ntohl(record[4])};
        unsigned char packet[128] = {0};
        packet[6] = 0x16;
        memcpy(packet + 16, dimensions, sizeof(dimensions));
        memcpy(packet + 40, dimensions, sizeof(dimensions));
        memcpy(packet + 56, dimensions, sizeof(dimensions));
        unsigned char *payload = malloc(size);
        if (!payload || fread(payload, 1, size, stdin) != size) return 2;
        switch (kind) {
        case 0: {
#include "allocate_au.inc"
            memcpy(payload_decrypted, payload, size);
#include "assemble_au.inc"
        }
#include "codec_packet.inc"
        }
        free(payload);
        if (conn_reset || unsupported_codec) return 3;
    }
    return ferror(stdin) || fflush(stdout) == EOF;
}
