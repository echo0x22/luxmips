/* SPDX-License-Identifier: GPL-2.0-only WITH Linux-syscall-note */
/* VF320 ABI transcription. See the UAPI provenance manifest. */

#ifndef _GPIO_H_
#define _GPIO_H_
#ifdef __HCRTOS__
#ifdef __cplusplus
extern "C" {
#endif
#include <stdbool.h>
#include <kernel/io.h>
#include <hcuapi/pinmux.h>
typedef uint8_t gpio_pinset_t;
#define GPIO_DIR_MUSK NBITS_M(0, 4)
#define GPIO_IRQ_MUSK NBITS_M(4, 4)
#define GPIO_DIR_INPUT 0
#define GPIO_DIR_OUTPUT 1
#define GPIO_IRQ_RISING 16
#define GPIO_IRQ_FALLING 32
extern int gpio_configure(pinpad_e, gpio_pinset_t);
extern void gpio_set_output(pinpad_e, bool);
extern int gpio_get_input(pinpad_e);
extern int gpio_irq_request(pinpad_e, void (*)(uint32_t), uint32_t);
extern int gpio_irq_request2(pinpad_e, void (*)(int, uint32_t), uint32_t);
extern int gpio_irq_free(pinpad_e, uint32_t);
extern int gpio_config_irq(pinpad_e, gpio_pinset_t);
int gpio_irq_enable(pinpad_e);
int gpio_irq_disable(pinpad_e);
#define gpio_is_valid(pin) (PINPAD_MAX > (pinpad_e)(pin))
#ifdef __cplusplus
}
#endif
#endif
#endif
