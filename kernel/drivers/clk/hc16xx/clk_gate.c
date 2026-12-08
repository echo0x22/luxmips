// SPDX-License-Identifier: GPL-2.0-only
#include "clk.h"

static int __init add_gate_bank(struct device_node *node)
{
	const char *parent = of_clk_get_parent_name(node, 0);
	int names = of_property_count_strings(node, "clock-output-names");
	unsigned int i = 0, bit, count;
	u32 bits, keep = 0;
	unsigned long mask;
	void __iomem *reg;
	struct clk_hw *clocks[32];
	int err;

	if (names < 1 || of_property_read_u32(node, "gate-mask", &bits) || !bits)
		return -EINVAL;
	count = min_t(unsigned int, names, hweight32(bits));
	of_property_read_u32(node, "ignore-unused-mask", &keep);
	reg = of_iomap(node, 0);
	if (!reg)
		return -ENOMEM;

	mask = bits;
	for_each_set_bit(bit, &mask, 32) {
		const char *name;
		unsigned long flags = keep & BIT(bit) ? CLK_IGNORE_UNUSED : 0;

		if (i == count)
			break;
		err = of_property_read_string_index(node, "clock-output-names", i, &name);
		if (err)
			goto undo;
		clocks[i] = clk_hw_register_gate(NULL, name, parent, flags, reg, bit,
						CLK_GATE_SET_TO_DISABLE, &hc_clk_lock);
		if (IS_ERR(clocks[i])) {
			err = PTR_ERR(clocks[i]);
			goto undo;
		}
		i++;
	}
	err = hc_publish_clocks(node, clocks, count);
	if (!err)
		return 0;
undo:
	while (i)
		clk_hw_unregister_gate(clocks[--i]);
	iounmap(reg);
	return err;
}

static void __init init_gates(struct device_node *node)
{
	hc_clock_children(node, add_gate_bank);
}
CLK_OF_DECLARE(hc_gates, "hichip,gates", init_gates);
