/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef _HCUAPI_HCFB_H_
#define _HCUAPI_HCFB_H_
#include <hcuapi/iocbase.h>
#define HCFB_MAX_LAYER_NUM 2
#define HCFBIOSET_SCALE _IOW(HCFB_IOCBASE, 0, hcfb_scale_t)
#define HCFBIOSET_ENHANCE _IOW(HCFB_IOCBASE, 1, hcfb_enhance_t)
#define HCFBIOGET_ENHANCE _IOR(HCFB_IOCBASE, 2, hcfb_enhance_t)
#define HCFBIOSET_ENHANCE_COEF _IOW(HCFB_IOCBASE, 3, int[13])
#define HCFBIOSET_MMAP_CACHE _IO(HCFB_IOCBASE, 4)
#define HCFBIOSET_SET_LEFTTOP_POS _IOW(HCFB_IOCBASE, 5, hcfb_lefttop_pos_t)
#define HCFBIOGET_SCALE_ONOFF _IOR(HCFB_IOCBASE, 6, unsigned long)
typedef enum HCFB_COLOR_FMT {
    HCFB_FMT_RGB888 = 0,
    HCFB_FMT_ARGB8888 = 1,
    HCFB_FMT_RGB444 = 2,
    HCFB_FMT_ARGB4444 = 3,
    HCFB_FMT_RGB555 = 4,
    HCFB_FMT_ARGB1555 = 5,
    HCFB_FMT_RGB565 = 6,
    HCFB_FMT_RESERVED0 = 7,
    HCFB_FMT_CLUT2 = 8,
    HCFB_FMT_RESERVED1 = 9,
    HCFB_FMT_CLUT4 = 10,
    HCFB_FMT_ACLUT44 = 11,
    HCFB_FMT_CLUT8 = 12,
    HCFB_FMT_RESERVED2 = 13,
    HCFB_FMT_ACLUT88 = 14,
    HCFB_FMT_RESERVED3 = 15,
    HCFB_FMT_YCbCr444 = 16,
    HCFB_FMT_YCbCr422 = 17,
    HCFB_FMT_YCbCr420 = 18,
    HCFB_FMT_AYCbCr8888 = 19,
    HCFB_FMT_MASK_A1 = 28,
    HCFB_FMT_MASK_A8 = 29,
    HCFB_FMT_MAX_VALUE = 30,
} hcfb_color_fmt_e;
typedef enum HCFB_PALETTE_TYPE {
    HCFB_PALETTE_RGB = 0,
    HCFB_PALETTE_YCBCR = 1,
} hcfb_palette_type_e;
typedef enum hcfb_rgb_order {
    HCFB_RGB_ORDER_ARGB = 0,
    HCFB_RGB_ORDER_ABGR = 1,
    HCFB_RGB_ORDER_RGBA = 2,
    HCFB_RGB_ORDER_BGRA = 3,
    HCFB_RGB_ORDER_AYCbCr = 0,
    HCFB_RGB_ORDER_ACrCbY = 1,
    HCFB_RGB_ORDER_YCbCrA = 2,
    HCFB_RGB_ORDER_CrCbYA = 3,
} hcfb_rgb_order_e;
typedef enum HCFB_ALPHA_RANGE {
    HCFB_ALPHA_RANGE_255 = 0,
    HCFB_ALPHA_RANGE_127 = 1,
    HCFB_ALPHA_RANGE_15 = 2,
} hcfb_alpha_range_e;
typedef enum HCFB_ALPHA_POLARITY {
    HCFB_ALPHA_POLARITY_0 = 0,
    HCFB_ALPHA_POLARITY_1 = 1,
} hcfb_alpha_polarity_e;
typedef enum HCFB_ENHANCE_CSCMODE {
    HCFB_ENHANCE_CSCMODE_BT601 = 0,
    HCFB_ENHANCE_CSCMODE_BT709 = 1,
} hcfb_enhance_cscmode_e;
typedef enum HCFB_MMAP_CACHE {
    HCFB_MMAP_NO_CACHE = 0,
    HCFB_MMAP_CACHE = 1,
} hcfb_mmap_cache_e;
typedef struct hcfb_scale
{
  uint16_t h_div;
  uint16_t v_div;
  uint16_t h_mul;
  uint16_t v_mul;
} hcfb_scale_t;
typedef struct hcfb_enhance
{
  int brightness;
  int contrast;
  int saturation;
  int hue;
  int sharpness;
  hcfb_enhance_cscmode_e cscmode;
} hcfb_enhance_t;
typedef struct hcfb_palette
{
  uint8_t palette_type;
  uint8_t rgb_order;
  uint8_t alpha_range;
  uint8_t alpha_polarity;
  uint16_t ncolors;
  uint8_t *palette;
} hcfb_palette_t;
typedef struct hcfb_lefttop_pos
{
  uint16_t left;
  uint16_t top;
} hcfb_lefttop_pos_t;
#endif
