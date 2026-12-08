// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * HiChip HC16xx raw IR receiver, modern Linux port candidate.
 * Register protocol derived from HiChip's GPL hc_rc.c (copyright 2021
 * HiChip Semiconductor Co., Ltd.) and the project's legacy Linux overlay.
 *
 * Validated on the VF320 (2026-11-16): pad GPIO_L_14 must be in function 1 (no Linux pinctrl
 * provider yet, set by /etc/lux.d/52-remote.sh), the remote is NEC address 0x01 and every key
 * of rc-vf320 decodes. The block's ISR bits were never seen set and IRQ 19 never fired, so by
 * default the FIFO is also drained from a 1 ms hrtimer (poll_us=0 restores interrupt-only).
 */
#include <linux/hrtimer.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/property.h>
#include <linux/spinlock.h>
#include <media/rc-core.h>
#include "hc16xx-ir-timing.h"

#define HC_IR_CFG             0x00
#define HC_IR_FIFO_CFG        0x01
#define HC_IR_TIMEOUT         0x02
#define HC_IR_NOISE           0x03
#define HC_IR_IER             0x06
#define HC_IR_ISR             0x07
#define HC_IR_FIFO            0x08
#define HC_IR_ENABLE          BIT(7)
#define HC_IR_FIFO_RESET      BIT(7)
#define HC_IR_FIFO_IRQ        BIT(0)
#define HC_IR_TIMEOUT_IRQ     BIT(1)
#define HC_IR_IRQS            (HC_IR_FIFO_IRQ | HC_IR_TIMEOUT_IRQ)
#define HC_IR_FIFO_THRESHOLD  32

struct hc_ir {
	void __iomem *base;
	struct rc_dev *rc;
	spinlock_t lock;
	int irq;
	bool running;
	bool ready;
	bool suspended;
	bool removing;
	u8 threshold;
	struct hrtimer poll;
	ktime_t last_sample;
	bool in_frame;
	unsigned int frame_samples;
	u8 first[12];
};

static unsigned int poll_us = 1000;
module_param(poll_us, uint, 0444);
MODULE_PARM_DESC(poll_us, "FIFO poll period in microseconds, 0 = interrupt only (default 1000)");

static unsigned int debug;
module_param(debug, uint, 0644);
MODULE_PARM_DESC(debug, "log every received frame (sample count, first samples)");
static unsigned long stat_polls, stat_samples, stat_frames;
module_param_named(polls, stat_polls, ulong, 0444);
module_param_named(samples, stat_samples, ulong, 0444);
module_param_named(frames, stat_frames, ulong, 0444);

#define HC_IR_POLL_IDLE_NS	(20 * NSEC_PER_MSEC)	/* no samples for this long: end of a frame */

static void hc_ir_disable(struct hc_ir *ir)
{
	writeb(0, ir->base + HC_IR_IER);
	writeb(readb(ir->base + HC_IR_CFG) & ~HC_IR_ENABLE,
	       ir->base + HC_IR_CFG);
	writeb(HC_IR_IRQS, ir->base + HC_IR_ISR);
}

static void hc_ir_enable(struct hc_ir *ir)
{
	/* The original sample divider is (12 * 8) >> 5 = 3. */
	hc_ir_disable(ir);
	writeb(HC_IR_FIFO_RESET | HC_IR_FIFO_THRESHOLD,
	       ir->base + HC_IR_FIFO_CFG);
	writeb(ir->threshold, ir->base + HC_IR_TIMEOUT);
	writeb(80 / HC_IR_SAMPLE_US, ir->base + HC_IR_NOISE);
	writeb(HC_IR_ENABLE | 3, ir->base + HC_IR_CFG);
	writeb(HC_IR_IRQS, ir->base + HC_IR_IER);
}

/* Move the hardware FIFO into rc-core; caller holds ir->lock. True if anything was stored. */
static bool hc_ir_drain(struct hc_ir *ir)
{
	unsigned int count = readb(ir->base + HC_IR_FIFO_CFG) & 0x7f;
	bool stored = false;

	while (count--) {
		struct ir_raw_event event = {};
		u8 sample = readb(ir->base + HC_IR_FIFO);

		if (ir->frame_samples < sizeof(ir->first))
			ir->first[ir->frame_samples] = sample;
		ir->frame_samples++;
		stat_samples++;

		event.pulse = hc_ir_symbol_pulse(sample);
		event.duration = hc_ir_symbol_duration(sample);
		/* Returns 1 when the sample was taken and 0 when it was dropped as an idle space;
		 * neither is an error (the first version treated 1 as an overflow and reset the
		 * decoder after every sample, so no key ever decoded). */
		ir_raw_event_store_with_filter(ir->rc, &event);
		stored = true;
	}
	return stored;
}

