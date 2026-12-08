/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef _HCUAPI_EFUSE_H_
#define _HCUAPI_EFUSE_H_
#ifdef __cplusplus
extern "C" {
#endif
#include <hcuapi/iocbase.h>
#include <hcuapi/chipid.h>
struct __chip_vendor
{
  uint32_t unique_id0 : 32;
  uint32_t unique_id1 : 32;
  uint8_t hichip_reserve0 : 8;
  uint8_t hichip_reserve1 : 8;
  uint16_t hichip_reserve2 : 16;
} __attribute__((packed));
struct __customer
{
  uint32_t content0 : 32;
  uint32_t content1 : 32;
  uint32_t content2 : 32;
  uint32_t content3 : 32;
  uint32_t content4 : 24;
} __attribute__((packed));
struct __write_protect
{
  uint8_t wp_zone0 : 1;
  uint8_t wp_zone1 : 1;
  uint8_t wp_zone2 : 1;
  uint8_t wp_zone3 : 1;
  uint8_t wp_zone4 : 1;
  uint8_t wp_zone5 : 1;
  uint8_t wp_zone6 : 1;
  uint8_t wp_zone7 : 1;
} __attribute__((packed));
struct hc_efuse_bit_map
{
  struct __chip_vendor chip_vendor;
  struct __customer customer;
  struct __write_protect wp;
} __attribute__((packed));
struct hc_efuse_bits_program
{
  uint32_t bits_offset;
  uint32_t bits_length;
  uint32_t bits_mask;
  uint32_t bits_value;
};
#define EFUSE_DUMP _IOR(EFUSE_IOCBASE, 0, struct hc_efuse_bit_map)
#define EFUSE_PROGRAM _IOW(EFUSE_IOCBASE, 1, struct hc_efuse_bit_map)
#define EFUSE_BITS_PROGRAM _IOW(EFUSE_IOCBASE, 2, struct hc_efuse_bits_program)
#define EFUSE_GET_CHIPID _IOR(EFUSE_IOCBASE, 3, enum HC_CHIPID)
#ifdef __cplusplus
}
#endif
#endif
