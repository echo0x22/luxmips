/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef _HCUAPI_AVSYNC_H_
#define _HCUAPI_AVSYNC_H_
#include <hcuapi/iocbase.h>
#ifndef __KERNEL__
#include <stdint.h>
#endif
enum AVSYNC_TYPE {
    AVSYNC_TYPE_FREERUN = 0,
    AVSYNC_TYPE_SYNCSTC = 1,
    AVSYNC_TYPE_UPDATESTC = 2,
    AVSYNC_TYPE_SYNCSTC_NODROP = 3,
    AVSYNC_TYPE_SYNCSTC_FF_WHEN_LAGGING = 4,
};
enum AVSYNC_STCID {
    AVSYNC_STCID_0 = 0,
    AVSYNC_STCID_1 = 1,
};
enum AVSYNC_STATUS {
    AVSYNC_NORMAL = 0,
    AVSYNC_DROP = 1,
    AVSYNC_HOLD = 2,
    AVSYNC_INVALID = 3,
};
uint32_t avsync_get_stc_tick(enum AVSYNC_STCID);
uint32_t avsync_get_stc_ms(enum AVSYNC_STCID);
void avsync_set_stc_tick(enum AVSYNC_STCID, uint32_t);
void avsync_set_stc_ms(enum AVSYNC_STCID, uint32_t);
void avsync_set_stc_divisor(enum AVSYNC_STCID, uint16_t);
uint32_t avsync_ms_to_stc_tick(enum AVSYNC_STCID, uint32_t);
uint32_t avsync_stc_tick_to_ms(enum AVSYNC_STCID, uint32_t);
void avsync_audio_update_stc(enum AVSYNC_STCID, uint32_t);
void avsync_video_update_stc(enum AVSYNC_STCID, uint32_t);
enum AVSYNC_STATUS avsync_audio_sync_check(enum AVSYNC_STCID, uint32_t);
uint32_t avsync_get_video_delay_ms(enum AVSYNC_STCID);
void avsync_set_video_delay_ms(enum AVSYNC_STCID, uint32_t);
void avsync_pause_stc(enum AVSYNC_STCID, int);
#define AVSYNC_GET_STC _IOR(AVSYNC_IOCBASE, 0, uint32_t)
#define AVSYNC_GET_STC_MS _IOR(AVSYNC_IOCBASE, 1, uint32_t)
#define AVSYNC_SET_STC _IO(AVSYNC_IOCBASE, 2)
#define AVSYNC_SET_STC_MS _IO(AVSYNC_IOCBASE, 3)
#define AVSYNC_SET_AUD_UPDATE_THRESH _IO(AVSYNC_IOCBASE, 4)
#define AVSYNC_SET_AUD_UPDATE_DELAY_THRESH _IO(AVSYNC_IOCBASE, 5)
#define AVSYNC_SET_AUD_SYNC_THRESH _IO(AVSYNC_IOCBASE, 6)
#define AVSYNC_SET_AUD_SYNC_STC_VALID_THRESH _IO(AVSYNC_IOCBASE, 7)
#define AVSYNC_SET_AUD_SYNC_DELAY_THRESH _IO(AVSYNC_IOCBASE, 8)
#define AVSYNC_ENABLE_AUD_HOLD _IO(AVSYNC_IOCBASE, 9)
#define AVSYNC_SET_VID_UPDATE_THRESH _IO(AVSYNC_IOCBASE, 10)
#define AVSYNC_GET_AUD_SYNC_THRESH _IOR(AVSYNC_IOCBASE, 11, uint32_t)
#define AVSYNC_PAUSE_STC _IO(AVSYNC_IOCBASE, 12)
#define AVSYNC_SET_STC_RATE _IOW(AVSYNC_IOCBASE, 13, float)
#define AVSYNC_GET_STC_RATE _IOR(AVSYNC_IOCBASE, 14, float)
#define AVSYNC_SET_VIDEO_DELAY_MS _IO(AVSYNC_IOCBASE, 15)
#define AVSYNC_GET_VIDEO_DELAY_MS _IOR(AVSYNC_IOCBASE, 16, uint32_t)
#endif
