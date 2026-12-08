/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef __UAPI_HCGE_H_H
#define __UAPI_HCGE_H_H
#include <hcuapi/iocbase.h>
#define HCGE_REQUEST_IRQ _IO(HCGE_IOCBASE, 1)
#define HCGE_FREE_IRQ _IO(HCGE_IOCBASE, 2)
#define HCGE_RESET _IO(HCGE_IOCBASE, 3)
#define HCGE_SYNC_TIMEOUT _IO(HCGE_IOCBASE, 4)
#define HCGE_GET_CMDQ_BUFINFO _IO(HCGE_IOCBASE, 5)
#define HCGE_SET_CLOCK _IO(HCGE_IOCBASE, 6)
#define HCGE_GET_GE_REGISTER _IO(HCGE_IOCBASE, 7)
typedef enum hcge_clock {
    HCGE_CLOCK_198MHZ = 0,
    HCGE_CLOCK_148MHZ = 1,
    HCGE_CLOCK_225MHZ = 2,
    HCGE_CLOCK_238MHZ = 3,
} hcge_clock_e;
typedef struct cmdq_buf_info
{
  uint32_t addr;
  uint32_t size;
} cmdq_buf_info_t;
typedef struct cmdq_node_ctx
{
  uint32_t phy_addr_min;
  uint32_t phy_addr_max;
  uint32_t is_finish;
  uint32_t serial_num;
  uint32_t is_reset;
  uint32_t point_wrap_addr;
  uint32_t phy_addr_start;
  uint32_t clut_tbl[256] __attribute__((aligned(8)));
} cmdq_node_ctx_t;
#endif
