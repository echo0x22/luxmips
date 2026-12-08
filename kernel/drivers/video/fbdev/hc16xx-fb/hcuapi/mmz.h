/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef _HCUAPI_MMZ_H_
#define _HCUAPI_MMZ_H_
#include <hcuapi/iocbase.h>
struct mmz_blk
{
  int id;
  size_t alignment;
  int size;
  uint32_t addr;
};
#define MMZ_TOTAL _IOWR(MMZ_IOCBASE, 0, struct mmz_blk)
#define MMZ_MEMALIGN _IOWR(MMZ_IOCBASE, 1, struct mmz_blk)
#define MMZ_FREE _IOWR(MMZ_IOCBASE, 2, struct mmz_blk)
#define MMZ_FLUSH_CACHE _IOWR(MMZ_IOCBASE, 3, struct mmz_blk)
size_t mmz_total(int);
void mmz_free(int, void *);
void *mmz_memalign(int, size_t, size_t);
#ifdef __HCRTOS__
void *mmz_malloc(int, size_t);
void *mmz_zalloc(int, size_t);
void *mmz_calloc(int, size_t, size_t);
void *mmz_realloc(int, void *, size_t);
int mmz_create(void *, size_t);
int mmz_delete(int);
int mmz_name2id(const char *);
#endif
#endif
