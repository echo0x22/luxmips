/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef _HCUAPI_JPEG_ENC_H_
#define _HCUAPI_JPEG_ENC_H_
typedef struct jpeg_enc_quant
{
  uint8_t dec_quant_y[64];
  uint8_t dec_quant_c[64];
  uint16_t enc_quant_y[64];
  uint16_t enc_quant_c[64];
} jpeg_enc_quant_t;
typedef enum JPEG_ENC_QUALITY_TYPE {
    JPEG_ENC_QUALITY_TYPE_NORMAL = 0,
    JPEG_ENC_QUALITY_TYPE_LOW_BITRATE = 1,
    JPEG_ENC_QUALITY_TYPE_HIGH_QUALITY = 2,
    JPEG_ENC_QUALITY_TYPE_ULTRA_HIGH_QUALITY = 3,
    JPEG_ENC_QUALITY_TYPE_USER_DEFINE = 4,
    JPEG_ENC_QUALITY_TYPE_NUM = 5,
} jpeg_enc_quality_type_e;
#endif