static enum hrtimer_restart hc_ir_poll(struct hrtimer *timer)
{
	struct hc_ir *ir = container_of(timer, struct hc_ir, poll);
	bool stored = false, idle = false, again;
	unsigned long flags;
	ktime_t now = ktime_get();

	spin_lock_irqsave(&ir->lock, flags);
	stat_polls++;
	again = ir->running && !ir->suspended && !ir->removing;
	if (again) {
		stored = hc_ir_drain(ir);
		if (stored) {
			ir->last_sample = now;
			ir->in_frame = true;
		} else if (ir->in_frame &&
			   ktime_to_ns(ktime_sub(now, ir->last_sample)) > HC_IR_POLL_IDLE_NS) {
			if (!ir->rc->idle)
				ir_raw_event_set_idle(ir->rc, true);	/* lets the decoder finish the frame */
			ir->in_frame = false;
			idle = true;
			stat_frames++;
			if (debug)
				pr_info("hc16xx-ir: frame of %u samples: %*ph\n", ir->frame_samples,
					(int)min_t(unsigned int, ir->frame_samples, sizeof(ir->first)), ir->first);
			ir->frame_samples = 0;
		}
	}
	spin_unlock_irqrestore(&ir->lock, flags);
	if (stored || idle)
		ir_raw_event_handle(ir->rc);
	if (!again)
		return HRTIMER_NORESTART;
	hrtimer_forward_now(timer, us_to_ktime(poll_us));
	return HRTIMER_RESTART;
}

static irqreturn_t hc_ir_interrupt(int irq, void *context)
{
	struct hc_ir *ir = context;
	u8 status;
	bool handled = false;

	spin_lock(&ir->lock);
	status = readb(ir->base + HC_IR_ISR) & HC_IR_IRQS;
	if (!status) {
		spin_unlock(&ir->lock);
		return IRQ_NONE;
	}
	writeb(status, ir->base + HC_IR_ISR);
	if (!ir->running || ir->suspended || ir->removing) {
		spin_unlock(&ir->lock);
		return IRQ_HANDLED;
	}
	handled = hc_ir_drain(ir);
	if ((status & HC_IR_TIMEOUT_IRQ) && !ir->rc->idle) {
		ir_raw_event_set_idle(ir->rc, true);
		handled = true;
	}
	spin_unlock(&ir->lock);
	if (handled)
		ir_raw_event_handle(ir->rc);
	return IRQ_HANDLED;
}

static int hc_ir_set_timeout(struct rc_dev *rc, unsigned int requested)
{
	struct hc_ir *ir = rc->priv;
	unsigned long flags;
	unsigned int actual;
	u8 threshold;

	if (hc_ir_encode_timeout(requested, &threshold, &actual))
		return -EINVAL;
	spin_lock_irqsave(&ir->lock, flags);
	ir->threshold = threshold;
	rc->timeout = actual;
	if (ir->running && !ir->suspended && !ir->removing)
		writeb(threshold, ir->base + HC_IR_TIMEOUT);
	spin_unlock_irqrestore(&ir->lock, flags);
	return 0;
}

static int hc_ir_open(struct rc_dev *rc)
{
	struct hc_ir *ir = rc->priv;
	unsigned long flags;
	int result = 0;

	spin_lock_irqsave(&ir->lock, flags);
	if (ir->removing)
		result = -ENODEV;
	else if (!ir->ready)
		result = -EAGAIN;
	else {
		ir->running = true;
		if (!ir->suspended)
			hc_ir_enable(ir);
	}
	spin_unlock_irqrestore(&ir->lock, flags);
	if (!result && poll_us)
		hrtimer_start(&ir->poll, us_to_ktime(poll_us), HRTIMER_MODE_REL);
	return result;
}

static void hc_ir_close(struct rc_dev *rc)
{
	struct hc_ir *ir = rc->priv;
	unsigned long flags;

	spin_lock_irqsave(&ir->lock, flags);
	ir->running = false;
	hc_ir_disable(ir);
	spin_unlock_irqrestore(&ir->lock, flags);
	hrtimer_cancel(&ir->poll);	/* outside the lock: the callback takes it */
}

static void hc_ir_quiesce(void *context)
{
	struct hc_ir *ir = context;
	unsigned long flags;
	bool already;

	spin_lock_irqsave(&ir->lock, flags);
	already = ir->removing;
	ir->removing = true;
	ir->ready = false;
	ir->running = false;
	hc_ir_disable(ir);
	spin_unlock_irqrestore(&ir->lock, flags);
	hrtimer_cancel(&ir->poll);
	if (!already)
		disable_irq(ir->irq);
}

