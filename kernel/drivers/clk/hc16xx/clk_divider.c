// SPDX-License-Identifier: GPL-2.0-only
#include "clk.h"

static int __init add_divider(struct device_node *node)
{
	int n = of_property_count_u32_elems(node, "div");
	struct clk_div_table *ratios;
	const char *name = node->name;
	const char *parent = of_clk_get_parent_name(node, 0);
	void __iomem *reg;
	struct clk_hw *hw;
	u8 shift, width;
	int i, err;

	if (hc_clock_field(node, &shift, &width) || n < 1 ||
	    n != of_property_count_u32_elems(node, "val"))
		return -EINVAL;
	ratios = kcalloc(n + 1, sizeof(*ratios), GFP_KERNEL);
	if (!ratios)
		return -ENOMEM;
	for (i = 0; i < n; ++i) {
		of_property_read_u32_index(node, "val", i, &ratios[i].val);
		of_property_read_u32_index(node, "div", i, &ratios[i].div);
		if (!ratios[i].div || ratios[i].val >= BIT(width)) {
			kfree(ratios);
			return -EINVAL;
		}
	}
	reg = of_iomap(node, 0);
	if (!reg) {
		kfree(ratios);
		return -ENOMEM;
	}
	of_property_read_string(node, "clock-output-names", &name);
	hw = clk_hw_register_divider_table(NULL, name, parent, CLK_SET_RATE_PARENT,
					   reg, shift, width, 0, ratios, &hc_clk_lock);
	if (IS_ERR(hw)) {
		err = PTR_ERR(hw);
	} else {
		err = hc_publish_clocks(node, &hw, 1);
		if (!err)
			return 0;
		clk_hw_unregister_divider(hw);
	}
	iounmap(reg);
	kfree(ratios);
	return err;
}

static void __init init_dividers(struct device_node *node)
{
	hc_clock_children(node, add_divider);
}
CLK_OF_DECLARE(hc_dividers, "hichip,dividers", init_dividers);
