/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef _HCUAPI_AUDDEC_H_
#define _HCUAPI_AUDDEC_H_
#include <hcuapi/iocbase.h>
#define AUDDEC_INIT _IOW(AUDIO_IOCBASE, 1, struct audio_config)
#define AUDDEC_RLS _IO(AUDIO_IOCBASE, 2)
#define AUDDEC_PAUSE _IO(AUDIO_IOCBASE, 3)
#define AUDDEC_START _IO(AUDIO_IOCBASE, 4)
#define AUDDEC_FLUSH _IO(AUDIO_IOCBASE, 5)
#define AUDDEC_DRAIN _IO(AUDIO_IOCBASE, 6)
#define AUDDEC_CHECK_EOS _IOR(AUDIO_IOCBASE, 8, int)
#define AUDDEC_GET_CUR_TIME _IOR(AUDIO_IOCBASE, 10, int64_t)
#define AUDDEC_GET_STATUS _IOR(AUDIO_IOCBASE, 11, struct audio_decore_status)
#define AUDDEC_SET_BASE_TIME _IOW(AUDIO_IOCBASE, 21, unsigned long)
#define AUDDEC_CHANGE_SYNC_TYPE _IOW(AUDIO_IOCBASE, 22, enum AVSYNC_TYPE)
#define AUDDEC_GET_CAPABILITIES _IOR(AUDIO_IOCBASE, 23, unsigned int)
#define AUDDEC_SET_FLUSH_TIME _IO(AUDIO_IOCBASE, 24)
#define AUDIO_SET_MUTE _IOW(AUDIO_IOCBASE, 200, unsigned int)
#define AUDIO_SET_VOLUME _IOW(AUDIO_IOCBASE, 201, uint8_t)
#define AUDIO_GET_VOLUME _IOR(AUDIO_IOCBASE, 202, uint8_t)
#define AUDIO_SET_BYPASS_MODE _IOW(AUDIO_IOCBASE, 203, int)
#define AUDIO_GET_BYPASS_MODE _IOR(AUDIO_IOCBASE, 203, int)
#define AUDIO_CHANNEL_SELECT _IOW(AUDIO_IOCBASE, 204, audio_channel_select_t)
#define AUDIO_GET_STATUS _IOR(AUDIO_IOCBASE, 205, audio_status_t)
#define AUDIO_GET_UNDERRUN_TIMES _IOR(AUDIO_IOCBASE, 206, unsigned int)
typedef enum {
    AUDIO_STOPPED = 0,
    AUDIO_PLAYING = 1,
    AUDIO_PAUSED = 2,
} audio_play_state_t;
typedef enum {
    AUDIO_STEREO = 0,
    AUDIO_MONO_LEFT = 1,
    AUDIO_MONO_RIGHT = 2,
    AUDIO_MONO = 3,
    AUDIO_STEREO_SWAPPED = 4,
} audio_channel_select_t;
typedef struct audio_status
{
  uint8_t AV_sync_state;
  uint8_t mute_state;
  uint8_t play_state;
  uint8_t channel_select;
  uint8_t bypass_mode;
} audio_status_t;
struct audio_config
{
  uint8_t decode_mode;
  uint8_t sync_mode;
  uint8_t bits_per_coded_sample;
  uint8_t channels;
  uint32_t codec_id;
  uint32_t codec_tag;
  uint32_t sample_rate;
  uint32_t bit_rate;
  uint32_t block_align;
  uint32_t snd_devs;
  int audio_flush_thres;
  unsigned char extra_data[512];
  void *extradata;
  uint32_t codec_frame_size;
  uint32_t extradata_size;
  unsigned char extradata_mode;
  unsigned char bypass;
  int kshm_size;
  uint64_t channel_layout;
  int buffering_start;
  int buffering_end;
  int enable_audsink;
  int dma_buffer_time;
  int mix_priority;
  int mix_maximum_weight;
  int slave_mode;
} __attribute__((aligned(8)));
struct audio_decore_status
{
  uint32_t sample_rate;
  uint8_t channels;
  uint8_t bits_per_sample;
  uint8_t first_header_got;
  uint8_t first_header_parsed;
  uint32_t frames_decoded;
};
#endif
