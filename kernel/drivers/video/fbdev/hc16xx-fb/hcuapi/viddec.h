/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef _HCUAPI_VIDDEC_H_
#define _HCUAPI_VIDDEC_H_
#include <hcuapi/vidmp.h>
#include <hcuapi/iocbase.h>
#define VIDDEC_DEVICE_NAME "viddec"
enum vdec_work_mode {
    VDEC_WORK_MODE_NORMAL = 0,
    VDEC_WORK_MODE_VOL = 1,
    VDEC_WORK_MODE_HEADER = 2,
    VDEC_WORK_MODE_SKIP_B_FRAME = 3,
    VDEC_WORK_MODE_SKIP_B_P_FRAME = 4,
    VDEC_WORK_MODE_KSHM = 5,
    VDEC_WORK_MODE_LAST = 6,
};
enum vdec_decoding_mode {
    VIDDEC_DECODE_NORMAL = 0,
    VIDDEC_DECODE_I_FRAME = 1,
    VIDDEC_CAPTURE_THUMBNAIL = 2,
};
typedef struct vdec_rls_param
{
  bool closevp;
  bool fillblack;
} vdec_rls_param_t;
typedef struct vdec_dis_rect
{
  struct av_area src_rect;
  struct av_area dst_rect;
} vdec_dis_rect_t;
typedef struct vdec_transcode_data_info
{
  int width;
  int height;
  img_transcode_format_e data_format;
} vdec_transcode_data_info_t;
typedef struct vdec_avsync_threshold
{
  int hold_threshold;
  int drop_threshold;
  int hold2free_threshold;
  int drop2free_threshold;
} vdec_avsync_threshold_t;
#define VIDDEC_INIT _IOW(VIDEO_IOCBASE, 0, struct video_config)
#define VIDDEC_RLS _IOW(VIDEO_IOCBASE, 1, struct vdec_rls_param)
#define VIDDEC_PAUSE _IO(VIDEO_IOCBASE, 2)
#define VIDDEC_START _IO(VIDEO_IOCBASE, 3)
#define VIDDEC_FLUSH _IOW(VIDEO_IOCBASE, 4, float)
#define VIDDEC_CHECK_EOS _IOR(VIDEO_IOCBASE, 5, int)
#define VIDDEC_SET_STC _IO(VIDEO_IOCBASE, 6)
#define VIDDEC_SET_ROTATE_MODE _IO(VIDEO_IOCBASE, 7)
#define VIDDEC_SET_MIRROR_MODE _IO(VIDEO_IOCBASE, 8)
#define VIDDEC_GET_CUR_TIME _IOR(VIDEO_IOCBASE, 50, int64_t)
#define VIDDEC_GET_STATUS _IOR(VIDEO_IOCBASE, 51, struct vdec_decore_status)
#define VIDDEC_GET_TRANSCODE_INFO _IOR(VIDEO_IOCBASE, 52, struct vdec_transcode_data_info)
#define VIDDEC_SET_DISPLAY_RECT _IOW(VIDEO_IOCBASE, 100, struct vdec_dis_rect)
#define VIDDEC_START_CAPTURE_ONE_FRAME _IO(VIDEO_IOCBASE, 101)
#define VIDDEC_STOP_CAPTURE_ONE_FRAME _IO(VIDEO_IOCBASE, 102)
#define VIDDEC_SET_COMBINED_REGION_FREEZE _IOW(VIDEO_IOCBASE, 103, struct combine_region_freeze_cfg)
#define VIDDEC_NOTIFY_UNDERRUN _IO(VIDEO_IOCBASE, 104)
#define VIDDEC_SET_FRAMERATE _IO(VIDEO_IOCBASE, 105)
#define VIDDEC_SET_SHOW_MASAIC_ON_ERR _IO(VIDEO_IOCBASE, 106)
#define VIDDEC_SET_AVSYNC_THRESHOLD _IOW(VIDEO_IOCBASE, 107, struct vdec_avsync_threshold)
#define VIDDEC_GET_AVSYNC_THRESHOLD _IOR(VIDEO_IOCBASE, 108, struct vdec_avsync_threshold)
#define VIDDEC_SET_SYNC_MODE _IO(VIDEO_IOCBASE, 109)
#endif
