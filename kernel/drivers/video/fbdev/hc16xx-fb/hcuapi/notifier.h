/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef _HCUAPI_NOTIFIER_H_
#define _HCUAPI_NOTIFIER_H_
typedef void (*worker_t)(void *);
typedef void (*worker2_t)(void *, unsigned long);
int work_notifier_setup_proxy(unsigned int, worker2_t, void *, void *);
int work_notifier_oneshot_setup_proxy(unsigned int, worker2_t, void *, void *);
int work_notifier_teardown(int);
#endif
