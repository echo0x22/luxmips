/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef HC16XX_OF_CLOCK_H
#define HC16XX_OF_CLOCK_H

#include <linux/clk-provider.h>
#include <linux/io.h>
#include <linux/of_address.h>
#include <linux/slab.h>

extern spinlock_t hc_clk_lock;

typedef int (*hc_clock_init_fn)(struct device_node *child);
void __init hc_clock_children(struct device_node *node, hc_clock_init_fn install);
int __init hc_publish_clocks(struct device_node *node, struct clk_hw **clocks,
			     unsigned int count);
int __init hc_clock_field(struct device_node *node, u8 *shift, u8 *width);

#endif
