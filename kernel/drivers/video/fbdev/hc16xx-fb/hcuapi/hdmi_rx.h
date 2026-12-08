/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef __HCUAPI_HDMI_RX_H_
#define __HCUAPI_HDMI_RX_H_
#include <hcuapi/iocbase.h>
#include <hcuapi/kshm.h>
#include <hcuapi/jpeg_enc.h>
#include <hcuapi/dis.h>
#include <hcuapi/viddec.h>
#include <hcuapi/hdmi_cec.h>
#define EDID_DATA_LEN 256
#define HDCP_KEY_LEN 286
typedef enum HDMI_RX_VIDEO_DATA_PATH {
    HDMI_RX_VIDEO_TO_HDMI_TX = 0,
    HDMI_RX_VIDEO_TO_DE = 1,
    HDMI_RX_VIDEO_TO_OSD = 2,
    HDMI_RX_VIDEO_TO_KSHM = 3,
    HDMI_RX_VIDEO_TO_DE_ROTATE = 4,
    HDMI_RX_VIDEO_TO_DE_AND_KSHM = 5,
    HDMI_RX_VIDEO_TO_DE_ROTATE_AND_KSHM = 6,
} hdmi_rx_video_data_path_e;
typedef enum HDMI_RX_AUDIO_DATA_PATH {
    HDMI_RX_AUDIO_BYPASS_TO_HDMI_TX = 0,
    HDMI_RX_AUDIO_BYPASS_TO_I2SO = 1,
    HDMI_RX_AUDIO_BYPASS_TO_SPDIF_OUT = 2,
    HDMI_RX_AUDIO_TO_I2SI_THEN_BYPASS_TO_HDMI_TX = 3,
    HDMI_RX_AUDIO_TO_I2SI_THEN_BYPASS_TO_HDMI_TX_AND_SPDIF_OUT = 4,
    HDMI_RX_AUDIO_TO_I2SI_AND_KSHM = 100,
    HDMI_RX_AUDIO_TO_I2SI_AND_KSHM_AND_BYPASS_TO_HDMI_TX = 101,
    HDMI_RX_AUDIO_TO_I2SI_AND_KSHM_AND_BYPASS_TO_SPDIF_OUT = 102,
    HDMI_RX_AUDIO_TO_I2SI_AND_KSHM_AND_I2SO = 103,
    HDMI_RX_AUDIO_TO_I2SI_AND_KSHM_AND_I2SO_AND_HDMI_TX = 103,
    HDMI_RX_AUDIO_TO_I2SI_AND_KSHM_AND_I2SO_AND_HDMI_TX_AND_SPDIF_OUT = 104,
    HDMI_RX_AUDIO_TO_I2SI_AND_I2SO = 105,
    HDMI_RX_AUDIO_TO_I2SI_AND_I2SO_AND_HDMI_TX = 105,
    HDMI_RX_AUDIO_TO_I2SI_AND_I2SO_AND_HDMI_TX_AND_SPDIF_OUT = 106,
    HDMI_RX_AUDIO_TO_SPDIF_IN_AND_KSHM = 200,
    HDMI_RX_AUDIO_TO_SPDIF_IN_AND_KSHM_AND_BYPASS_TO_HDMI_TX = 201,
    HDMI_RX_AUDIO_TO_SPDIF_IN_AND_KSHM_AND_BYPASS_TO_SPDIF_OUT = 202,
    HDMI_RX_AUDIO_TO_SPDIF_IN_AND_KSHM_AND_I2SO = 203,
    HDMI_RX_AUDIO_TO_SPDIF_IN_AND_KSHM_AND_I2SO_AND_HDMI_TX = 203,
    HDMI_RX_AUDIO_TO_SPDIF_IN_AND_KSHM_AND_I2SO_AND_HDMI_TX_AND_SPDIF_OUT = 204,
    HDMI_RX_AUDIO_TO_SPDIF_IN_AND_I2SO = 205,
    HDMI_RX_AUDIO_TO_SPDIF_IN_AND_I2SO_AND_HDMI_TX = 205,
    HDMI_RX_AUDIO_TO_SPDIF_IN_AND_I2SO_AND_HDMI_TX_AND_SPDIF_OUT = 206,
} hdmi_rx_audio_data_path_e;
typedef enum HDMI_RX_VIDEO_COLOR_FORMAT {
    HDMI_RX_VIDEO_FORMAT_RGB = 0,
    HDMI_RX_VIDEO_FORMAT_422 = 1,
    HDMI_RX_VIDEO_FORMAT_444 = 2,
    HDMI_RX_VIDEO_FORMAT_NUM = 3,
} hdmi_rx_video_color_format_e;
typedef enum HDMI_RX_DATA_RANGE {
    HDMI_RX_DATA_RANGE_FULL = 0,
    HDMI_RX_DATA_RANGE_LIMIT = 1,
} hdmi_rx_data_range_e;
typedef struct hdmi_rx_video_info
{
  enum HDMI_RX_VIDEO_COLOR_FORMAT color_format;
  int width;
  int height;
  hdmi_rx_data_range_e range;
  int frame_rate;
  int b_progressive;
} hdmi_rx_video_info_t;
enum {
    HDMI_RX_VIDEO_BLANK_UNBLANK = 0,
    HDMI_RX_VIDEO_BLANK_NORMAL = 1,
};
typedef struct hdmi_rx_hdcp_key
{
  uint8_t hdcp_key[HDCP_KEY_LEN];
  uint8_t b_encrypted;
  uint32_t seed;
} hdmi_rx_hdcp_key_t;
typedef struct hdmi_rx_edid_data
{
  uint8_t edid_data[EDID_DATA_LEN];
} hdmi_rx_edid_data_t;
typedef struct hdmi_rx_display_info
{
  enum DIS_TYPE dis_type;
  enum DIS_LAYER dis_layer;
} hdmi_rx_display_info_t;
#define HDMI_RX_START _IO(HDMI_RX_IOCBASE, 0)
#define HDMI_RX_STOP _IO(HDMI_RX_IOCBASE, 1)
#define HDMI_RX_SET_VIDEO_DATA_PATH _IO(HDMI_RX_IOCBASE, 2)
#define HDMI_RX_SET_AUDIO_DATA_PATH _IO(HDMI_RX_IOCBASE, 3)
#define HDMI_RX_VIDEO_KSHM_ACCESS _IOR(HDMI_RX_IOCBASE, 4, struct kshm_info)
#define HDMI_RX_AUDIO_KSHM_ACCESS _IOR(HDMI_RX_IOCBASE, 5, struct kshm_info)
#define HDMI_RX_SET_VIDEO_ROTATE_MODE _IO(HDMI_RX_IOCBASE, 6)
#define HDMI_RX_SET_VIDEO_STOP_MODE _IO(HDMI_RX_IOCBASE, 7)
#define HDMI_RX_NOTIFY_CONNECT _IO(HDMI_RX_IOCBASE, 8)
#define HDMI_RX_NOTIFY_DISCONNECT _IO(HDMI_RX_IOCBASE, 9)
#define HDMI_RX_GET_VIDEO_INFO _IOR(HDMI_RX_IOCBASE, 10, struct hdmi_rx_video_info)
#define HDMI_RX_VIDEO_BLANK _IO(HDMI_RX_IOCBASE, 11)
#define HDMI_RX_NOTIFY_ERR_INPUT _IO(HDMI_RX_IOCBASE, 12)
#define HDMI_RX_SET_HDCP_KEY _IOW(HDMI_RX_IOCBASE, 13, struct hdmi_rx_hdcp_key)
#define HDMI_RX_SET_VIDEO_MIRROR_MODE _IO(HDMI_RX_IOCBASE, 14)
#define HDMI_RX_SET_EDID _IOW(HDMI_RX_IOCBASE, 15, struct hdmi_rx_edid_data)
#define HDMI_RX_SET_BUF_YUV2RGB_ONOFF _IO(HDMI_RX_IOCBASE, 16)
#define HDMI_RX_SET_VIDEO_ENC_QUALITY _IO(HDMI_RX_IOCBASE, 17)
#define HDMI_RX_PAUSE _IO(HDMI_RX_IOCBASE, 18)
#define HDMI_RX_RESUME _IO(HDMI_RX_IOCBASE, 19)
#define HDMI_RX_SET_ENC_QUANT _IOW(HDMI_RX_IOCBASE, 20, struct jpeg_enc_quant)
#define HDMI_RX_GET_ENC_FRAMERATE _IOR(HDMI_RX_IOCBASE, 22, uint32_t)
#define HDMI_RX_SET_DISPLAY_INFO _IOW(HDMI_RX_IOCBASE, 23, struct hdmi_rx_display_info)
#define HDMI_RX_SET_DISPLAY_RECT _IOW(HDMI_RX_IOCBASE, 24, struct vdec_dis_rect)
#endif
