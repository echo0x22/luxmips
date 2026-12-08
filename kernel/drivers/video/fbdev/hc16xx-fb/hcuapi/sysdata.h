/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef _HCUAPI_SYSDATA_H_
#define _HCUAPI_SYSDATA_H_
#include <hcuapi/tvtype.h>
#ifndef __KERNEL__
#include <stdint.h>
#endif
typedef enum HCFOTA_REBOOT_OTA_DETECT_MODE {
    HCFOTA_REBOOT_OTA_DETECT_NONE = 0,
    HCFOTA_REBOOT_OTA_DETECT_USB_DEVICE = 1,
    HCFOTA_REBOOT_OTA_DETECT_USB_HOST = 2,
    HCFOTA_REBOOT_OTA_DETECT_SD = 3,
    HCFOTA_REBOOT_OTA_DETECT_NETWORK = 4,
} hcfota_reboot_ota_detect_mode_e;
struct sysdata
{
  char product_id[16];
  uint32_t firmware_version;
  uint32_t ota_detect_modes;
  tvtype_e tvtype;
  uint8_t volume;
  uint8_t flip_mode;
  uint8_t lcd_pwm_backlight;
  uint8_t lcd_pwm_vcom;
  uint8_t adc_adjust_value;
  uint8_t ota_doing;
  uint16_t disp_rect_x;
  uint16_t disp_rect_y;
  uint16_t disp_rect_w;
  uint16_t disp_rect_h;
  uint16_t keystone_top_w;
  uint16_t keystone_bottom_w;
  uint8_t reserved[114];
};
#ifdef __HCRTOS__
int sys_get_sysdata(struct sysdata *);
int sys_get_sysdata_tvtype(tvtype_e *);
int sys_get_sysdata_volume(uint8_t *);
int sys_get_sysdata_flip_mode(uint8_t *);
int sys_get_sysdata_lcd_pwm_backlight(uint8_t *);
int sys_get_sysdata_lcd_pwm_vcom(uint8_t *);
int sys_get_sysdata_adc_adjust_value(uint8_t *);
int sys_set_sysdata_adc_adjust_value(uint8_t);
#endif
#endif
