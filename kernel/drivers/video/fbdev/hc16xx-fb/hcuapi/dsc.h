/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef __HCUAPI_DSC_H__
#define __HCUAPI_DSC_H__
#include <hcuapi/iocbase.h>
#define DSC_DO_SHA _IOWR(DSC_IOCBASE, 1, struct dsc_sha_params)
#define DSC_CONFIG _IOWR(DSC_IOCBASE, 2, struct dsc_algo_params)
#define DSC_DO_ENCRYPT _IOWR(DSC_IOCBASE, 3, struct dsc_crypt)
#define DSC_DO_DECRYPT _IOWR(DSC_IOCBASE, 4, struct dsc_crypt)
typedef enum DSC_SHA_TYPE {
    DSC_SHA_TYPE_1 = 0,
    DSC_SHA_TYPE_224 = 1,
    DSC_SHA_TYPE_256 = 2,
    DSC_SHA_TYPE_384 = 3,
    DSC_SHA_TYPE_512 = 4,
} dsc_sha_type_e;
typedef enum DSC_ALGO_TYPE {
    DSC_ALGO_AES = 0,
    DSC_ALGO_DES = 1,
    DSC_ALGO_TDES = 2,
    DSC_ALGO_CSA1 = 3,
    DSC_ALGO_CSA2 = 4,
    DSC_ALGO_CSA3 = 5,
} dsc_algo_type_e;
typedef enum DSC_CRYPTO_MODE {
    DSC_ENCRYPT = 0,
    DSC_DECRYPT = 256,
} dsc_crypto_mode_e;
typedef enum DSC_CHAINING_MODE {
    DSC_MODE_CBC = 0,
    DSC_MODE_ECB = 16,
    DSC_MODE_OFB = 32,
    DSC_MODE_CFB = 48,
    DSC_MODE_CTR = 64,
    DSC_MODE_CTR8 = 80,
} dsc_chaining_mode_e;
typedef enum DSC_RESIDUE_MODE {
    DSC_RESIDUE_CLEAR = 0,
    DSC_RESIDUE_AS_ATSC = 4096,
    DSC_RESIDUE_HW_CTS_CS2 = 8192,
    DSC_RESIDUE_CTR_HDL = 12288,
    DSC_RESIDUE_CABLE_CARD = 16384,
    DSC_RESIDUE_CTS_CS3 = 20480,
} dsc_residue_mode_e;
typedef struct dsc_buffer
{
  void *buffer;
  uint32_t size;
} dsc_buffer_t;
typedef struct dsc_sha_params
{
  dsc_sha_type_e type;
  struct dsc_buffer input;
  struct dsc_buffer output;
} dsc_sha_params_t;
typedef struct dsc_algo_params
{
  dsc_algo_type_e algo_type;
  dsc_crypto_mode_e crypto_mode;
  dsc_chaining_mode_e chaining_mode;
  dsc_residue_mode_e residue_mode;
  struct dsc_buffer key;
  struct dsc_buffer iv;
} dsc_algo_params_t;
typedef struct dsc_crypt
{
  void *input;
  void *output;
  uint32_t size;
} dsc_crypt_t;
#endif