static int hc_ir_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct hc_ir *ir;
	struct rc_dev *rc;
	const char *map = RC_MAP_EMPTY;
	unsigned long flags;
	int result;

	ir = devm_kzalloc(dev, sizeof(*ir), GFP_KERNEL);
	if (!ir)
		return -ENOMEM;
	ir->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(ir->base))
		return PTR_ERR(ir->base);
	ir->irq = platform_get_irq(pdev, 0);
	if (ir->irq < 0)
		return ir->irq;
	spin_lock_init(&ir->lock);
	hrtimer_setup(&ir->poll, hc_ir_poll, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	hc_ir_disable(ir);
	rc = devm_rc_allocate_device(dev, RC_DRIVER_IR_RAW);
	if (!rc)
		return -ENOMEM;
	ir->rc = rc;
	rc->priv = ir;
	rc->dev.parent = dev;
	rc->device_name = "HiChip HC16xx infrared receiver";
	rc->driver_name = "hc16xx-ir";
	rc->input_phys = "hc16xx-ir/input0";
	rc->input_id.bustype = BUS_HOST;
	rc->allowed_protocols = RC_PROTO_BIT_ALL_IR_DECODER;
	rc->rx_resolution = HC_IR_SAMPLE_US;
	rc->min_timeout = HC_IR_TIMEOUT_STEP_US;
	rc->max_timeout = HC_IR_TIMEOUT_MAX_US;
	rc->s_timeout = hc_ir_set_timeout;
	rc->open = hc_ir_open;
	rc->close = hc_ir_close;
	device_property_read_string(dev, "linux,rc-map-name", &map);
	rc->map_name = map;
	result = hc_ir_set_timeout(rc, IR_DEFAULT_TIMEOUT);
	if (result)
		return result;
	platform_set_drvdata(pdev, ir);
	result = devm_rc_register_device(dev, rc);
	if (result)
		return result;
	result = devm_request_irq(dev, ir->irq, hc_ir_interrupt, 0,
				 dev_name(dev), ir);
	if (result)
		return result;
	/* Cleanup order: disable/synchronize IRQ, free IRQ, unregister rc device,
	 * free rc device, then unmap registers. No callback sees a freed rc_dev. */
	result = devm_add_action_or_reset(dev, hc_ir_quiesce, ir);
	if (result)
		return result;
	/* rc registration exposes evdev before request_irq finishes. An early
	 * open must not enable an interrupt with no installed handler. */
	spin_lock_irqsave(&ir->lock, flags);
	ir->ready = true;
	spin_unlock_irqrestore(&ir->lock, flags);
	return 0;
}

static int hc_ir_suspend(struct device *dev)
{
	struct hc_ir *ir = dev_get_drvdata(dev);
	unsigned long flags;

	spin_lock_irqsave(&ir->lock, flags);
	ir->suspended = true;
	hc_ir_disable(ir);
	spin_unlock_irqrestore(&ir->lock, flags);
	hrtimer_cancel(&ir->poll);
	synchronize_irq(ir->irq);
	return 0;
}

static int hc_ir_resume(struct device *dev)
{
	struct hc_ir *ir = dev_get_drvdata(dev);
	unsigned long flags;

	spin_lock_irqsave(&ir->lock, flags);
	ir->suspended = false;
	if (ir->running && !ir->removing)
		hc_ir_enable(ir);
	spin_unlock_irqrestore(&ir->lock, flags);
	if (ir->running && !ir->removing && poll_us)
		hrtimer_start(&ir->poll, us_to_ktime(poll_us), HRTIMER_MODE_REL);
	return 0;
}

static void hc_ir_shutdown(struct platform_device *pdev)
{
	hc_ir_quiesce(platform_get_drvdata(pdev));
}

static DEFINE_SIMPLE_DEV_PM_OPS(hc_ir_pm, hc_ir_suspend, hc_ir_resume);

static const struct of_device_id hc_ir_match[] = {
	{ .compatible = "hichip,hc16xx-irc" },
	{}
};
MODULE_DEVICE_TABLE(of, hc_ir_match);

static struct platform_driver hc_ir_driver = {
	.probe = hc_ir_probe,
	.shutdown = hc_ir_shutdown,
	.driver = {
		.name = "hc16xx-ir",
		.of_match_table = hc_ir_match,
		.pm = pm_sleep_ptr(&hc_ir_pm),
	},
};
module_platform_driver(hc_ir_driver);

MODULE_DESCRIPTION("HiChip HC16xx raw IR receiver port candidate");
MODULE_LICENSE("GPL");
