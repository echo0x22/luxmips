/* Synthetic stereo input for the mirror RTP fixture. Writes length-prefixed raw AAC-ELD. */
#include <arpa/inet.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <fdk-aac/aacenc_lib.h>

int main(void)
{
    HANDLE_AACENCODER enc = NULL;
    if (aacEncOpen(&enc, 0, 2) ||
        aacEncoder_SetParam(enc, AACENC_AOT, AOT_ER_AAC_ELD) ||
        aacEncoder_SetParam(enc, AACENC_SAMPLERATE, 44100) ||
        aacEncoder_SetParam(enc, AACENC_CHANNELMODE, MODE_2) ||
        aacEncoder_SetParam(enc, AACENC_TRANSMUX, TT_MP4_RAW) ||
        aacEncoder_SetParam(enc, AACENC_GRANULE_LENGTH, 480) ||
        aacEncoder_SetParam(enc, AACENC_SBR_MODE, 0) ||
        aacEncoder_SetParam(enc, AACENC_BITRATE, 128000) ||
        aacEncEncode(enc, NULL, NULL, NULL, NULL)) return 1;

    for (int n = 0; n < 120; n++) {
        int16_t pcm[960];
        unsigned char encoded[2048];
        for (int i = 0; i < 480; i++) {
            double t = 2 * M_PI * (n * 480 + i) / 44100.0;
            pcm[2*i] = lrint(6000 * sin(997 * t));
            pcm[2*i+1] = lrint(4000 * sin(1511 * t));
        }
        void *src = pcm, *dst = encoded;
        int in_size = sizeof(pcm), out_size = sizeof(encoded);
        int in_id = IN_AUDIO_DATA, out_id = OUT_BITSTREAM_DATA, two = 2, one = 1;
        AACENC_BufDesc in = {1, &src, &in_id, &in_size, &two};
        AACENC_BufDesc out = {1, &dst, &out_id, &out_size, &one};
        AACENC_InArgs args = {.numInSamples = 960};
        AACENC_OutArgs result = {0};
        if (aacEncEncode(enc, &in, &out, &args, &result)) return 1;
        if (!result.numOutBytes) continue;
        uint32_t len = htonl(result.numOutBytes);
        if (fwrite(&len, 4, 1, stdout) != 1 ||
            fwrite(encoded, result.numOutBytes, 1, stdout) != 1) return 1;
    }
    aacEncClose(&enc);
    return fflush(stdout) != 0;
}
