/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef _HCUAPI_HDMI_SWITCH_MS9601_H_
#define _HCUAPI_HDMI_SWITCH_MS9601_H_
#include <hcuapi/iocbase.h>
typedef enum MS9601_PORT_IDX {
    MS9601_PORT_0 = 0,
    MS9601_PORT_1 = 1,
    MS9601_PORT_2 = 2,
    MS9601_PORT_MAX = 3,
} ms9601_idx_e;
#define MS9601A_SET_CH_SEL _IO(HDMI_SWITCH_MS9601_IOCBASE, 1)
#define MS9601A_SET_CH_AUTO _IO(HDMI_SWITCH_MS9601_IOCBASE, 2)
#endif
