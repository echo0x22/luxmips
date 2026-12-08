// SPDX-License-Identifier: GPL-2.0-or-later
/* HC16xx HDMI DDC candidate. This module does not implement HDMI video,
 * HDCP, HPD policy, a general I2C master, or a generic I2C slave controller. */
#include <linux/clk.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/spinlock.h>
#include <linux/sysfs.h>
#include "vfddc.h"

struct hc_ddc_device {
	void __iomem *base;
	struct vf_ddc core;
	spinlock_t lock;
	int irq;
	bool removing, suspended, resume_enabled;
};

static unsigned char hc_ddc_read(void *context, unsigned int reg)
{
	struct hc_ddc_device *ddc = context;
	return readb(ddc->base + reg);
}

static void hc_ddc_write(void *context, unsigned int reg, unsigned char value)
{
	struct hc_ddc_device *ddc = context;
	writeb(value, ddc->base + reg);
}

static irqreturn_t hc_ddc_interrupt(int irq, void *context)
{
	struct hc_ddc_device *ddc = context;
	int result = 0;
	spin_lock(&ddc->lock);
	if (!ddc->removing && !ddc->suspended)
		result = vf_ddc_irq(&ddc->core);
	spin_unlock(&ddc->lock);
	return result ? IRQ_HANDLED : IRQ_NONE;
}

static ssize_t enabled_show(struct device *dev, struct device_attribute *attr,
			    char *buf)
{
	struct hc_ddc_device *ddc = dev_get_drvdata(dev);
	unsigned long flags;
	int enabled;

	spin_lock_irqsave(&ddc->lock, flags);
	enabled = ddc->core.enabled;
	spin_unlock_irqrestore(&ddc->lock, flags);
	return sysfs_emit(buf, "%d\n", enabled);
}

static ssize_t enabled_store(struct device *dev, struct device_attribute *attr,
			     const char *buf, size_t count)
{
	struct hc_ddc_device *ddc = dev_get_drvdata(dev);
	unsigned long flags;
	bool enabled;
	int result = kstrtobool(buf, &enabled);

	if (result)
		return result;
	spin_lock_irqsave(&ddc->lock, flags);
	if (ddc->removing)
		result = -ENODEV;
	else if (ddc->suspended)
		result = -EBUSY;
	else
		result = enabled ? vf_ddc_enable(&ddc->core) : vf_ddc_disable(&ddc->core);
	spin_unlock_irqrestore(&ddc->lock, flags);
	return result ? result : count;
}
static DEVICE_ATTR_RW(enabled);

static ssize_t counters_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct hc_ddc_device *ddc = dev_get_drvdata(dev);
	unsigned long flags;
	unsigned long long interrupts, queued, stops, faults;
	int error;

	spin_lock_irqsave(&ddc->lock, flags);
	interrupts = ddc->core.interrupts;
	queued = ddc->core.queued_bytes;
	stops = ddc->core.stops;
	faults = ddc->core.faults;
	error = ddc->core.last_error;
	spin_unlock_irqrestore(&ddc->lock, flags);
	return sysfs_emit(buf, "interrupts=%llu queued_bytes=%llu stops=%llu faults=%llu last_error=%d\n",
			  interrupts, queued, stops, faults, error);
}
static DEVICE_ATTR_RO(counters);

static ssize_t edid_read(struct file *file, struct kobject *kobj,
			 const struct bin_attribute *attr, char *buf,
			 loff_t offset, size_t count)
{
	struct hc_ddc_device *ddc = dev_get_drvdata(kobj_to_dev(kobj));
	unsigned long flags;
	ssize_t result;

	if (offset < 0)
		return -EINVAL;
	spin_lock_irqsave(&ddc->lock, flags);
	if (ddc->removing)
		result = -ENODEV;
	else if (offset >= ddc->core.edid_size)
		result = 0;
	else {
		count = min_t(size_t, count, ddc->core.edid_size - offset);
		memcpy(buf, ddc->core.edid + offset, count);
		result = count;
	}
	spin_unlock_irqrestore(&ddc->lock, flags);
	return result;
}

static ssize_t edid_write(struct file *file, struct kobject *kobj,
			  const struct bin_attribute *attr, char *buf,
			  loff_t offset, size_t count)
{
	struct hc_ddc_device *ddc = dev_get_drvdata(kobj_to_dev(kobj));
	unsigned long flags;
	int result;

	/* One complete image per write; partial sysfs writes never partly publish. */
	if (offset || (count != 128 && count != 256))
		return -EINVAL;
	spin_lock_irqsave(&ddc->lock, flags);
	if (ddc->removing)
		result = -ENODEV;
	else if (ddc->suspended)
		result = -EBUSY;
	else
		result = vf_ddc_set_edid(&ddc->core, (unsigned char *)buf, count);
	spin_unlock_irqrestore(&ddc->lock, flags);
	return result ? result : count;
}

