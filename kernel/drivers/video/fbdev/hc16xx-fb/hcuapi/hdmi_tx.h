/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef __HCUAPI_HDMI_TX_H_
#define __HCUAPI_HDMI_TX_H_
#include <hcuapi/iocbase.h>
#include <hcuapi/tvtype.h>
#include <hcuapi/hdmi_cec.h>
#define HDMI_TX_GET_EDID_TVSYS _IOR(HDMI_TX_IOCBASE, 0, enum TVSYS)
#define HDMI_TX_GET_EDIDINFO _IOR(HDMI_TX_IOCBASE, 1, struct hdmi_edidinfo)
#define HDMI_TX_NOTIFY_CONNECT _IO(HDMI_TX_IOCBASE, 8)
#define HDMI_TX_NOTIFY_DISCONNECT _IO(HDMI_TX_IOCBASE, 9)
#define HDMI_TX_NOTIFY_EDIDREADY _IOR(HDMI_TX_IOCBASE, 10, struct hdmi_edidinfo)
#define HDMI_TX_MAX_EDID_TVSYS_NUM 16
typedef int hdmi_edid_audio_format_t;
typedef enum HDMI_EDID_AUDIO_FMTBIT {
    HDMI_EDID_AUDIO_FMTBIT_LPCM = 1,
    HDMI_EDID_AUDIO_FMTBIT_AC3 = 2,
    HDMI_EDID_AUDIO_FMTBIT_MPEG1 = 4,
    HDMI_EDID_AUDIO_FMTBIT_MP3 = 8,
    HDMI_EDID_AUDIO_FMTBIT_MPEG2 = 16,
    HDMI_EDID_AUDIO_FMTBIT_AAC = 32,
    HDMI_EDID_AUDIO_FMTBIT_DTS = 64,
    HDMI_EDID_AUDIO_FMTBIT_ATRAC = 128,
    HDMI_EDID_AUDIO_FMTBIT_ONEBITAUDIO = 256,
    HDMI_EDID_AUDIO_FMTBIT_DD_PLUS = 512,
    HDMI_EDID_AUDIO_FMTBIT_DTS_HD = 1024,
    HDMI_EDID_AUDIO_FMTBIT_MAT_MLP = 2048,
    HDMI_EDID_AUDIO_FMTBIT_DST = 4096,
    HDMI_EDID_AUDIO_FMTBIT_BYE1PRO = 8192,
} hdmi_edid_audio_fmtbit_e;
typedef struct hdmi_edidinfo
{
  enum TVSYS tvsys[HDMI_TX_MAX_EDID_TVSYS_NUM];
  int num_tvsys;
  hdmi_edid_audio_format_t audfmt;
  enum TVSYS best_tvsys;
} hdmi_edidinfo_t;
#endif
