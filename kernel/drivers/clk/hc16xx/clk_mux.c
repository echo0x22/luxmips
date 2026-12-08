// SPDX-License-Identifier: GPL-2.0-only
#include "clk.h"

/* These nodes identify parents by clock name rather than phandle. */
static int __init add_mux(struct device_node *node)
{
	int count = of_property_count_strings(node, "clock-parent-names");
	const char **parents;
	struct clk_hw *hw;
	void __iomem *reg;
	u8 shift, width;
	int err;

	if (hc_clock_field(node, &shift, &width) || count <= 0 ||
	    count > U8_MAX || count > BIT(width))
		return -EINVAL;
	parents = kcalloc(count, sizeof(*parents), GFP_KERNEL);
	if (!parents)
		return -ENOMEM;
	if (of_property_read_string_array(node, "clock-parent-names", parents, count) != count) {
		kfree(parents);
		return -EINVAL;
	}
	reg = of_iomap(node, 0);
	if (!reg) {
		kfree(parents);
		return -ENOMEM;
	}
	hw = clk_hw_register_mux(NULL, node->name, parents, count, 0, reg, shift,
				 width, CLK_MUX_ROUND_CLOSEST, &hc_clk_lock);
	kfree(parents);
	if (IS_ERR(hw)) {
		err = PTR_ERR(hw);
	} else {
		err = hc_publish_clocks(node, &hw, 1);
		if (!err)
			return 0;
		clk_hw_unregister_mux(hw);
	}
	iounmap(reg);
	return err;
}

static void __init init_muxes(struct device_node *node)
{
	hc_clock_children(node, add_mux);
}
CLK_OF_DECLARE(hc_muxes, "hichip,muxs", init_muxes);