static const struct bin_attribute edid_attribute = {
	.attr = { .name = "edid", .mode = 0600 },
	/* Dynamic size prevents sysfs from truncating an oversized write to 256
	 * before our exact whole-image length check can reject it. Reads are bounded
	 * by core.edid_size in edid_read. */
	.size = 0,
	.read = edid_read,
	.write = edid_write,
};
static struct attribute *hc_ddc_attributes[] = {
	&dev_attr_enabled.attr, &dev_attr_counters.attr, NULL,
};
static const struct bin_attribute *const hc_ddc_bin_attributes[] = {
	&edid_attribute, NULL,
};
static const struct attribute_group hc_ddc_group = {
	.attrs = hc_ddc_attributes,
	.bin_attrs = hc_ddc_bin_attributes,
};

static void hc_ddc_quiesce(void *context)
{
	struct hc_ddc_device *ddc = context;
	unsigned long flags;
	bool already;

	spin_lock_irqsave(&ddc->lock, flags);
	already = ddc->removing;
	ddc->removing = true;
	vf_ddc_disable(&ddc->core);
	spin_unlock_irqrestore(&ddc->lock, flags);
	if (!already)
		disable_irq(ddc->irq);
}

static int hc_ddc_probe(struct platform_device *pdev)
{
	static const struct vf_ddc_ops ops = { hc_ddc_read, hc_ddc_write };
	struct device *dev = &pdev->dev;
	struct hc_ddc_device *ddc;
	struct resource *resource;
	struct clk *clock;
	int result;

	ddc = devm_kzalloc(dev, sizeof(*ddc), GFP_KERNEL);
	if (!ddc)
		return -ENOMEM;
	resource = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!resource || resource_size(resource) < 0x29)
		return -EINVAL;
	ddc->base = devm_ioremap_resource(dev, resource);
	if (IS_ERR(ddc->base))
		return PTR_ERR(ddc->base);
	ddc->irq = platform_get_irq(pdev, 0);
	if (ddc->irq < 0)
		return ddc->irq;
	/* I2C4's gate is a required DT dependency. Never guess a SYS register. */
	clock = devm_clk_get_enabled(dev, NULL);
	if (IS_ERR(clock))
		return dev_err_probe(dev, PTR_ERR(clock), "DDC clock is unavailable\n");
	spin_lock_init(&ddc->lock);
	vf_ddc_init(&ddc->core, &ops, ddc);
	platform_set_drvdata(pdev, ddc);
	result = vf_ddc_disable(&ddc->core);
	if (result)
		return dev_err_probe(dev, result, "DDC FIFO did not quiesce\n");
	result = devm_request_irq(dev, ddc->irq, hc_ddc_interrupt, 0, dev_name(dev), ddc);
	if (result)
		return result;
	result = devm_add_action_or_reset(dev, hc_ddc_quiesce, ddc);
	if (result)
		return result;
	/* Devres teardown removes sysfs, synchronizes IRQ, frees IRQ, then clock/MMIO. */
	return devm_device_add_group(dev, &hc_ddc_group);
}

static int hc_ddc_suspend(struct device *dev)
{
	struct hc_ddc_device *ddc = dev_get_drvdata(dev);
	unsigned long flags;
	int result;

	spin_lock_irqsave(&ddc->lock, flags);
	ddc->resume_enabled = ddc->core.enabled;
	ddc->suspended = true;
	result = vf_ddc_disable(&ddc->core);
	if (result) {
		/* A failed suspend is not followed by this device's resume callback. */
		ddc->suspended = false;
		ddc->resume_enabled = false;
	}
	spin_unlock_irqrestore(&ddc->lock, flags);
	synchronize_irq(ddc->irq);
	return result;
}

static int hc_ddc_resume(struct device *dev)
{
	struct hc_ddc_device *ddc = dev_get_drvdata(dev);
	unsigned long flags;
	int result = 0;

	spin_lock_irqsave(&ddc->lock, flags);
	ddc->suspended = false;
	if (ddc->resume_enabled && !ddc->removing)
		result = vf_ddc_enable(&ddc->core);
	ddc->resume_enabled = false;
	spin_unlock_irqrestore(&ddc->lock, flags);
	return result;
}

static void hc_ddc_shutdown(struct platform_device *pdev)
{
	hc_ddc_quiesce(platform_get_drvdata(pdev));
}

static DEFINE_SIMPLE_DEV_PM_OPS(hc_ddc_pm, hc_ddc_suspend, hc_ddc_resume);
static const struct of_device_id hc_ddc_match[] = {
	{ .compatible = "hichip,hc16xx-hdmi-ddc" },
	{}
};
MODULE_DEVICE_TABLE(of, hc_ddc_match);
static struct platform_driver hc_ddc_driver = {
	.probe = hc_ddc_probe,
	.shutdown = hc_ddc_shutdown,
	.driver = {
		.name = "hc16xx-ddc",
		.of_match_table = hc_ddc_match,
		.pm = pm_sleep_ptr(&hc_ddc_pm),
	},
};
module_platform_driver(hc_ddc_driver);
MODULE_DESCRIPTION("HC16xx bounded HDMI EDID/DDC service candidate");
MODULE_LICENSE("GPL");
