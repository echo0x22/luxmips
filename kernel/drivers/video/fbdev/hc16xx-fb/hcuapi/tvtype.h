/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef _TVTYPE_H_
#define _TVTYPE_H_
typedef enum TVTYPE {
    TV_PAL = 0,
    TV_NTSC = 1,
    TV_PAL_M = 2,
    TV_PAL_N = 3,
    TV_PAL_60 = 4,
    TV_NTSC_443 = 5,
    TV_LINE_720_25 = 6,
    TV_LINE_720_30 = 7,
    TV_LINE_1080_25 = 8,
    TV_LINE_1080_30 = 9,
    TV_LINE_1080_50 = 10,
    TV_LINE_1080_60 = 11,
    TV_LINE_1080_24 = 12,
    TV_PAL_NC = 13,
    TV_LINE_640X480_50 = 14,
    TV_LINE_800X480_60 = 15,
    TV_LINE_1024X768_60 = 16,
    TV_LINE_1360X768_60 = 17,
    TV_LINE_1280X960_60 = 18,
    TV_LINE_1280X1024_60 = 19,
    TV_LINE_1024X768_50 = 20,
    TV_LINE_1080_55 = 21,
    TV_LINE_768X1024_60 = 22,
    TV_LINE_4096X2160_30 = 23,
    TV_LINE_3840X2160_30 = 24,
} tvtype_e;
typedef enum TVSYS {
    TVSYS_INVALID = 0,
    TVSYS_480I = 1,
    TVSYS_480P = 2,
    TVSYS_576I = 3,
    TVSYS_576P = 4,
    TVSYS_720P_50 = 5,
    TVSYS_720P_60 = 6,
    TVSYS_1080I_25 = 7,
    TVSYS_1080I_30 = 8,
    TVSYS_1080P_24 = 9,
    TVSYS_1080P_25 = 10,
    TVSYS_1080P_30 = 11,
    TVSYS_1080P_50 = 12,
    TVSYS_1080P_60 = 13,
    TVSYS_3840X2160P_30 = 14,
    TVSYS_4096X2160P_30 = 15,
} tvsys_e;
#endif
