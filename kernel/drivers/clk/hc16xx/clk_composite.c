// SPDX-License-Identifier: GPL-2.0-only
#include "clk.h"

struct hc_composite {
	struct clk_gate gate;
	struct clk_mux mux;
};

static int __init add_composite(struct device_node *fields)
{
	/* Legacy layout puts the resource, output name and phandle on the
	 * container. Its child describes both fields and the parent clocks.
	 */
	struct device_node *provider = fields->parent;
	const char *name, *parents[4];
	struct hc_composite *parts;
	struct clk_hw *hw;
	void __iomem *reg;
	u8 bit, shift;
	u32 mask;
	int err, n = of_clk_get_parent_count(fields);

	if (n <= 0 || n > ARRAY_SIZE(parents) ||
	    of_clk_parent_fill(fields, parents, n) != n ||
	    of_property_read_string(provider, "clock-output-names", &name) ||
	    of_property_read_u8(fields, "gate-idx", &bit) || bit >= 32 ||
	    of_property_read_u8(fields, "mux-shift", &shift) || shift >= 32 ||
	    of_property_read_u32(fields, "mux-mask", &mask) || !mask ||
	    mask > (U32_MAX >> shift))
		return -EINVAL;

	parts = kzalloc(sizeof(*parts), GFP_KERNEL);
	if (!parts)
		return -ENOMEM;
	reg = of_iomap(provider, 0);
	if (!reg) {
		kfree(parts);
		return -ENOMEM;
	}
	parts->gate.reg = reg;
	parts->gate.bit_idx = bit;
	parts->gate.lock = &hc_clk_lock;
	parts->mux.reg = reg;
	parts->mux.shift = shift;
	parts->mux.mask = mask;
	parts->mux.lock = &hc_clk_lock;
	hw = clk_hw_register_composite(NULL, name, parents, n, &parts->mux.hw,
				       &clk_mux_ops, NULL, NULL, &parts->gate.hw,
				       &clk_gate_ops, 0);
	if (IS_ERR(hw)) {
		err = PTR_ERR(hw);
	} else {
		err = hc_publish_clocks(provider, &hw, 1);
		if (!err)
			return 0;
		clk_hw_unregister_composite(hw);
	}
	iounmap(reg);
	kfree(parts);
	return err;
}

static void __init init_composites(struct device_node *node)
{
	hc_clock_children(node, add_composite);
}
CLK_OF_DECLARE(hc_composites, "hichip,composites", init_composites);
