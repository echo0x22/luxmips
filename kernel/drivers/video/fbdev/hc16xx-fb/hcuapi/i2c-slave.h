/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef __I2C_SLAVE_H
#define __I2C_SLAVE_H
#include <nuttx/i2c/i2c_slave.h>
extern struct i2c_slave_s *hc_hdmi_i2cs_initialize(int, struct i2c_slave_s *);
extern int hc_hdmi_i2cs_deinit(struct i2c_slave_s *);
extern int hc_hdmi_i2cs_wait_for_complete(struct i2c_slave_s *);
#endif
