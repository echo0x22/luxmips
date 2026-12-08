// SPDX-License-Identifier: GPL-2.0-only
/* HC16xx cascades both parent pins onto the same system interrupt banks. */
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/spinlock.h>
#include <linux/slab.h>
#include <asm/irq_cpu.h>
#include <asm/mipsregs.h>

struct hc_irq_bank {
	void __iomem *pending, *enable, *mailbox;
	unsigned int lines;
	struct irq_domain *domain;
	raw_spinlock_t lock;
};

static void change_enable(struct irq_data *irq, bool on)
{
	struct hc_irq_bank *bank = irq_data_get_irq_chip_data(irq);
	void __iomem *reg = bank->enable + sizeof(u32) * (irq->hwirq / 32);
	u32 bit = BIT(irq->hwirq % 32);
	unsigned long flags;
	u32 old;

	raw_spin_lock_irqsave(&bank->lock, flags);
	old = readl(reg);
	writel(on ? old | bit : old & ~bit, reg);
	raw_spin_unlock_irqrestore(&bank->lock, flags);
}

static void unmask_line(struct irq_data *irq)
{
	change_enable(irq, true);
}

static void mask_line(struct irq_data *irq)
{
	change_enable(irq, false);
}

static struct irq_chip hc_chip = {
	.name = "sys_irq",
	.irq_enable = unmask_line,
	.irq_shutdown = mask_line,
};

static int map_line(struct irq_domain *domain, unsigned int virq,
		    irq_hw_number_t hwirq)
{
	irq_set_chip_data(virq, domain->host_data);
	irq_set_chip_and_handler(virq, &hc_chip, handle_percpu_irq);
	return 0;
}

static const struct irq_domain_ops line_ops = {
	.map = map_line,
	.xlate = irq_domain_xlate_onecell,
};

static void scan_cascade(struct irq_desc *desc)
{
	struct hc_irq_bank *bank = irq_desc_get_handler_data(desc);
	bool handled = false;
	unsigned int base;

	for (base = 0; base < bank->lines; base += 32) {
		unsigned int offset = base / 8;
		unsigned long pending;
		unsigned int bit;

		if (base == 64)
			pending = (readl(bank->mailbox) & 0xff) ? BIT(2) : 0;
		else
			pending = readl(bank->pending + offset);
		pending &= readl(bank->enable + offset);
		for_each_set_bit(bit, &pending, min(32U, bank->lines - base)) {
			unsigned int virq = irq_find_mapping(bank->domain, base + bit);

			if (virq) {
				do_IRQ(virq);
				handled = true;
			}
		}
	}
	if (!handled)
		spurious_interrupt();
}

asmlinkage void plat_irq_dispatch(void)
{
	u32 pins = ((read_c0_status() & read_c0_cause()) >> STATUSB_IP0) & 0xfc;

	if (pins & BIT(7))
		do_IRQ(MIPS_CPU_IRQ_BASE + 7);
	else if (pins)
		do_IRQ(MIPS_CPU_IRQ_BASE + __ffs(pins));
	else
		spurious_interrupt();
}

static int __init setup_cascade(struct device_node *node, struct device_node *parent)
{
	struct hc_irq_bank *bank;
	unsigned int first, second;
	struct resource polarity;

	bank = kzalloc(sizeof(*bank), GFP_KERNEL);
	if (!bank)
		return -ENOMEM;
	raw_spin_lock_init(&bank->lock);

	/* reg[0] describes the bootloader's polarity settings. Keep those intact. */
	if (of_address_to_resource(node, 0, &polarity) ||
	    of_property_read_u32(node, "max-irqs", &bank->lines) ||
	    !bank->lines || bank->lines > 96)
		panic("Invalid HC16xx interrupt controller description");

	bank->pending = of_iomap(node, 1);
	bank->enable = of_iomap(node, 2);
	bank->mailbox = of_iomap(node, 3);
	first = irq_of_parse_and_map(node, 0);
	second = irq_of_parse_and_map(node, 1);
	if (!bank->pending || !bank->enable || !bank->mailbox || !first || !second)
		panic("Incomplete HC16xx interrupt controller resources");
	bank->domain = irq_domain_create_linear(of_fwnode_handle(node), bank->lines,
					       &line_ops, bank);
	if (!bank->domain)
		panic("HC16xx IRQ domain allocation failed");
	irq_set_chained_handler_and_data(first, scan_cascade, bank);
	irq_set_chained_handler_and_data(second, scan_cascade, bank);
	return 0;
}

static const struct of_device_id cascade_match[] __initconst = {
	{ .compatible = "mips,cpu-interrupt-controller", .data = mips_cpu_irq_of_init },
	{ .compatible = "hichip,generic-intc", .data = setup_cascade },
	{}
};

void __init arch_init_irq(void)
{
	of_irq_init(cascade_match);
}
