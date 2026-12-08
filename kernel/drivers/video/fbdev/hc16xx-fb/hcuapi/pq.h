/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef _HC_PQ_H_
#define _HC_PQ_H_
#include <hcuapi/iocbase.h>
#include <stdint.h>
#include <unistd.h>
#include <stdbool.h>
struct pq_settings
{
  char *name;
  bool pq_en;
  bool igam_en;
  bool mtx_en;
  bool gntf_en;
  bool slmt_en;
  bool gam_en;
  bool linear_region_enable;
  unsigned int linear_region;
  unsigned int linear_slope;
  int mtx_c00;
  int mtx_c01;
  int mtx_c02;
  int mtx_c10;
  int mtx_c11;
  int mtx_c12;
  int mtx_c20;
  int mtx_c21;
  int mtx_c22;
  unsigned int gntf_gain_r;
  unsigned int gntf_gain_g;
  unsigned int gntf_gain_b;
  int gntf_offset_r;
  int gntf_offset_g;
  int gntf_offset_b;
  bool slmt_neg_en;
  bool slmt_max_en;
  unsigned int slmt_neg_oftgn;
  unsigned int slmt_slope;
  int slmt_delta;
  int invgamma_lut_r[67];
  int invgamma_lut_g[67];
  int invgamma_lut_b[67];
  int gamma_lut_r[131];
  int gamma_lut_g[131];
  int gamma_lut_b[131];
};
#define PQ_START _IO(PQ_IOCBASE, 0)
#define PQ_STOP _IO(PQ_IOCBASE, 1)
#define PQ_SET_PARAM _IOW(PQ_IOCBASE, 2, struct pq_settings)
#endif
