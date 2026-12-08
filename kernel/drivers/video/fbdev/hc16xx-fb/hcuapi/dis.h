/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef _HCUAPI_DIS_H_
#define _HCUAPI_DIS_H_
#include <hcuapi/iocbase.h>
#include <hcuapi/tvtype.h>
#include <hcuapi/pixfmt.h>
#include <hcuapi/vidmp.h>
#ifndef __KERNEL__
#include <stdint.h>
#include <stdbool.h>
#endif
typedef enum DIS_TYPE {
    DIS_TYPE_SD = 0,
    DIS_TYPE_HD = 1,
    DIS_TYPE_UHD = 2,
} dis_type_e;
typedef enum DIS_PLAYMODE {
    DIS_NORMAL_PLAY = 0,
    DIS_NORMAL_2_ABNORMAL = 1,
    DIS_ABNORMAL_2_NORMAL = 2,
} dis_playmode_e;
typedef struct dis_area
{
  uint16_t x;
  uint16_t y;
  uint16_t w;
  uint16_t h;
} dis_area_t;
typedef enum DIS_LAYER {
    DIS_LAYER_MAIN = 1,
    DIS_LAYER_AUXP = 16,
    DIS_LAYER_GMAS = 17,
    DIS_LAYER_GMAF = 18,
} dis_layer_e;
struct dis_src_dst_rect
{
  struct dis_area src_rect;
  struct dis_area dst_rect;
};
typedef struct dis_layer_blend_order
{
  enum DIS_TYPE distype;
  int main_layer;
  int auxp_layer;
  int gmas_layer;
  int gmaf_layer;
} dis_layer_blend_order_t;
typedef enum DIS_TV_MODE {
    DIS_TV_4_3 = 0,
    DIS_TV_16_9 = 1,
    DIS_TV_AUTO = 2,
} dis_tv_mode_e;
typedef enum DIS_RGB_CLOCK {
    DIS_RGB_CLOCK_27M = 1,
    DIS_RGB_CLOCK_33M = 2,
    DIS_RGB_CLOCK_49M = 3,
    DIS_RGB_CLOCK_66M = 4,
    DIS_RGB_CLOCK_74M = 5,
    DIS_RGB_CLOCK_85M = 6,
    DIS_RGB_CLOCK_108M = 7,
    DIS_RGB_CLOCK_6_6M = 8,
    DIS_RGB_CLOCK_9M = 9,
    DIS_RGB_CLOCK_39_6M = 10,
    DIS_RGB_CLOCK_74_25M = 11,
    DIS_RGB_CLOCK_148_5M = 12,
    DIS_RGB_CLOCK_54M = 13,
    DIS_RGB_CLOCK_132M = 14,
} dis_rgb_clock_e;
typedef enum DIS_MODE {
    DIS_PANSCAN = 0,
    DIS_PANSCAN_NOLINEAR = 1,
    DIS_LETTERBOX = 2,
    DIS_PILLBOX = 3,
    DIS_VERTICALCUT = 4,
    DIS_NORMAL_SCALE = 5,
    DIS_LETTERBOX149 = 6,
    DIS_AFDZOOM = 7,
    DIS_PANSCAN43ON169 = 8,
    DIS_COMBINED_SCALE = 9,
    DIS_VERTICALCUT_149 = 10,
    DIS_POINT2POINT = 11,
} dis_mode_e;
typedef enum DIS_SCALE_ACTIVE_MODE {
    DIS_SCALE_ACTIVE_IMMEDIATELY = 0,
    DIS_SCALE_ACTIVE_NEXTFRAME = 1,
} dis_scale_avtive_mode_e;
typedef struct dis_tvsys
{
  enum DIS_TYPE distype;
  enum DIS_LAYER layer;
  enum TVTYPE tvtype;
  bool progressive;
} dis_tvsys_t;
typedef struct dis_zoom
{
  enum DIS_TYPE distype;
  enum DIS_LAYER layer;
  struct dis_area src_area;
  struct dis_area dst_area;
  enum DIS_SCALE_ACTIVE_MODE active_mode;
} dis_zoom_t;
typedef struct dis_aspect_mode
{
  enum DIS_TYPE distype;
  enum DIS_TV_MODE tv_mode;
  enum DIS_MODE dis_mode;
  enum DIS_SCALE_ACTIVE_MODE active_mode;
} dis_aspect_mode_t;
typedef struct dis_win_onoff
{
  enum DIS_TYPE distype;
  enum DIS_LAYER layer;
  bool on;
} dis_win_onoff_t;
typedef enum DIS_VIDEO_ENHANCE {
    DIS_VIDEO_ENHANCE_BRIGHTNESS = 1,
    DIS_VIDEO_ENHANCE_CONTRAST = 2,
    DIS_VIDEO_ENHANCE_SATURATION = 4,
    DIS_VIDEO_ENHANCE_SHARPNESS = 8,
    DIS_VIDEO_ENHANCE_HUE = 16,
    DIS_VIDEO_ENHANCE_GAIN_R = 32,
    DIS_VIDEO_ENHANCE_GAIN_G = 64,
    DIS_VIDEO_ENHANCE_GAIN_B = 128,
    DIS_VIDEO_ENHANCE_CONT_PIVOT = 256,
    DIS_VIDEO_ENHANCE_CH_PIVOT_R = 512,
    DIS_VIDEO_ENHANCE_CH_PIVOT_G = 1024,
    DIS_VIDEO_ENHANCE_CH_PIVOT_B = 2048,
    DIS_VIDEO_ENHANCE_CH_BLK_LVL_R = 4096,
    DIS_VIDEO_ENHANCE_CH_BLK_LVL_G = 8192,
    DIS_VIDEO_ENHANCE_CH_BLK_LVL_B = 16384,
    DIS_VIDEO_EHNANCE_FACTORY = 32768,
} dis_video_enhance_e;
typedef struct video_enhance_param
{
  uint16_t enhance_type;
  uint16_t grade;
  bool enable;
} video_enhance_param_t;
typedef struct dis_video_enhance
{
  enum DIS_TYPE distype;
  struct video_enhance_param enhance;
} dis_video_enhance_t;
typedef struct dis_hdmi_output_pix_fmt
{
  enum DIS_TYPE distype;
  enum HC_PIXELFORMAT pixfmt;
} dis_hdmi_output_pix_fmt_t;
typedef enum DIS_PIC_LAYER {
    DIS_PIC_LAYER_MAIN = 0,
    DIS_PIC_LAYER_CURRENT = 1,
    DIS_PIC_LAYER_AUX = 2,
} DIS_PIC_LAYER_e;
typedef struct display_info
{
  uint8_t de_index;
  enum DIS_PIC_LAYER layer;
  uint32_t mf_buf;
  uint32_t mf_buf_size;
  uint32_t y_buf;
  uint32_t y_buf_size;
  uint32_t c_buf;
  uint32_t c_buf_size;
  uint32_t pic_height;
  uint32_t pic_width;
  uint8_t de_map_mode;
  uint8_t status;
  uint8_t sample_format;
  uint8_t rotate_mode;
  struct dis_area pic_dis_area;
} display_info_t;
typedef struct dis_display_info
{
  enum DIS_TYPE distype;
  struct display_info info;
} dis_display_info_t;
typedef struct dis_screen_info
{
  enum DIS_TYPE distype;
  struct dis_area area;
} dis_screen_info_t;
typedef struct dis_rotate
{
  enum DIS_TYPE distype;
  enum ROTATE_TYPE angle;
  bool mirror_enable;
  bool enable;
} dis_rotate_t;
typedef struct dis_cutoff
{
  enum DIS_TYPE distype;
  uint32_t cutoff;
} dis_cutoff_t;
typedef struct dis_rgb_timing_param
{
  bool b_enable;
  enum DIS_RGB_CLOCK rgb_clock;
  uint32_t h_total_len;
  uint32_t v_total_len;
  uint32_t h_active_len;
  uint32_t v_active_len;
  uint32_t h_front_len;
  uint32_t h_sync_len;
  uint32_t h_back_len;
  uint32_t v_front_len;
  uint32_t v_sync_len;
  uint32_t v_back_len;
  bool h_sync_level;
  bool v_sync_level;
  uint32_t frame_rate;
  uint32_t h_display_len;
  uint32_t v_display_len;
  bool active_polarity;
  uint32_t dpll_clock_reg_value;
} dis_rgb_timing_param_t;
typedef struct dis_rgb_param
{
  enum DIS_TYPE distype;
  struct dis_rgb_timing_param timing;
} dis_rgb_param_t;
typedef struct dis_win_autoonoff
{
  enum DIS_TYPE distype;
  bool enable;
} dis_win_autoonoff_t;
typedef struct dis_single_output
{
  enum DIS_TYPE distype;
  bool enable;
} dis_single_output_t;
typedef struct dis_ycbcr
{
  uint8_t y;
  uint8_t cb;
  uint8_t cr;
} dis_ycbcr_t;
typedef struct dis_keystone_info
{
  uint8_t enable;
  uint32_t width_up;
  uint32_t width_down;
  uint8_t bg_enable;
  struct dis_ycbcr bg_ycbcr;
  uint32_t height;
} dis_keystone_info_t;
typedef struct dis_keystone_param
{
  enum DIS_TYPE distype;
  struct dis_keystone_info info;
} dis_keystone_param_t;
typedef struct dis_bg_color
{
  enum DIS_TYPE distype;
  struct dis_ycbcr ycbcr;
} dis_bg_color_t;
typedef enum dis_dac_type {
    DIS_DAC_CVBS = 0,
    DIS_DAC_SVIDEO = 1,
    DIS_DAC_YUV = 2,
    DIS_DAC_RGB = 3,
} dis_dac_type_t;
typedef enum DIS_DAC_IDX {
    DIS_DAC_0 = 1,
    DIS_DAC_1 = 2,
    DIS_DAC_2 = 4,
} dis_dac_idx_e;
typedef struct dis_dac_info
{
  bool enable;
  uint8_t progressive;
  union 
  {
    struct 
    {
      enum DIS_DAC_IDX cv;
    } cvbs;
    struct 
    {
      enum DIS_DAC_IDX sv1;
      enum DIS_DAC_IDX sv2;
    } svideo;
    struct 
    {
      enum DIS_DAC_IDX r;
      enum DIS_DAC_IDX g;
      enum DIS_DAC_IDX b;
    } rgb;
    struct 
    {
      enum DIS_DAC_IDX y;
      enum DIS_DAC_IDX u;
      enum DIS_DAC_IDX v;
    } yuv;
  } dacidx;
} dis_dac_info_t;
typedef struct dis_dac_reginfo
{
  enum dis_dac_type type;
  struct dis_dac_info dac;
} dis_dac_reginfo_t;
typedef struct dis_dac_param
{
  enum DIS_TYPE distype;
  struct dis_dac_reginfo info;
} dis_dac_param_t;
typedef struct dis_play_mode
{
  enum DIS_TYPE distype;
  enum DIS_PLAYMODE playmode;
} dis_play_mode_t;
typedef struct dis_miracast_vscreen_detect_param
{
  enum DIS_TYPE distype;
  bool on;
} dis_miracast_vscreen_detect_param_t;
typedef struct dis_suspend_resume
{
  enum DIS_TYPE distype;
} dis_suspend_resume_t;
#define DIS_HIST_VEC_N 5
#define DIS_Q_FROM_FLOAT(sample, frac) ((int32_t)((sample) * (1 << (frac)) + 0.5))
#define DIS_DENH_HIST_VEC_QP 8
#define DIS_DENH_HIST_VEC_FROM_FLOAT(v0, v1, v2, v3, v4) { DIS_Q_FROM_FLOAT(v0, DIS_DENH_HIST_VEC_QP), DIS_Q_FROM_FLOAT(v1, DIS_DENH_HIST_VEC_QP), DIS_Q_FROM_FLOAT(v2, DIS_DENH_HIST_VEC_QP), DIS_Q_FROM_FLOAT(v3, DIS_DENH_HIST_VEC_QP), DIS_Q_FROM_FLOAT(v4, DIS_DENH_HIST_VEC_QP) }
#define DIS_Q8P8_FROM_FLOAT(sample) ((int16_t)((sample) * 256 + 0.5))
#define DIS_DENH_CONTRAST(sample) DIS_Q8P8_FROM_FLOAT(sample)
#define DIS_DENH_CONT_SCALE(sample) DIS_Q8P8_FROM_FLOAT(sample)
typedef struct dis_denh_user_scene
{
  int16_t vec[DIS_HIST_VEC_N];
  int16_t contrast;
  int16_t pivot;
  int16_t blk_level;
  char desc[32];
} dis_denh_user_scene_t;
#define DIS_DENH_MAX_N_SCENES 32
typedef struct dis_dyn_enh_user_scenes
{
  enum DIS_TYPE distype;
  unsigned n_scenes;
  int16_t contrast_scale;
  int16_t hist_bounds[DIS_HIST_VEC_N];
  struct dis_denh_user_scene scenes[DIS_DENH_MAX_N_SCENES];
} dis_dyn_enh_user_scenes_t;
typedef struct dis_dyn_enh_onoff
{
  enum DIS_TYPE distype;
  int onoff;
} dis_dyn_enh_onoff_t;
#ifdef __HCRTOS__
typedef void (*callback_dis_vblank_t)(unsigned long);
typedef struct dis_vblank_cb_param
{
  enum DIS_TYPE distype;
  unsigned long param;
  callback_dis_vblank_t cb;
} dis_vblank_cb_param_t;
#endif
#define DIS_SET_TVSYS _IOW(DIS_IOCBASE, 0, struct dis_tvsys)
#define DIS_GET_TVSYS _IOWR(DIS_IOCBASE, 1, struct dis_tvsys)
#define DIS_SET_ZOOM _IOW(DIS_IOCBASE, 2, struct dis_zoom)
#define DIS_SET_ASPECT_MODE _IOW(DIS_IOCBASE, 3, struct dis_aspect_mode)
#define DIS_SET_WIN_ONOFF _IOW(DIS_IOCBASE, 4, struct dis_win_onoff)
#define DIS_SET_WIN_AUTOONOFF _IOW(DIS_IOCBASE, 5, struct dis_win_autoonoff)
#define DIS_SET_VIDEO_ENHANCE _IOW(DIS_IOCBASE, 6, struct dis_video_enhance)
#define DIS_SET_VIDEO_ENHANCE_ENABLE _IOW(DIS_IOCBASE, 7, struct dis_video_enhance)
#define DIS_SET_HDMI_OUTPUT_PIXFMT _IOW(DIS_IOCBASE, 8, struct dis_hdmi_output_pix_fmt)
#define DIS_SET_LAYER_ORDER _IOW(DIS_IOCBASE, 9, struct dis_layer_blend_order)
#define DIS_GET_DISPLAY_INFO _IOWR(DIS_IOCBASE, 10, struct dis_display_info)
#define DIS_SET_DISPLAY_INFO _IOW(DIS_IOCBASE, 11, struct dis_display_info)
#define DIS_GET_SCREEN_INFO _IOWR(DIS_IOCBASE, 12, struct dis_screen_info)
#define DIS_SET_CUTOFF _IOW(DIS_IOCBASE, 13, struct dis_cutoff)
#define DIS_SET_LCD_PARAM _IOW(DIS_IOCBASE, 14, struct dis_rgb_param)
#define DIS_SET_SINGLE_OUTPUT _IOW(DIS_IOCBASE, 15, struct dis_single_output)
#define DIS_SET_KEYSTONE_PARAM _IOW(DIS_IOCBASE, 16, struct dis_keystone_param)
#define DIS_SET_BG_COLOR _IOW(DIS_IOCBASE, 17, struct dis_bg_color)
#define DIS_REGISTER_DAC _IOW(DIS_IOCBASE, 18, struct dis_dac_param)
#define DIS_UNREGISTER_DAC _IOW(DIS_IOCBASE, 19, struct dis_dac_param)
#define DIS_SET_MIRACAST_VSRCEEN_DETECT _IOW(DIS_IOCBASE, 20, struct dis_miracast_vscreen_detect_param)
#define DIS_GET_MP_AREA_INFO _IOWR(DIS_IOCBASE, 21, struct dis_screen_info)
#define DIS_BACKUP_MP _IO(DIS_IOCBASE, 22)
#define DIS_FREE_BACKUP_MP _IO(DIS_IOCBASE, 23)
#define DIS_PLAYMODE_CHANGE _IOW(DIS_IOCBASE, 24, struct dis_play_mode)
#define DIS_SET_ROTATE _IOW(DIS_IOCBASE, 25, struct dis_rotate)
#define DIS_GET_MIRACAST_PICTURE_ARER _IOWR(DIS_IOCBASE, 26, struct dis_screen_info)
#define DIS_SET_SUSPEND _IOW(DIS_IOCBASE, 27, struct dis_suspend_resume)
#define DIS_SET_RESUME _IOW(DIS_IOCBASE, 28, struct dis_suspend_resume)
#define DIS_GET_KEYSTONE_PARAM _IOWR(DIS_IOCBASE, 29, struct dis_keystone_param)
#define DIS_DENH_SET_USER_SCENES _IOW(DIS_IOCBASE, 30, struct dis_dyn_enh_user_scenes)
#define DIS_DENH_RESTART _IO(DIS_IOCBASE, 31)
#define DIS_DENH_SET_ONOFF _IOW(DIS_IOCBASE, 32, struct dis_dyn_enh_onoff)
#define DIS_DENH_GET_ONOFF _IOR(DIS_IOCBASE, 33, struct dis_dyn_enh_onoff)
#ifdef __HCRTOS__
#define DIS_SET_VBLANK_CB _IOW(DIS_IOCBASE, 34, struct dis_vblank_cb_param)
#endif
#define DIS_BACKUP_AUXP _IO(DIS_IOCBASE, 35)
#define DIS_FREE_BACKUP_AUXP _IO(DIS_IOCBASE, 36)
#define DIS_NOTIFY_VBLANK _IO(DIS_IOCBASE, 50)
#define DIS_NOTIFY_MIRACAST_VSRCEEN _IO(DIS_IOCBASE, 51)
#define DIS_DISPLAY_INFO_STATUS_NOTIMPLEMENTED 0
#define DIS_DISPLAY_INFO_STATUS_FAIL 1
#define DIS_DISPLAY_INFO_STATUS_SUCCESS 2
#endif
