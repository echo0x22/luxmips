/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef _HCUAPI_VIDSINK_H_
#define _HCUAPI_VIDSINK_H_
#include <hcuapi/iocbase.h>
#include <hcuapi/pixfmt.h>
#include <hcuapi/vidmp.h>
struct vframe_info
{
  enum FFPixelFormat pixfmt;
  int16_t width;
  int16_t height;
  int16_t src_width;
  int16_t src_height;
  uint8_t *pixels[4];
  int pitch[4];
  enum IMG_DIS_MODE mode;
  enum ROTATE_TYPE angle;
  enum MIRROR_TYPE mirror;
  image_effect_t img_effect;
  struct av_area src_area;
  struct av_area dst_area;
  bool preview_enable;
  bool bg_disable;
  struct video_transcode_config transcode_config;
};
#define VIDSINK_DISPLAY_FRAME _IOW(VIDSINK_IOCBASE, 0, struct vframe_info)
#define VIDSINK_ENABLE_IMG_EFFECT _IO(VIDSINK_IOCBASE, 1)
#define VIDSINK_DISABLE_IMG_EFFECT _IO(VIDSINK_IOCBASE, 2)
#define VIDSINK_CHECK_EOS _IOR(VIDSINK_IOCBASE, 3, int)
#endif
