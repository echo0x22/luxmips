// SPDX-License-Identifier: GPL-2.0-only
#include <linux/clkdev.h>
#include <linux/delay.h>
#include "clk.h"

/* Several providers can refer to fields in the same SYS register. */
DEFINE_SPINLOCK(hc_clk_lock);

void __init hc_clock_children(struct device_node *node, hc_clock_init_fn install)
{
	struct device_node *child;

	for_each_child_of_node(node, child) {
		int err = install(child);

		if (err)
			pr_err("%pOF: clock setup failed (%d)\n", child, err);
	}
}

int __init hc_clock_field(struct device_node *node, u8 *shift, u8 *width)
{
	if (of_property_read_u8(node, "shift", shift) ||
	    of_property_read_u8(node, "width", width) ||
	    !*width || *width >= 32 || *shift + *width > 32)
		return -EINVAL;
	return 0;
}

static struct clk_hw *clock_by_index(struct of_phandle_args *spec, void *arg)
{
	struct clk_hw_onecell_data *bank = arg;
	u32 index = spec->args_count ? spec->args[0] : 0;

	if (spec->args_count > 1 || index >= bank->num)
		return ERR_PTR(-EINVAL);
	return bank->hws[index];
}

int __init hc_publish_clocks(struct device_node *node, struct clk_hw **clocks,
			     unsigned int count)
{
	struct clk_hw_onecell_data *bank;
	struct clk_lookup *aliases;
	unsigned int i;
	int err;

	bank = kzalloc(struct_size(bank, hws, count), GFP_KERNEL);
	aliases = kcalloc(count, sizeof(*aliases), GFP_KERNEL);
	if (!bank || !aliases) {
		err = -ENOMEM;
		goto fail;
	}
	bank->num = count;
	memcpy(bank->hws, clocks, sizeof(*clocks) * count);
	err = of_clk_add_hw_provider(node, clock_by_index, bank);
	if (err)
		goto fail;
	for (i = 0; i < count; ++i) {
		aliases[i].clk_hw = clocks[i];
		aliases[i].con_id = clk_hw_get_name(clocks[i]);
		clkdev_add(&aliases[i]);
	}
	return 0;

fail:
	kfree(aliases);
	kfree(bank);
	return err;
}

struct hc_strap {
	struct clk_hw hw;
	void __iomem *control;
	void __iomem *status;
	u32 mask;
	u8 select_shift, status_shift, latch_bit;
};

static u8 strap_parent(struct clk_hw *hw)
{
	struct hc_strap *s = container_of(hw, struct hc_strap, hw);

	return (readl(s->status) >> s->status_shift) & s->mask;
}

static int strap_select(struct clk_hw *hw, u8 parent)
{
	struct hc_strap *s = container_of(hw, struct hc_strap, hw);
	unsigned long flags;
	u32 word;

	spin_lock_irqsave(&hc_clk_lock, flags);
	word = readl(s->control) & ~(s->mask << s->select_shift);
	writel(word | ((u32)parent << s->select_shift) | BIT(s->latch_bit), s->control);
	rmb();
	readl(s->control);
	spin_unlock_irqrestore(&hc_clk_lock, flags);
	udelay(200);
	return 0;
}

static const struct clk_ops strap_ops = {
	.get_parent = strap_parent,
	.set_parent = strap_select,
	.determine_rate = __clk_mux_determine_rate,
};

static int __init add_strap(struct device_node *node)
{
	unsigned int parents = of_clk_get_parent_count(node);
	int count = of_property_count_strings(node, "clock-output-names");
	struct clk_init_data init = { .ops = &strap_ops };
	struct hc_strap *straps;
	struct clk_hw **outputs;
	const char **names;
	void __iomem *control, *status;
	u8 shift, info, latch, width;
	int i = 0, err = -ENOMEM;

	if (count < 1 || !parents || parents > U8_MAX ||
	    of_property_read_u8(node, "width", &width) || !width || width > 8 ||
	    of_property_read_u8(node, "ctrl_shift", &shift) || shift + width > 32 ||
	    of_property_read_u8(node, "info_shift", &info) || info + width > 32 ||
	    of_property_read_u8(node, "trig_shift", &latch) || latch >= 32 ||
	    parents > BIT(width))
		return -EINVAL;

	control = of_iomap(node, 0);
	status = of_iomap(node, 1);
	names = kcalloc(parents, sizeof(*names), GFP_KERNEL);
	straps = kcalloc(count, sizeof(*straps), GFP_KERNEL);
	outputs = kcalloc(count, sizeof(*outputs), GFP_KERNEL);
	if (!control || !status || !names || !straps || !outputs)
		goto done;
	if (of_clk_parent_fill(node, names, parents) != parents) {
		err = -EINVAL;
		goto done;
	}
	init.parent_names = names;
	init.num_parents = parents;
	for (i = 0; i < count; ++i) {
		struct hc_strap *s = &straps[i];

		err = of_property_read_string_index(node, "clock-output-names", i, &init.name);
		if (err)
			goto done;
		s->control = control;
		s->status = status;
		s->mask = BIT(width) - 1;
		s->select_shift = shift;
		s->status_shift = info;
		s->latch_bit = latch;
		s->hw.init = &init;
		err = clk_hw_register(NULL, &s->hw);
		if (err)
			goto done;
		outputs[i] = &s->hw;
	}
	err = hc_publish_clocks(node, outputs, count);
done:
	if (err) {
		while (i)
			clk_hw_unregister(&straps[--i].hw);
		kfree(straps);
		if (control)
			iounmap(control);
		if (status)
			iounmap(status);
	}
	kfree(outputs);
	kfree(names);
	return err;
}

static void __init init_straps(struct device_node *node)
{
	hc_clock_children(node, add_strap);
}
CLK_OF_DECLARE(hc_straps, "hichip,base-clk", init_straps);
