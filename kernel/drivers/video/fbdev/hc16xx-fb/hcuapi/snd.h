/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef _HCUAPI_SND_H_
#define _HCUAPI_SND_H_
#include <hcuapi/iocbase.h>
#include <hcuapi/codec_id.h>
#ifndef __KERNEL__
#include <stdint.h>
#endif
#define SND_IOCTL_GETCAP _IOR(SND_IOCBASE, 0, struct snd_capability)
#define SND_IOCTL_HW_PARAMS _IOW(SND_IOCBASE, 1, struct snd_pcm_params)
#define SND_IOCTL_HW_FREE _IO(SND_IOCBASE, 2)
#define SND_IOCTL_START _IO(SND_IOCBASE, 3)
#define SND_IOCTL_DROP _IO(SND_IOCBASE, 4)
#define SND_IOCTL_DELAY _IOR(SND_IOCBASE, 5, snd_pcm_uframes_t)
#define SND_IOCTL_DRAIN _IO(SND_IOCBASE, 6)
#define SND_IOCTL_PAUSE _IO(SND_IOCBASE, 7)
#define SND_IOCTL_RESUME _IO(SND_IOCBASE, 8)
#define SND_IOCTL_XFER _IOWR(SND_IOCBASE, 9, struct snd_xfer)
#define SND_IOCTL_AVAIL_MIN _IOW(SND_IOCBASE, 10, snd_pcm_uframes_t)
#define SND_IOCTL_SET_VOLUME _IOW(SND_IOCBASE, 11, uint8_t)
#define SND_IOCTL_GET_VOLUME _IOR(SND_IOCBASE, 12, uint8_t)
#define SND_IOCTL_SRC_SEL _IOW(SND_IOCBASE, 13, snd_pcm_source_t)
#define SND_IOCTL_SRC_SEL_CLEAR _IOW(SND_IOCBASE, 14, snd_pcm_source_t)
#define SND_IOCTL_SET_MUTE _IO(SND_IOCBASE, 15)
#define SND_IOCTL_GET_HW_INFO _IOR(SND_IOCBASE, 16, struct snd_hw_info)
#define SND_IOCTL_SET_RECORD _IO(SND_IOCBASE, 17)
#define SND_IOCTL_FREE_RECORD _IO(SND_IOCBASE, 18)
#define SND_IOCTL_SET_FREE_RECORD _IO(SND_IOCBASE, 18)
#define SND_IOCTL_SET_TWOTONE _IOW(SND_IOCBASE, 19, struct snd_twotone)
#define SND_IOCTL_SET_LR_BALANCE _IOW(SND_IOCBASE, 20, struct snd_lr_balance)
#define SND_IOCTL_SET_EQ6 _IOW(SND_IOCBASE, 21, struct snd_audio_eq6)
#define SND_IOCTL_SET_FLUSH_TIME _IO(SND_IOCBASE, 22)
#define SND_IOCTL_SET_EQ_ONOFF _IO(SND_IOCBASE, 24)
#define SND_IOCTL_SET_EQ_BAND _IOW(SND_IOCBASE, 25, struct snd_eq_band_setting)
#define SND_IOCTL_SET_PBE _IO(SND_IOCBASE, 26)
#define SND_IOCTL_SET_PBE_PRECUT _IO(SND_IOCBASE, 27)
#define SND_IOCTL_SET_AUTO_MUTE_ONOFF _IO(SND_IOCBASE, 28)
#define SND_IOCTL_SET_EXTRA_DATA_PATH _IO(SND_IOCBASE, 29)
#define SND_IOCTL_SET_EXTRA_DATA_PATH_ONOFF _IO(SND_IOCBASE, 30)
#define SND_IOCTL_SET_DRC_PARAM _IOW(SND_IOCBASE, 31, struct snd_drc_setting)
#define SND_IOCTL_GET_DRC_PARAM _IOR(SND_IOCBASE, 31, struct snd_drc_setting)
#define SND_IOCTL_SET_EOF _IO(SND_IOCBASE, 33)
#define SND_IOCTL_SET_HDMI_MUTE _IO(SND_IOCBASE, 34)
#define SND_EVENT_AUDIO_INFO _IOW(SND_IOCBASE, 50, struct snd_pcm_params)
#define SND_EVENT_UNDERRUN _IO(SND_IOCBASE, 51)
#define SND_IOCTL_SET_CJC8988_INPUT _IOW(SND_IOCBASE, 100, struct snd_cjc8988_input)
typedef unsigned long snd_pcm_uframes_t;
typedef int snd_pcm_access_t;
#define SND_PCM_ACCESS_RW_INTERLEAVED ((snd_pcm_access_t) 0)
#define SND_PCM_ACCESS_RW_NONINTERLEAVED ((snd_pcm_access_t) 1)
#define SND_PCM_ACCESS_LAST SND_PCM_ACCESS_RW_NONINTERLEAVED
typedef int snd_pcm_format_t;
#define SND_PCM_FORMAT_S8 ((snd_pcm_format_t) 0)
#define SND_PCM_FORMAT_U8 ((snd_pcm_format_t) 1)
#define SND_PCM_FORMAT_S16_LE ((snd_pcm_format_t) 2)
#define SND_PCM_FORMAT_S16_BE ((snd_pcm_format_t) 3)
#define SND_PCM_FORMAT_U16_LE ((snd_pcm_format_t) 4)
#define SND_PCM_FORMAT_U16_BE ((snd_pcm_format_t) 5)
#define SND_PCM_FORMAT_S24_LE ((snd_pcm_format_t) 6)
#define SND_PCM_FORMAT_S24_BE ((snd_pcm_format_t) 7)
#define SND_PCM_FORMAT_U24_LE ((snd_pcm_format_t) 8)
#define SND_PCM_FORMAT_U24_BE ((snd_pcm_format_t) 9)
#define SND_PCM_FORMAT_S32_LE ((snd_pcm_format_t) 10)
#define SND_PCM_FORMAT_S32_BE ((snd_pcm_format_t) 11)
#define SND_PCM_FORMAT_U32_LE ((snd_pcm_format_t) 12)
#define SND_PCM_FORMAT_U32_BE ((snd_pcm_format_t) 13)
#define SND_PCM_FORMAT_FLOAT_LE ((snd_pcm_format_t) 14)
#define SND_PCM_FORMAT_FLOAT_BE ((snd_pcm_format_t) 15)
#define SND_PCM_FORMAT_FLOAT64_LE ((snd_pcm_format_t) 16)
#define SND_PCM_FORMAT_FLOAT64_BE ((snd_pcm_format_t) 17)
#define SND_PCM_FORMAT_IEC958_SUBFRAME_LE ((snd_pcm_format_t) 18)
#define SND_PCM_FORMAT_IEC958_SUBFRAME_BE ((snd_pcm_format_t) 19)
#define SND_PCM_FORMAT_MU_LAW ((snd_pcm_format_t) 20)
#define SND_PCM_FORMAT_A_LAW ((snd_pcm_format_t) 21)
#define SND_PCM_FORMAT_IMA_ADPCM ((snd_pcm_format_t) 22)
#define SND_PCM_FORMAT_MPEG ((snd_pcm_format_t) 23)
#define SND_PCM_FORMAT_GSM ((snd_pcm_format_t) 24)
#define SND_PCM_FORMAT_SPECIAL ((snd_pcm_format_t) 31)
#define SND_PCM_FORMAT_S24_3LE ((snd_pcm_format_t) 32)
#define SND_PCM_FORMAT_S24_3BE ((snd_pcm_format_t) 33)
#define SND_PCM_FORMAT_U24_3LE ((snd_pcm_format_t) 34)
#define SND_PCM_FORMAT_U24_3BE ((snd_pcm_format_t) 35)
#define SND_PCM_FORMAT_S20_3LE ((snd_pcm_format_t) 36)
#define SND_PCM_FORMAT_S20_3BE ((snd_pcm_format_t) 37)
#define SND_PCM_FORMAT_U20_3LE ((snd_pcm_format_t) 38)
#define SND_PCM_FORMAT_U20_3BE ((snd_pcm_format_t) 39)
#define SND_PCM_FORMAT_S18_3LE ((snd_pcm_format_t) 40)
#define SND_PCM_FORMAT_S18_3BE ((snd_pcm_format_t) 41)
#define SND_PCM_FORMAT_U18_3LE ((snd_pcm_format_t) 42)
#define SND_PCM_FORMAT_U18_3BE ((snd_pcm_format_t) 43)
#define SND_PCM_FORMAT_G723_24 ((snd_pcm_format_t) 44)
#define SND_PCM_FORMAT_G723_24_1B ((snd_pcm_format_t) 45)
#define SND_PCM_FORMAT_G723_40 ((snd_pcm_format_t) 46)
#define SND_PCM_FORMAT_G723_40_1B ((snd_pcm_format_t) 47)
#define SND_PCM_FORMAT_DSD_U8 ((snd_pcm_format_t) 48)
#define SND_PCM_FORMAT_DSD_U16_LE ((snd_pcm_format_t) 49)
#define SND_PCM_FORMAT_RAW ((snd_pcm_format_t) 50)
#define SND_PCM_FORMAT_LAST SND_PCM_FORMAT_RAW
#define SND_PCM_FORMAT_S16 SND_PCM_FORMAT_S16_LE
#define SND_PCM_FORMAT_U16 SND_PCM_FORMAT_U16_LE
#define SND_PCM_FORMAT_S24 SND_PCM_FORMAT_S24_LE
#define SND_PCM_FORMAT_U24 SND_PCM_FORMAT_U24_LE
#define SND_PCM_FORMAT_S32 SND_PCM_FORMAT_S32_LE
#define SND_PCM_FORMAT_U32 SND_PCM_FORMAT_U32_LE
#define SND_PCM_FORMAT_FLOAT SND_PCM_FORMAT_FLOAT_LE
#define SND_PCM_FORMAT_FLOAT64 SND_PCM_FORMAT_FLOAT64_LE
#define SND_PCM_FORMAT_IEC958_SUBFRAME SND_PCM_FORMAT_IEC958_SUBFRAME_LE
#define SND_PCM_RATE_5512 1
#define SND_PCM_RATE_8000 2
#define SND_PCM_RATE_11025 4
#define SND_PCM_RATE_12000 8
#define SND_PCM_RATE_16000 16
#define SND_PCM_RATE_22050 32
#define SND_PCM_RATE_24000 64
#define SND_PCM_RATE_32000 128
#define SND_PCM_RATE_44100 256
#define SND_PCM_RATE_48000 512
#define SND_PCM_RATE_64000 1024
#define SND_PCM_RATE_88200 2048
#define SND_PCM_RATE_96000 4096
#define SND_PCM_RATE_128000 8192
#define SND_PCM_RATE_176400 16384
#define SND_PCM_RATE_192000 32768
#define SND_PCM_RATE_8000_44100 0x1fe
#define SND_PCM_RATE_8000_48000 0x3fe
#define SND_PCM_RATE_8000_96000 0x1ffe
#define SND_PCM_RATE_8000_192000 0xdffe
#define _SND_PCM_FMTBIT(format) (1ULL << (int)(SND_PCM_FORMAT_##format))
#define SND_PCM_FMTBIT_S8 _SND_PCM_FMTBIT(S8)
#define SND_PCM_FMTBIT_U8 _SND_PCM_FMTBIT(U8)
#define SND_PCM_FMTBIT_S16_LE _SND_PCM_FMTBIT(S16_LE)
#define SND_PCM_FMTBIT_S16_BE _SND_PCM_FMTBIT(S16_BE)
#define SND_PCM_FMTBIT_U16_LE _SND_PCM_FMTBIT(U16_LE)
#define SND_PCM_FMTBIT_U16_BE _SND_PCM_FMTBIT(U16_BE)
#define SND_PCM_FMTBIT_S24_LE _SND_PCM_FMTBIT(S24_LE)
#define SND_PCM_FMTBIT_S24_BE _SND_PCM_FMTBIT(S24_BE)
#define SND_PCM_FMTBIT_U24_LE _SND_PCM_FMTBIT(U24_LE)
#define SND_PCM_FMTBIT_U24_BE _SND_PCM_FMTBIT(U24_BE)
#define SND_PCM_FMTBIT_S32_LE _SND_PCM_FMTBIT(S32_LE)
#define SND_PCM_FMTBIT_S32_BE _SND_PCM_FMTBIT(S32_BE)
#define SND_PCM_FMTBIT_U32_LE _SND_PCM_FMTBIT(U32_LE)
#define SND_PCM_FMTBIT_U32_BE _SND_PCM_FMTBIT(U32_BE)
#define SND_PCM_FMTBIT_FLOAT_LE _SND_PCM_FMTBIT(FLOAT_LE)
#define SND_PCM_FMTBIT_FLOAT_BE _SND_PCM_FMTBIT(FLOAT_BE)
#define SND_PCM_FMTBIT_FLOAT64_LE _SND_PCM_FMTBIT(FLOAT64_LE)
#define SND_PCM_FMTBIT_FLOAT64_BE _SND_PCM_FMTBIT(FLOAT64_BE)
#define SND_PCM_FMTBIT_IEC958_SUBFRAME_LE _SND_PCM_FMTBIT(IEC958_SUBFRAME_LE)
#define SND_PCM_FMTBIT_IEC958_SUBFRAME_BE _SND_PCM_FMTBIT(IEC958_SUBFRAME_BE)
#define SND_PCM_FMTBIT_MU_LAW _SND_PCM_FMTBIT(MU_LAW)
#define SND_PCM_FMTBIT_A_LAW _SND_PCM_FMTBIT(A_LAW)
#define SND_PCM_FMTBIT_IMA_ADPCM _SND_PCM_FMTBIT(IMA_ADPCM)
#define SND_PCM_FMTBIT_MPEG _SND_PCM_FMTBIT(MPEG)
#define SND_PCM_FMTBIT_GSM _SND_PCM_FMTBIT(GSM)
#define SND_PCM_FMTBIT_SPECIAL _SND_PCM_FMTBIT(SPECIAL)
#define SND_PCM_FMTBIT_S24_3LE _SND_PCM_FMTBIT(S24_3LE)
#define SND_PCM_FMTBIT_U24_3LE _SND_PCM_FMTBIT(U24_3LE)
#define SND_PCM_FMTBIT_S24_3BE _SND_PCM_FMTBIT(S24_3BE)
#define SND_PCM_FMTBIT_U24_3BE _SND_PCM_FMTBIT(U24_3BE)
#define SND_PCM_FMTBIT_S20_3LE _SND_PCM_FMTBIT(S20_3LE)
#define SND_PCM_FMTBIT_U20_3LE _SND_PCM_FMTBIT(U20_3LE)
#define SND_PCM_FMTBIT_S20_3BE _SND_PCM_FMTBIT(S20_3BE)
#define SND_PCM_FMTBIT_U20_3BE _SND_PCM_FMTBIT(U20_3BE)
#define SND_PCM_FMTBIT_S18_3LE _SND_PCM_FMTBIT(S18_3LE)
#define SND_PCM_FMTBIT_U18_3LE _SND_PCM_FMTBIT(U18_3LE)
#define SND_PCM_FMTBIT_S18_3BE _SND_PCM_FMTBIT(S18_3BE)
#define SND_PCM_FMTBIT_U18_3BE _SND_PCM_FMTBIT(U18_3BE)
#define SND_PCM_FMTBIT_G723_24 _SND_PCM_FMTBIT(G723_24)
#define SND_PCM_FMTBIT_G723_24_1B _SND_PCM_FMTBIT(G723_24_1B)
#define SND_PCM_FMTBIT_G723_40 _SND_PCM_FMTBIT(G723_40)
#define SND_PCM_FMTBIT_G723_40_1B _SND_PCM_FMTBIT(G723_40_1B)
#define SND_PCM_FMTBIT_DSD_U8 _SND_PCM_FMTBIT(DSD_U8)
#define SND_PCM_FMTBIT_DSD_U16_LE _SND_PCM_FMTBIT(DSD_U16_LE)
#define SND_PCM_FMTBIT_RAW _SND_PCM_FMTBIT(RAW)
#define SND_PCM_FMTBIT_S16 SND_PCM_FMTBIT_S16_LE
#define SND_PCM_FMTBIT_U16 SND_PCM_FMTBIT_U16_LE
#define SND_PCM_FMTBIT_S24 SND_PCM_FMTBIT_S24_LE
#define SND_PCM_FMTBIT_U24 SND_PCM_FMTBIT_U24_LE
#define SND_PCM_FMTBIT_S32 SND_PCM_FMTBIT_S32_LE
#define SND_PCM_FMTBIT_U32 SND_PCM_FMTBIT_U32_LE
#define SND_PCM_FMTBIT_FLOAT SND_PCM_FMTBIT_FLOAT_LE
#define SND_PCM_FMTBIT_FLOAT64 SND_PCM_FMTBIT_FLOAT64_LE
#define SND_PCM_FMTBIT_IEC958_SUBFRAME SND_PCM_FMTBIT_IEC958_SUBFRAME_LE
typedef uint32_t snd_pcm_source_t;
#define SND_PCM_SOURCE_AUDPAD 0
#define SND_PCM_SOURCE_HDMIRX 1
#define SND_SPO_SOURCE_I2SODMA 0
#define SND_SPO_SOURCE_SPODMA 1
#define SND_SPO_SOURCE_HDMI_RX 2
typedef uint32_t snd_pcm_dest_t;
#define SND_PCM_DEST_DMA 0
#define SND_PCM_DEST_BYPASS 1
#define SND_PCM_SOURCEBIT_AUDPAD (1 << SND_PCM_SOURCE_AUDPAD)
#define SND_PCM_SOURCEBIT_HDMIRX (1 << SND_PCM_SOURCE_HDMIRX)
#define SPDIF_BYPASS_OFF 0
#define SPDIF_BYPASS_RAW 1
#define SPDIF_BYPASS_PCM 2
#define SPDIF_BYPASS_RAW_USE_PREAMBLE (SPDIF_BYPASS_RAW)
#define SPDIF_BYPASS_RAW_NO_PREAMBLE 3
enum {
    SND_PCM_ALIGN_LEFT = 0,
    SND_PCM_ALIGN_RIGHT = 1,
};
struct snd_capability
{
  uint32_t rates;
  uint64_t formats;
};
struct snd_pcm_params
{
  snd_pcm_access_t access;
  snd_pcm_format_t format;
  enum HCAVCodecID codec_id;
  unsigned int rate;
  uint8_t align;
  uint8_t sync_mode;
  uint8_t channels;
  uint8_t bitdepth;
  uint16_t start_threshold;
  snd_pcm_source_t pcm_source;
  snd_pcm_dest_t pcm_dest;
  uint32_t period_size;
  uint32_t periods;
  uint32_t audio_flush_thres;
  uint16_t spo_iec_pc;
  uint16_t no_preamble;
  uint32_t use_spo_dma;
  int slave_mode;
};
struct snd_xfer
{
  void *data;
  snd_pcm_uframes_t frames;
  uint32_t tstamp_ms;
};
struct snd_hw_info
{
  uint32_t dma_addr;
  uint32_t dma_size;
  struct snd_pcm_params pcm_params;
  uint32_t i2si_wr_idx_register;
  uint32_t i2si_rd_idx_register;
};
typedef enum SND_TWOTONE_MODE {
    SND_TWOTONE_MODE_STANDARD = 0,
    SND_TWOTONE_MODE_MUSIC = 1,
    SND_TWOTONE_MODE_MOVIE = 2,
    SND_TWOTONE_MODE_SPORT = 3,
    SND_TWOTONE_MODE_USER = 4,
} snd_twotone_mode_e;
typedef enum SND_EQ6_MODE {
    SND_EQ6_MODE_OFF = 0,
    SND_EQ6_MODE_NORMAL = 1,
    SND_EQ6_MODE_CLASSIC = 2,
    SND_EQ6_MODE_JAZZ = 3,
    SND_EQ6_MODE_ROCK = 4,
    SND_EQ6_MODE_POP = 5,
} snd_eq6_mode_e;
struct snd_twotone
{
  int onoff;
  snd_twotone_mode_e tt_mode;
  int bass_index;
  int treble_index;
};
struct snd_lr_balance
{
  int onoff;
  int lr_balance_index;
};
struct snd_audio_eq6
{
  int onoff;
  snd_eq6_mode_e mode;
};
struct snd_cjc8988_input
{
  char input_name[20];
};
struct snd_eq_band_setting
{
  int band;
  int cutoff;
  int q;
  int gain;
};
struct snd_drc_setting
{
  float peak_dBFS;
  float gain_dBFS;
};
#endif
