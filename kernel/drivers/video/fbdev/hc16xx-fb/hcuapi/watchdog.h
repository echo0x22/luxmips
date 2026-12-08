/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef _HCUAPI_WATCHDOG_H_
#define _HCUAPI_WATCHDOG_H_
#ifdef __cplusplus
extern "C" {
#endif
#include <hcuapi/iocbase.h>
#ifndef __KERNEL__
#include <stdint.h>
#endif
#define WDIOC_START _IO(WATCHDOG_IOCBASE, 0)
#define WDIOC_STOP _IO(WATCHDOG_IOCBASE, 1)
#define WDIOC_KEEPALIVE _IO(WATCHDOG_IOCBASE, 2)
#define WDIOC_SETMODE _IO(WATCHDOG_IOCBASE, 3)
#define WDIOC_SETTIMEOUT _IO(WATCHDOG_IOCBASE, 4)
#define WDIOC_GETTIMEOUT _IOR(WATCHDOG_IOCBASE, 5, unsigned int)
#define WDIOC_GETTIMELEFT _IOR(WATCHDOG_IOCBASE, 6, unsigned int)
#define WDIOC_NOTIFY_TIMEOUT _IO(WATCHDOG_IOCBASE, 7)
#define WDT_MODE_WATCHDOG 1
#define WDT_MODE_TIMER 2
#ifdef __cplusplus
}
#endif
#endif
