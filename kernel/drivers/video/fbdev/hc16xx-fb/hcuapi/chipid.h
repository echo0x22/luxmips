/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef _HCUAPI_CHIPID_H_
#define _HCUAPI_CHIPID_H_
typedef enum HC_CHIPID {
    HICHIP_A3000 = 10,
    HICHIP_A3100 = 11,
    HICHIP_A3200 = 12,
    HICHIP_A3300 = 13,
    HICHIP_A5000 = 14,
    HICHIP_A5100 = 15,
    HICHIP_A5200 = 16,
    HICHIP_B3100 = 100,
    HICHIP_B3200 = 101,
    HICHIP_B3120 = 102,
    HICHIP_C3000 = 200,
    HICHIP_C3100 = 201,
    HICHIP_C5000 = 202,
    HICHIP_C5200 = 203,
    HICHIP_C3200 = 204,
    HICHIP_D3000 = 300,
    HICHIP_D3100 = 301,
    HICHIP_D3200 = 302,
    HICHIP_D5000 = 303,
    HICHIP_D5200 = 304,
    HICHIP_D3101 = 305,
    HICHIP_D3201 = 306,
    HICHIP_E3000 = 400,
    HICHIP_E3100 = 401,
    HICHIP_INVAIL_ID = 402,
} hc_chipid_e;
#endif
