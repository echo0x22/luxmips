/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef _VID_MP_H_
#define _VID_MP_H_
#ifndef __KERNEL__
#include <stdint.h>
#endif
#include <stdbool.h>
typedef struct av_area
{
  uint16_t x;
  uint16_t y;
  uint16_t w;
  uint16_t h;
} av_area_t;
typedef enum IMG_SHOW_MODE {
    IMG_SHOW_NULL = 0,
    IMG_SHOW_NORMAL = 1,
    IMG_SHOW_SHUTTERS = 2,
    IMG_SHOW_BRUSH = 3,
    IMG_SHOW_SLIDE = 4,
    IMG_SHOW_RANDOM = 5,
    IMG_SHOW_FADE = 6,
    IMG_SHOW_SLIDE2 = 7,
    IMG_SHOW_MODE_MAX = 8,
} img_show_mode_e;
typedef struct img_show_shutters
{
  uint8_t direction;
  uint8_t type;
  uint16_t time;
} img_show_shutters_t;
typedef struct img_show_shutters *pimg_show_shutters;
typedef struct img_show_brush
{
  uint8_t direction;
  uint8_t type;
  uint16_t time;
} img_show_brush_t;
typedef struct img_show_brush *pimg_show_brush;
typedef struct img_show_slide
{
  uint8_t direction;
  uint8_t type;
  uint16_t time;
} img_show_slide_t;
typedef struct img_show_slide *pimg_show_slide;
typedef struct img_show_random
{
  uint8_t type;
  uint16_t time;
} img_show_random_t;
typedef struct img_show_random *pimg_show_random;
typedef struct img_show_fade
{
  uint8_t type;
  uint16_t time;
} img_show_fade_t;
typedef struct img_show_fade *pimg_show_fade;
typedef union 
{
  img_show_shutters_t shuttles_param;
  img_show_brush_t brush_param;
  img_show_slide_t slide_param;
  img_show_random_t random_param;
  img_show_fade_t fade_param;
} mode_param_t;
typedef struct image_effect
{
  img_show_mode_e mode;
  mode_param_t mode_param;
} image_effect_t;
typedef enum IMG_DIS_MODE {
    IMG_DIS_FULLSCREEN = 1,
    IMG_DIS_REALSIZE = 2,
    IMG_DIS_THUMBNAIL = 3,
    IMG_DIS_AUTO = 4,
    IMG_DIS_CUSTON_SIZE = 5,
    IMG_DIS_MULTI_PIC = 6,
    IMG_DIS_SCALE = 7,
    IMG_DIS_CROP = 8,
} img_dis_mode_e;
typedef enum ROTATE_TYPE {
    ROTATE_TYPE_0 = 0,
    ROTATE_TYPE_90 = 1,
    ROTATE_TYPE_180 = 2,
    ROTATE_TYPE_270 = 3,
} rotate_type_e;
typedef enum MIRROR_TYPE {
    MIRROR_TYPE_NONE = 0,
    MIRROR_TYPE_LEFTRIGHT = 1,
    MIRROR_TYPE_UPDOWN = 2,
} mirror_type_e;
typedef enum JPG_SCAN_TYPE {
    YUV444_YH1V1 = 0,
    YUV422_YH2V1 = 1,
    YUV420_YH1V2 = 2,
    YUV420_YH2V2 = 3,
    YUV411_YH4V1 = 4,
} jpg_scan_type_e;
typedef enum VIDDEC_SCALE_FACTOR {
    VIDDEC_SCACLE_OFF = 0,
    VIDDEC_SCACLE_1_2 = 1,
    VIDDEC_SCACLE_1_4 = 2,
    VIDDEC_SCACLE_1_8 = 3,
} viddec_scale_factor_e;
typedef enum IMG_TRANSCODE_MODE {
    IMG_TRANSCODE_MODE_FIT = 0,
    IMG_TRANSCODE_MODE_CENTER = 1,
} img_transcode_mode_e;
typedef enum IMG_TRANSCODE_FORMAT {
    IMG_TRANSCODE_JPG = 0,
    IMG_TRANSCODE_BGRA = 1,
    IMG_TRANSCODE_YUV420P = 2,
    IMG_TRANSCODE_YUV_Y_ONLY = 3,
} img_transcode_format_e;
struct video_transcode_config
{
  bool b_enable;
  bool b_show;
  bool b_scale;
  bool b_capture_one;
  viddec_scale_factor_e scale_factor;
  int16_t transcode_width;
  int16_t transcode_height;
  img_transcode_mode_e transcode_mode;
  img_transcode_format_e transcode_format;
};
typedef enum COMBINE_REGION {
    E_COMBINE_REGION_1 = 0,
    E_COMBINE_REGION_2 = 1,
    E_COMBINE_REGION_3 = 2,
    E_COMBINE_REGION_4 = 3,
    E_COMBINE_REGION_ALL = 4,
} combine_region_e;
typedef enum COMBINE_REGION_STATUS {
    REGION_STATUS_UNFREEZE = 0,
    REGION_STATUS_FREEZE = 1,
} combine_region_status_e;
typedef struct combine_region_freeze_cfg
{
  combine_region_e region;
  combine_region_status_e status;
} combine_region_freeze_cfg_t;
struct video_config
{
  uint32_t codec_id;
  uint32_t codec_tag;
  int8_t independent_url;
  int8_t combine_enable;
  int8_t sync_mode;
  int8_t decode_mode;
  int8_t decoder_flag;
  int8_t rotate_by_cfg;
  int8_t rotate_enable;
  int8_t preview;
  int8_t b_aux_layer;
  int8_t extradata_mode;
  uint32_t frame_rate;
  int32_t pic_width;
  int32_t pic_height;
  int32_t pixel_aspect_x;
  int32_t pixel_aspect_y;
  unsigned char extra_data[512];
  void *extradata;
  int extradata_size;
  int codec_frame_size;
  struct av_area src_area;
  struct av_area dst_area;
  image_effect_t img_effect;
  int quick_mode;
  img_dis_mode_e img_dis_mode;
  mirror_type_e mirror_type;
  rotate_type_e rotate_type;
  int bit_rate;
  int kshm_size;
  struct video_transcode_config transcode_config;
  int buffering_start;
  int buffering_end;
  jpg_scan_type_e scan_type;
} __attribute__((aligned(4)));
struct vdec_decore_status
{
  uint32_t decode_status;
  uint32_t pic_width;
  uint32_t pic_height;
  uint32_t sar_width;
  uint32_t sar_height;
  uint32_t frame_rate;
  int32_t interlaced_frame;
  int32_t top_field_first;
  int32_t first_header_got;
  int32_t first_pic_showed;
  uint32_t frames_decoded;
  uint32_t frames_displayed;
  int64_t frame_last_pts;
  uint32_t buffer_size;
  uint32_t buffer_used;
  uint32_t decode_error;
  uint32_t decoder_feature;
  uint32_t under_run_cnt;
  uint32_t output_mode;
  int32_t first_pic_decoded;
  uint32_t frame_angle;
  int64_t first_i_frame_pts;
  uint8_t layer;
  uint8_t get_pkt_eos;
};
#endif
