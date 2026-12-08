// SPDX-License-Identifier: GPL-2.0-only
/*
 * hc16xx-hdmirx: HDMI input of the VF320 projector (HiChip HC16xx / D3100) - bring-up module.
 *
 * Loading the module only maps registers and reads always-on SYS registers. Nothing is
 * powered until "1" is written to /sys/devices/platform/hc16xx-hdmirx/enable. Then a kernel
 * thread: ungates the HRX/VIN clocks, initialises the DesignWare controller and the PHY like
 * the vendor driver (hdmirx_core.c), serves the EDID from the I2C3 slave (only with ddc=1:
 * this moves pads T22/T23 from UART0 to I2C3 and the serial console goes away), waits for
 * +5V on T21, pulses HPD, calibrates the PHY, measures the mode and reports it in "status".
 * With capture=1 the VIN DMA writes every frame (tile mode 0, 32x16, Y + CbCr planes) to
 * physical memory at buf_phys, outside Linux RAM; luxhdmi shows it on the video plane.
 *
 * docs/linux/reverse/HDMI_RX.md has the register map and the vendor-trace evidence.
 */
#include <linux/module.h>
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/miscdevice.h>
#include <linux/poll.h>
#include <linux/uaccess.h>
#include <linux/fs.h>
#include <linux/ioport.h>
#include <linux/mm.h>
#include <linux/platform_device.h>
#include <linux/io.h>
#include <linux/delay.h>
#include <linux/kthread.h>
#include <linux/interrupt.h>
#include <linux/irqdomain.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/timekeeping.h>
#include "hdmirx_core.h"
#include "edid_default.h"
#include "edid_audio720.h"
#include "edid_audio1080.h"
#include "edid_trial1080.h"
#include "hdmirx_ddc.h"
#include "hdmirx_reoffer.h"
#include "hdmirx_present.h"
#include "hdmirx_vin_retry.h"

static bool stream;
module_param(stream, bool, 0444);
MODULE_PARM_DESC(stream, "allow the full experimental capture path after board qualification");
static bool ddc;
module_param(ddc, bool, 0444);
MODULE_PARM_DESC(ddc, "serve the EDID on T22/T23 (I2C3); takes the pads from UART0 (console)");
static bool capture = 1;
module_param(capture, bool, 0444);
MODULE_PARM_DESC(capture, "start the VIN DMA after lock");
#define CAPTURE_PHYS 0x05800000u
static uint buf_phys = CAPTURE_PHYS;
module_param(buf_phys, uint, 0444);
MODULE_PARM_DESC(buf_phys, "physical capture buffer, outside Linux RAM (luxplay window; exclusive)");
/* RAM trial only unless a caller explicitly selects the extended profile. */
static bool trialpcm;
module_param(trialpcm, bool, 0444);
MODULE_PARM_DESC(trialpcm, "Offer stereo LPCM, serve DDC throughout the stream and enable the audio sampler");
static bool trial1080;
module_param(trial1080, bool, 0444);
MODULE_PARM_DESC(trial1080, "enable opt-in 1080p60 via /dev/luxhdmi-1080; normal captures retain the standard EDID");
static bool ddr1080 = true;
module_param(ddr1080, bool, 0644);
MODULE_PARM_DESC(ddr1080, "factory VF320 DDR arbitration for buffered RGB 1080p60; disable at next idle capture or teardown");
static bool vinrecover = true;
module_param(vinrecover, bool, 0444);
MODULE_PARM_DESC(vinrecover, "allow two VIN-only recoveries per burst at buffered 1080p, refill after 120 confirmed clean visible frames");
static bool out420;
module_param(out420, bool, 0444);
MODULE_PARM_DESC(out420, "store 4:2:0 instead of the vendor's 4:2:2");

#define BUF_SIZE	0x01000000u	/* 4 slots of Y + C for up to 1920x1088 4:2:2 */
#define DDC_BASE	0x18818c00u
#define DDC_HWIRQ	43		/* RTOS I2C3_INTR 51 - 8 */
#define VIN_HWIRQ	56		/* RTOS VIN_HDMI_INTR 0x40 - 8 */
#define SYS_INTC_EN1	0x3c		/* intc enable word of hwirq 32..63: drm1 DT reg 2 (0x18800038) + 4 */
#define VIN_INTC_BIT	BIT(VIN_HWIRQ % 32)
#define DDC_FUNC	8

struct edid_event {
	unsigned int us;
	u8 addr, isr, isr1, fcr, hsr, control, after_fcr, after_hsr, after_ctrl, after_isr, after_isr1;
	int offset, tx_first;
	unsigned int rx, tx;
};

/* A register word and the fields of it that a probe or capture changes and restores. */
struct rx_field { u16 off; u32 mask; };

static const struct rx_field vin_cfg[] = {
	{VIN_CFG0, 0xff3f0f7f}, {VIN_CFG1, 0xefff0fff},
	{VIN_RGB_SET, U32_MAX}, {VIN_RGB_C00, U32_MAX},
	{VIN_RGB_C01, U32_MAX}, {VIN_RGB_C10, U32_MAX},
	{VIN_RGB_C12, U32_MAX}, {VIN_RGB_C21, U32_MAX},
	{VIN_Y_O, U32_MAX}, {VIN_C_O, U32_MAX}, {VIN_Y_E, U32_MAX}, {VIN_C_E, U32_MAX},
	{VIN_H_SYNC, 0x1fff1fff}, {VIN_OV_SYNC, 0x1fff1fff}, {VIN_EV_SYNC, 0x1fff1fff},
	{VIN_H_ACT, 0x1fff1fff}, {VIN_OV_ACT, 0x1fff1fff}, {VIN_EV_ACT, 0x1fff1fff}
};
static const struct rx_field reset_fields[] = {
	/* Right-eye addresses, and third/fourth view active windows (T_VIN_HAL). */
	{0x60, U32_MAX}, {0x64, U32_MAX}, {0x68, U32_MAX}, {0x6c, U32_MAX},
	{0x88, 0x1fff1fff}, {0x8c, 0x1fff1fff}
};

/* VIN as a capture found it; restored when the capture ends, with the source's clock. */
struct vin_snapshot {
	u32 cfg[ARRAY_SIZE(vin_cfg)], extra[ARRAY_SIZE(reset_fields)], ctrl;
};

struct hdmirx {
	struct platform_device *pdev;
	void __iomem *sys, *ctrl, *phy, *vin, *i2c;
	void __iomem *de;
	spinlock_t present_lock;
	wait_queue_head_t present_wait, vin_wait;
	struct hrx_present_frame present_frame;
	bool buffered, capture_started, frame_ready, irq_active;
	int vin_virq;
	u32 irq_plane, irq_status;
	u32 irq_calls;			/* vin_irq() calls in the jiffy irq_window */
	unsigned long irq_window;
	u32 irq_burst;			/* calls in a row that began within VIN_IRQ_GAP_NS of a return */
	u64 irq_return;			/* ktime_get_mono_fast_ns() as vin_irq() last returned */
	u32 line_offs;			/* times vin_irq() switched its line off at the intc */
	bool vin_left;			/* VIN may still be enabled or busy: its clocks stay on, and
					 * writer_y is the slot it may still write once it has a clock */
	u32 vin_held;			/* SYS_GATE2 references kept for it (VIN_LIVE_GATES) */
	bool vin_orig_valid;		/* vin_orig still waits to be restored */
	struct vin_snapshot vin_orig;
	u32 writer_y, front_y, shadow_y, presented;
	const char *vin_fault;
	const char *vin_frame_fault;	/* last frame-loop failure, retained through stop and relock */
	int last_probe_error;
	u32 vin_fault_status, vin_fault_now, vin_restarts, vin_recovered;
	int vin_retry_rc;
	struct hrx_vin_retries vin_retries;
	u32 ddr_before[2], ddr_applied[2], ddr_after[2];
	u32 ddr_uses, ddr_active, ddr_apply_ok, ddr_restore_ok;
	bool ddr_vf320;
	struct hrx core;
	struct task_struct *thread;
	struct mutex lock;		/* enable/disable */
	struct mutex clock_lock;	/* prevent register snapshots across clock gating */
	spinlock_t ddc_lock;
	struct mutex ddc_service_lock;
	unsigned long ddc_fast_until;
	unsigned int reoffers, cold_reoffers;
	struct clk *gate_clks[4];
	int virq;
	bool ddc_on, enabled, session, removing;
	bool direct1080, offer_profile; /* Changed only before receiver start; no HPD on ordinary reopen. */
	u8 saved_pin[3];
	u32 saved_gate0, saved_gate2;
	u8 edid[256];
	unsigned long ddc_irqs, ddc_reads, ddc_bytes;
	/* state for "status" */
	const char *state;
	unsigned long connects, losses;
	u32 vin_w, vin_h, y_phys, c_phys, plane_size, vin_count;
	int vin_on;
	char last[640], diag[640], controls[1536];
	unsigned long diag_deadline;
	struct hrx_cold_training *cold_calibration; /* receiver worker, only inside powered PHY calibration */
	unsigned int training_granted;
	unsigned long frame_at, stop_at, idle_at, vin_restored_at, audio_restored_at;
	bool mode_valid;
	u32 dropped;
	struct hrx_audio audio;
	u32 saved_pcm_mute;
	spinlock_t audio_lock; /* cached observations; sysfs never reads a gated receiver */
	wait_queue_head_t fifo_wait;
	bool fifo_pending, fifo_fault_only;
	u32 fifo_pulses, fifo_epoch;
	unsigned long fifo_deadline, fifo_next;
	int fifo_result;
	u32 fifo_status[2], fifo_irq[2];
	struct vf_ddc diag_ddc;
	int stream_ddc_error;
	struct edid_event trace[24], *current_event;
	unsigned int trace_count;
};

static struct hdmirx *g;

static int factor_q4(int f) { return f == 1 ? 5 : f == 2 ? 6 : f == 3 ? 8 : 4; }

/* ---------------- register access for the core (physical -> mapping) ---------------- */

static void __iomem *map(struct hdmirx *d, u32 pa)
{
	if (pa >= HRX_SYS && pa < HRX_SYS + 0x2000)
		return d->sys + (pa - HRX_SYS);
	if (pa >= HRX_CTRL && pa < HRX_CTRL + 0x2000)
		return d->ctrl + (pa - HRX_CTRL);
	if (pa >= HRX_PHY && pa < HRX_PHY + 0x200)
		return d->phy + (pa - HRX_PHY);
	if (pa >= HRX_VIN && pa < HRX_VIN + 0x100)
		return d->vin + (pa - HRX_VIN);
	WARN_ONCE(1, "hdmirx: unmapped register %08x\n", pa);
	return NULL;
}

static u32 o_rd(void *c, u32 pa) { void __iomem *a = map(c, pa); return a ? readl(a) : 0; }
static u16 o_rd16(void *c, u32 pa) { void __iomem *a = map(c, pa); return a ? readw(a) : 0; }
static void o_wr(void *c, u32 pa, u32 v) { void __iomem *a = map(c, pa); if (a) writel(v, a); }
static void o_wr8(void *c, u32 pa, u8 v) { void __iomem *a = map(c, pa); if (a) writeb(v, a); }

static void o_delay(void *c, unsigned int us)
{
	if (us < 20)
		udelay(us);
	else if (us < 20000)
		usleep_range(us, us + us / 8 + 10);
	else
		msleep(us / 1000);
}

static int o_cancel(void *c)
{
	struct hdmirx *d = c;
	if (current == READ_ONCE(d->thread) && d->cold_calibration &&
	    time_after_eq(jiffies, d->cold_calibration->initial) &&
	    !(readl(d->phy + PHY_STS) & 2)) {
		d->cold_calibration->clock = 0;
		return 1;
	}
	return (d->diag_deadline && time_after_eq(jiffies, d->diag_deadline)) ||
		(current == READ_ONCE(d->thread) &&
		 (kthread_should_stop() || READ_ONCE(d->stream_ddc_error)));
}

static void o_log(void *c, const char *msg, u32 a, u32 b)
{
	struct hdmirx *d = c;

	snprintf(d->last, sizeof(d->last), msg, a, b);
	pr_info("%s\n", d->last);
}

/* SYS 0x80/0x84 hold the reset bits of every block (F-SYS-7). Each read-modify-write runs
 * with interrupts off under one lock, so this driver's updates are atomic; other drivers
 * that RMW the same words need the same lock (or a shared accessor) to be fully safe. */
static DEFINE_SPINLOCK(sys_lock);

static void sys_rmw(struct hdmirx *d, u32 off, u32 clr, u32 set)
{
	unsigned long flags;

	spin_lock_irqsave(&sys_lock, flags);
	writel((readl(d->sys + off) & ~clr) | set, d->sys + off);
	spin_unlock_irqrestore(&sys_lock, flags);
}

static void o_sys_rmw(void *c, u32 pa, u32 clr, u32 set)
{
	struct hdmirx *d = c;

	if (WARN_ONCE(pa < HRX_SYS || pa >= HRX_SYS + 0x2000, "hdmirx: SYS RMW %08x\n", pa))
		return;
	sys_rmw(d, pa - HRX_SYS, clr, set);
}

static const struct hrx_ops ops = { o_rd, o_rd16, o_wr, o_wr8, o_delay, o_cancel, o_log, o_sys_rmw };

/* The drm1 DT describes audio bits 16..26 in SYS_GATE2. Register the missing
 * receive clocks with CCF so its global enable lock serializes gate-word
 * updates with snd-vf320. Only acquire gates that were closed on entry.
 * Nested VIN/EDID/link scopes are serialized by clock_lock; an outer scope
 * keeps each of its clocks enabled until its workers finish and join. */
static const struct {
	const char *name;
	u16 offset;
	u8 bit;
} rx_gates[] = {
	{ "vf-hdmi-vin", SYS_GATE2, 9 }, { "vf-hdmi-rx", SYS_GATE2, 11 },
	{ "vf-hdmi-iaudio", SYS_GATE2, 12 }, { "vf-hdmi-ddc", SYS_GATE0, 27 }
};

static void unregister_gates(struct hdmirx *d)
{
	for (int i = ARRAY_SIZE(rx_gates) - 1; i >= 0; i--)
		if (!IS_ERR_OR_NULL(d->gate_clks[i]))
			clk_unregister_gate(d->gate_clks[i]);
}

static int register_gates(struct hdmirx *d)
{
	for (size_t i = 0; i < ARRAY_SIZE(rx_gates); i++) {
		d->gate_clks[i] = clk_register_gate(&d->pdev->dev, rx_gates[i].name,
			NULL, CLK_IGNORE_UNUSED, d->sys + rx_gates[i].offset,
			rx_gates[i].bit, CLK_GATE_SET_TO_DISABLE, NULL);
		if (IS_ERR(d->gate_clks[i]))
			return PTR_ERR(d->gate_clks[i]);
	}
	return 0;
}

static void release_gates(struct hdmirx *d, u32 saved)
{
	for (int i = ARRAY_SIZE(rx_gates) - 1; i >= 0; i--)
		if (saved & BIT(rx_gates[i].bit))
			clk_disable_unprepare(d->gate_clks[i]);
}

static int acquire_gates(struct hdmirx *d, u32 saved)
{
	u32 acquired = 0;

	for (size_t i = 0; i < ARRAY_SIZE(rx_gates); i++) {
		u32 bit = BIT(rx_gates[i].bit);
		int rc;

		if (!(saved & bit))
			continue;
		rc = clk_prepare_enable(d->gate_clks[i]);
		if (rc) {
			release_gates(d, acquired);
			return rc;
		}
		acquired |= bit;
	}
	return 0;
}

/* Clocks a VIN that may still run needs: its own (VID_HDMI) and the receiver's, which carries
 * its pixel clock. The vendor never gates a running VIN; neither does this driver. */
#define VIN_LIVE_GATES	(BIT(9) | BIT(11))

/* Gates of one scope (capture, link probe, EDID lease): those of `mask` that are closed on entry
 * are acquired, and references kept for a VIN left running pass to the scope as they are. */
static int take_gates(struct hdmirx *d, u32 off, u32 mask, u32 *owned)
{
	u32 held = off == SYS_GATE2 ? d->vin_held & mask : 0;
	u32 closed = readl(d->sys + off) & mask & ~held;
	int rc = acquire_gates(d, closed);

	*owned = 0;
	if (rc)
		return rc;
	d->vin_held &= ~held;
	*owned = closed | held;
	return 0;
}

/* End of a scope. While VIN may still be enabled or busy (stopped without a pixel clock) its
 * clocks are not gated: the references move to vin_held until VIN is found disabled and idle. */
static void put_gates(struct hdmirx *d, u32 owned)
{
	u32 keep = d->vin_left ? owned & VIN_LIVE_GATES : 0;

	d->vin_held |= keep;
	release_gates(d, owned & ~keep);
}

/* ---------------- DDC slave on I2C3 (SDK drivers/i2c/hdmi_i2c_slave.c, bounded) ---------------- */

#define I2C_HCR		0x00
#define I2C_HSR		0x01	/* bit1 fifo_full */
#define I2C_IER		0x02	/* bit4 slave select, bit5 stop */
#define I2C_ISR		0x03	/* W1C */
#define I2C_SAR		0x04	/* 7:1 own address */
#define I2C_HPCC	0x06
#define I2C_LPCC	0x07
#define I2C_FCR		0x0c	/* 5:0 byte count, bit7 flush */
#define I2C_DEVCTL	0x0d	/* bit5 slave_ddc_en, bit6 slave_send_data_en */
#define I2C_EDDC	0x0e
#define I2C_DATA	0x10
#define I2C_ADDR_GOT	0x11
#define I2C_IER1	0x20	/* bit0 fifo trigger */
#define I2C_ISR1	0x21	/* W1C bit0 */
#define I2C_FIFO_TRG	0x22

static inline u8 ib(struct hdmirx *d, u32 r) { return readb(d->i2c + r); }
static inline void ob(struct hdmirx *d, u32 r, u8 v) { writeb(v, d->i2c + r); }

/* The source is serviced by polling; reserving hwirq 43 NO_AUTOEN prevents
 * another driver from unmasking this interrupt during DDC ownership. */
static irqreturn_t ddc_irq(int irq, void *arg)
{
	return IRQ_NONE;
}

static void ddc_reset(struct hdmirx *d)		/* hc_hdmi_i2cs_deinit: SYS84 bit 12 pulse */
{
	sys_rmw(d, SYS_RESET, 0, 1u << 12);
	usleep_range(1000, 1200);
	sys_rmw(d, SYS_RESET, 1u << 12, 0);
}

static int ddc_start(struct hdmirx *d)
{
	struct device_node *np;
	struct irq_domain *dom;

	if (d->ddc_on)
		return 0;
	np = of_find_compatible_node(NULL, NULL, "hichip,generic-intc");
	dom = np ? irq_find_host(np) : NULL;
	of_node_put(np);
	d->virq = dom ? irq_create_mapping(dom, DDC_HWIRQ) : 0;
	if (d->virq <= 0 || request_irq(d->virq, ddc_irq, IRQF_NO_AUTOEN, "hdmirx-ddc", d)) {
		dev_err(&d->pdev->dev, "DDC IRQ %d not available\n", DDC_HWIRQ);
		d->virq = 0;
		return -ENODEV;
	}
	if (acquire_gates(d, d->saved_gate0)) {
		free_irq(d->virq, d);
		return -EIO;
	}
	if (readl(d->sys + SYS_GATE0) & HRX_DDC_GATE0) {
		release_gates(d, d->saved_gate0);
		free_irq(d->virq, d);
		return -EIO;
	}
	hrx_pinmux(&d->core, PAD_T22, DDC_FUNC);	/* console UART0 is gone from here */
	hrx_pinmux(&d->core, PAD_T23, DDC_FUNC);
	ob(d, I2C_IER, 0);				/* hc_hdmi_i2cs_init */
	ob(d, I2C_HCR, ib(d, I2C_HCR) & ~0x80);
	ob(d, I2C_SAR, 0x50 << 1);
	ob(d, I2C_EDDC, 0x60);
	ob(d, I2C_DEVCTL, ib(d, I2C_DEVCTL) | 0x20);
	ob(d, I2C_HPCC, 2);
	ob(d, I2C_LPCC, 2);
	ob(d, I2C_FIFO_TRG, (ib(d, I2C_FIFO_TRG) & ~0x3f) | 0x0f);
	ob(d, I2C_IER1, ib(d, I2C_IER1) | 1);
	ob(d, I2C_IER, ib(d, I2C_IER) | 0x30);
	d->ddc_on = true;
	return 0;
}

static void ddc_stop(struct hdmirx *d)
{
	if (!d->ddc_on)
		return;
	ob(d, I2C_IER, 0);
	ob(d, I2C_IER1, 0);
	free_irq(d->virq, d);
	ddc_reset(d);
	hrx_pinmux(&d->core, PAD_T22, d->saved_pin[1]);	/* console back */
	hrx_pinmux(&d->core, PAD_T23, d->saved_pin[2]);
	release_gates(d, d->saved_gate0);
	d->ddc_on = false;
}

/* ---------------- receiver thread ---------------- */

static int edid_probe(struct hdmirx *d, bool gpio_hpd);
static int link_probe(struct hdmirx *d, const char *name, unsigned long relock_until,
		      struct hrx_cold_training *training);

static void set_edid_hpd(struct hdmirx *d, int high)
{
	hrx_hpd(&d->core, high);
	hrx_pinmux(&d->core, PAD_T21, high ? 0 : 3);
}

/* The EDID lease already holds the clocks, pins and current profile. Only
 * restart its slave FIFO while HPD is low. Resume polling before the edge
 * so the source can immediately read the same 256 bytes from offset zero. */
static int reoffer_edid(struct hdmirx *d)
{
	int rc = 0;

	d->state = "negotiating";
	d->reoffers++;
	set_edid_hpd(d, 0);
	msleep(100);
	mutex_lock(&d->ddc_service_lock);
	if (!o_cancel(d)) {
		rc = vf_ddc_disable(&d->diag_ddc);
		if (!rc)
			rc = vf_ddc_enable(&d->diag_ddc);
		if (rc)
			WRITE_ONCE(d->stream_ddc_error, rc);
		WRITE_ONCE(d->ddc_fast_until, (jiffies + msecs_to_jiffies(850)) ?: 1);
	}
	mutex_unlock(&d->ddc_service_lock);
	set_edid_hpd(d, 1);
	return rc;
}

static void run_stream(struct hdmirx *d, bool offered)
{
	unsigned int attempts = 0;
	unsigned long relock_until = 0, started = jiffies;
	struct hrx_cold_training training = { .initial = (started + msecs_to_jiffies(6000)) ?: 1 };
	const char *reason = "cancelled";
	struct hrx_reoffer reoffer = {};
	int ret = 0;

	while (!o_cancel(d)) {
		u32 frames;
		unsigned long probe_until = relock_until ?: hrx_training_until(&training);

		if (!hrx_5v(&d->core)) { reason = "5v-low"; break; }
		if (time_after_eq(jiffies, probe_until)) {
			if (!relock_until && ret == -ENOLINK && trialpcm && offered && d->ddc_on &&
			    hrx_training_reoffer(&reoffer, &training, msecs_to_jiffies(6000))) {
				d->cold_reoffers++;
				if (reoffer_edid(d)) {
					reason = "ddc-error";
					break;
				}
				continue;
			}
			reason = relock_until ? "deadline" : "initial-deadline";
			break;
		}
		d->mode_valid = false;
		d->vin_count = 0;
		d->state = "acquiring";
		attempts++;
		if (reoffer.state == HRX_WAIT_REOFFER && time_before(reoffer.due, probe_until))
			probe_until = reoffer.due ?: 1;
		ret = link_probe(d, "vin-stream", probe_until,
				 !relock_until && trialpcm && offered ? &training : NULL);
		if (o_cancel(d)) break;
		if (ret < 0)
			WRITE_ONCE(d->last_probe_error, ret);
		if (!hrx_5v(&d->core)) { reason = "5v-low"; break; }
		if (ret == -EIO || ret == -EBUSY || ret == -EINVAL) {
			reason = "hardware-error";
			break; /* register restoration or ownership error */
		}
		if (!d->mode_valid && !offered) {
			/* Many sources already transmit the advertised mode; pulsing HPD
			 * in that case would discard the selected host framebuffer. */
			d->state = "negotiating";
			offered = true;
			if (edid_probe(d, false)) {
				d->state = "ddc-error";
				reason = "ddc-error";
				break;
			}
			training = (struct hrx_cold_training){ .initial = (jiffies + msecs_to_jiffies(6000)) ?: 1 };
			continue;
		}
		/* A source can leave +5V and EDID live for seconds while its
		 * desktop is reconfiguring the transmitter. Keep serving that
		 * EDID within the viewer's 15 s frame watchdog. A few sporadic
		 * frames must not restart the entire recovery interval. */
		frames = READ_ONCE(d->vin_count);
		if (frames && (!relock_until || frames > 120))
			relock_until = (jiffies + msecs_to_jiffies(12000)) ?: 1;
		if (time_after_eq(jiffies, relock_until ?: hrx_training_until(&training)))
			continue; /* Handle expiry once, including the bounded cold reoffer above. */
		if (trialpcm && offered && d->ddc_on) {
			bool cold = hrx_cold_reoffer_due(&reoffer, jiffies,
				training.initial - msecs_to_jiffies(4000),
				training.initial - msecs_to_jiffies(2000),
				d->mode_valid || frames, ret == -ENOLINK);
			if (cold) d->cold_reoffers++;
			if ((cold || hrx_reoffer_due(&reoffer, jiffies, msecs_to_jiffies(3000), frames)) &&
			    reoffer_edid(d)) {
				d->state = "ddc-error";
				reason = "ddc-error";
				break;
			}
		}
		d->state = "relocking";
		d->losses++;
		msleep(100);
	}
	/* The outer EDID lease writes its own diagnostic when it releases the
	 * pins. Retain the terminal PHY/VIN result and deadline for status. */
	scnprintf(d->last, sizeof(d->last),
		  "exit=%s attempts=%u rc=%d frames=%u elapsed_ms=%u grace_ms=%u %s",
		  reason, attempts, ret, READ_ONCE(d->vin_count), jiffies_to_msecs(jiffies - started),
		  relock_until && time_before(jiffies, relock_until) ?
		  jiffies_to_msecs(relock_until - jiffies) : 0, d->diag);
}

static int rx_thread(void *arg)
{
	struct hdmirx *d = arg;

	mutex_lock(&d->clock_lock);
	WRITE_ONCE(d->stream_ddc_error, 0);
	WRITE_ONCE(d->ddc_fast_until, 0);
	d->reoffers = 0;
	d->cold_reoffers = 0;
	spin_lock(&d->audio_lock);
	d->fifo_pending = false;
	d->fifo_next = jiffies;
	d->fifo_epoch = d->fifo_pulses = d->fifo_result = 0;
	memset(d->fifo_status, 0, sizeof(d->fifo_status));
	memset(d->fifo_irq, 0, sizeof(d->fifo_irq));
	spin_unlock(&d->audio_lock);
	d->training_granted = 0;
	d->vin_restarts = d->vin_recovered = 0;
	d->vin_retries = (struct hrx_vin_retries){};
	d->vin_fault = "none";
	WRITE_ONCE(d->vin_frame_fault, NULL);
	WRITE_ONCE(d->last_probe_error, 0);
	d->vin_fault_status = d->vin_fault_now = 0;
	d->vin_retry_rc = 0;
	if (d->offer_profile || trialpcm) {
		d->state = "negotiating";
		if (edid_probe(d, false)) {
			d->state = "ddc-error";
			goto finished;
		}
		d->offer_profile = false;
		/* In PCM mode run_stream took place within the DDC lease. */
		if (!trialpcm)
			run_stream(d, true);
	} else {
		run_stream(d, false);
	}
finished:
	if (strcmp(d->state, "ddc-error"))
		d->state = kthread_should_stop() ? "stopping" : "no-signal";
	mutex_unlock(&d->clock_lock);
	while (!kthread_should_stop())
		msleep(20);
	d->state = "off";
	return 0;
}

/* ---------------- sysfs ---------------- */

static ssize_t enable_show(struct device *dev, struct device_attribute *a, char *buf)
{
	return sysfs_emit(buf, "%d\n", g->enabled);
}

/* Called with g->lock held. */
static int set_enabled(bool on, bool direct1080)
{
	if (on && g->removing) return -ENODEV;
	if (on && !g->enabled) {
		if (!stream || !capture || !ddc || out420) return -EOPNOTSUPP;
		if (capture && buf_phys != CAPTURE_PHYS)
			return -EINVAL;
		if (capture && region_intersects(buf_phys, BUF_SIZE, IORESOURCE_SYSTEM_RAM, IORES_DESC_NONE) != REGION_DISJOINT)
			return -EBUSY;
		if (g->direct1080 != direct1080) {
			g->direct1080 = direct1080;
			g->offer_profile = true;
		}
		/* The preceding owner may have been the sysfs streaming control,
		 * which has no session_release callback. */
		spin_lock(&g->present_lock);
		g->buffered = false;
		g->frame_ready = false;
		g->capture_started = false;
		spin_unlock(&g->present_lock);
		g->thread = kthread_create(rx_thread, g, "hdmirx");
		if (IS_ERR(g->thread))
			return PTR_ERR(g->thread);
		wake_up_process(g->thread);
		g->enabled = true;
	} else if (!on && g->enabled) {
		kthread_stop(g->thread);
		g->thread = NULL;
		g->enabled = false;
	}
	return 0;
}

static ssize_t enable_store(struct device *dev, struct device_attribute *a, const char *buf, size_t n)
{
	bool on;
	int ret = kstrtobool(buf, &on);
	if (ret) return ret;
	mutex_lock(&g->lock);
	ret = g->session ? -EBUSY : set_enabled(on, false);
	mutex_unlock(&g->lock);
	return ret ? ret : n;
}
static DEVICE_ATTR_RW(enable);

static ssize_t status_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct hrx *h = &g->core;
	u32 gate2 = readl(g->sys + SYS_GATE2);
	bool clk = !(gate2 & HRX_GATE2_BITS);
	typeof(g->audio) a;
	u32 pulses, epoch, fifo[2], irq[2];
	int fifo_rc;

	spin_lock(&g->audio_lock);
	a = g->audio;
	pulses = g->fifo_pulses;
	epoch = g->fifo_epoch;
	fifo_rc = g->fifo_result;
	memcpy(fifo, g->fifo_status, sizeof(fifo));
	memcpy(irq, g->fifo_irq, sizeof(irq));
	spin_unlock(&g->audio_lock);

	return sysfs_emit(buf,
		"state=%s\nplugged=%u\nstream=%d\nddc=%d\nclocks=%d\nwidth=%u\nheight=%u\ninterlaced=%u\n"
		"direct1080=%u\nfps_milli=%u\nhtotal=%u\nvtotal=%u\nhofs=%u\nvofs=%u\nhsync=%u\nvsync=%u\n"
		"hpol=%u\nvpol=%u\ntmds_class=%d\ntmds_khz=%u\ndeep_factor_q=%d\neq_profile=%d\n"
		"audio_cts=%u\naudio_n=%u\naudio_rate=%u\naudio_info_header=%08x\naudio_info_payload=%08x\naudio_sample_status=%08x\naudio_pcm48=%u\n"
		"audio_fifo_resyncs=%u\naudio_fifo_epoch=%u\naudio_fifo_rc=%d\naudio_fifo_live=%08x\naudio_fifo_status=%08x/%08x\naudio_fifo_irq=%08x/%08x\n"
		"dvi=%d\nvic=%d\ncfmt=%d\navi_pb=%08x\nconnects=%lu\nlosses=%lu\nreoffers=%u\ncold_reoffers=%u\ntraining_granted=%u\n"
		"vin=%d\nvin_width=%u\nvin_height=%u\nvin_y=%08x\nvin_c=%08x\nvin_plane=%u\n"
		"vin_format=%s\nvin_count=%08x\nvin_dropped=%u\n"
		"vin_buffered=%u\nvin_writer=%08x\nde_active_y=%08x\nde_shadow_y=%08x\nvin_presented=%u\n"
		"vin_fault=%s\nvin_fault_status=%08x\nvin_fault_now=%08x\n"
		"vin_frame_fault=%s\nlast_probe_error=%d\n"
		"vin_restarts=%u\nvin_recovered=%u\nvin_retry_rc=%d\n"
		"vin_left=%u\nvin_held=%08x\nvin_orig_pending=%u\nvin_line_offs=%u\n"
		"vin_burst_used=%u\nvin_clean_frames=%u\nvin_refills=%u\n"
		"ddr_uses=%u\nddr_active=%u\nddr_apply_ok=%u\nddr_restore_ok=%u\n"
		"ddr_before=%08x,%08x\nddr_applied=%08x,%08x\nddr_after=%08x,%08x\n"
		"ddc_irqs=%lu\nddc_reads=%lu\nddc_bytes=%lu\nlast=%s\n",
		g->state, (readl(g->sys + SYS_GPIO3_IN) >> PAD_T21) & 1, stream && ddc && capture && !out420, g->ddc_on, clk,
		h->t.hact, h->t.vact, h->t.ilace, g->direct1080, h->t.fps_milli, h->t.htot, h->t.vtot, h->t.hofs,
		h->t.vofs, h->t.hsync, h->t.vsync, h->t.hpol, h->t.vpol, h->phy_clk, h->t.tmds_khz,
		(int)factor_q4(h->phy_factor), h->eq_profile, a.cts, a.n, a.rate, a.header, a.payload, a.sample_status, a.pcm48,
		pulses, epoch, fifo_rc, a.fifo_status, fifo[0], fifo[1], irq[0], irq[1], h->dvi, h->vic,
		h->cfmt, h->avi_pb, g->connects, g->losses, g->reoffers, g->cold_reoffers, g->training_granted,
		g->vin_on, g->vin_w, g->vin_h,
		g->y_phys, g->c_phys, g->plane_size, out420 ? "tile0-420" : "tile0-422",
		g->vin_on ? READ_ONCE(g->vin_count) : 0, g->dropped, g->buffered,
		g->writer_y, g->front_y, g->shadow_y, g->presented,
		g->vin_fault ?: "none", g->vin_fault_status, g->vin_fault_now,
		READ_ONCE(g->vin_frame_fault) ?: "none", READ_ONCE(g->last_probe_error),
		g->vin_restarts, g->vin_recovered, g->vin_retry_rc,
		g->vin_left, g->vin_held, g->vin_orig_valid, g->line_offs, g->vin_retries.burst_used,
		g->vin_retries.clean_frames, g->vin_retries.refills,
		g->ddr_uses, g->ddr_active, g->ddr_apply_ok, g->ddr_restore_ok, g->ddr_before[0], g->ddr_before[1],
		g->ddr_applied[0], g->ddr_applied[1], g->ddr_after[0], g->ddr_after[1], g->ddc_irqs, g->ddc_reads,
		g->ddc_bytes, g->last);
}
static DEVICE_ATTR_RO(status);

/* register snapshot; only while the clocks run (clock-gated MMIO can wedge the SoC) */
static ssize_t regs_show(struct device *dev, struct device_attribute *a, char *buf)
{
	static const u16 c_off[] = { DW_SETUP_CTRL, DW_PLL_LCK_STS, DW_MD_HT1, DW_MD_VTL,
		DW_MD_HACT_PX, DW_MD_VAL, DW_MD_STS };
	static const u16 p_off[] = { PHY_STS, PHY_CLKDET, PHY_REFCNT, PHY_LOCK_B4, PHY_LOCK_B8 };
	static const u16 v_off[] = { VIN_CNTR, VIN_INT_EN, VIN_INT_STS, VIN_Y_O, VIN_C_O };
	ssize_t n = 0;
	unsigned int i;

	mutex_lock(&g->clock_lock);
	if (readl(g->sys + SYS_GATE2) & HRX_GATE2_BITS) {
		mutex_unlock(&g->clock_lock);
		return sysfs_emit(buf, "clocks gated\n");
	}
	for (i = 0; i < ARRAY_SIZE(c_off); i++)
		n += sysfs_emit_at(buf, n, "ctrl+%03x %08x\n", c_off[i], readl(g->ctrl + c_off[i]));
	for (i = 0; i < ARRAY_SIZE(p_off); i++)
		n += sysfs_emit_at(buf, n, "phy+%02x %08x\n", p_off[i], readl(g->phy + p_off[i]));
	/* VIN only while the PHY reports a pixel clock: an access without one can stall the CPU */
	if (!hrx_vin_clock(&g->core))
		n += sysfs_emit_at(buf, n, "vin not read: no pixel clock\n");
	else
		for (i = 0; i < ARRAY_SIZE(v_off); i++)
			n += sysfs_emit_at(buf, n, "vin+%02x %08x\n", v_off[i], readl(g->vin + v_off[i]));
	mutex_unlock(&g->clock_lock);
	return n;
}
static DEVICE_ATTR_RO(regs);

static ssize_t edid_read(struct file *f, struct kobject *k, const struct bin_attribute *a,
			 char *buf, loff_t off, size_t n)
{
	return memory_read_from_buffer(buf, n, &off, g->edid, sizeof(g->edid));
}

static ssize_t edid_write(struct file *f, struct kobject *k, const struct bin_attribute *a,
			  char *buf, loff_t off, size_t n)
{
	unsigned long fl;

	if (off != 0 || (n != 128 && n != 256))
		return -EINVAL;
	spin_lock_irqsave(&g->ddc_lock, fl);
	memset(g->edid, 0xff, sizeof(g->edid));
	memcpy(g->edid, buf, n);
	spin_unlock_irqrestore(&g->ddc_lock, fl);
	return n;	/* takes effect at the next HPD pulse (re-plug or enable) */
}
static const BIN_ATTR_RW(edid, 256);

static unsigned char diag_ddc_read(void *context, unsigned int reg)
{
	struct hdmirx *d = context;
	u8 value = ib(d, reg);
	if (reg == I2C_DATA && d->current_event) {
		d->current_event->offset = value;
		d->current_event->rx++;
	}
	return value;
}

static void diag_ddc_write(void *context, unsigned int reg, unsigned char val)
{
	struct hdmirx *d = context;
	if (reg == I2C_DATA && d->current_event) {
		if (!d->current_event->tx) d->current_event->tx_first = val;
		d->current_event->tx++;
	}
	ob(d, reg, val);
}

static const struct vf_ddc_ops diag_ddc_ops = { diag_ddc_read, diag_ddc_write };

static int service_edid(struct hdmirx *d, u8 pending, u8 pending1, u64 start)
{
	struct edid_event *ev = NULL;
	int ret;
	if (d->trace_count < ARRAY_SIZE(d->trace)) {
		ev = &d->trace[d->trace_count++];
		*ev = (struct edid_event){ .offset = -1, .tx_first = -1 };
		ev->us = (unsigned int)div_u64(ktime_get_ns() - start, 1000);
		ev->addr = ib(d, I2C_ADDR_GOT);
		ev->isr = pending; ev->isr1 = pending1;
		ev->fcr = ib(d, I2C_FCR); ev->hsr = ib(d, I2C_HSR); ev->control = ib(d, I2C_DEVCTL);
		d->current_event = ev;
	}
	ret = vf_ddc_irq(&d->diag_ddc);
	d->current_event = NULL;
	if (ev) {
		ev->after_fcr = ib(d, I2C_FCR); ev->after_hsr = ib(d, I2C_HSR);
		ev->after_ctrl = ib(d, I2C_DEVCTL);
		ev->after_isr = ib(d, I2C_ISR); ev->after_isr1 = ib(d, I2C_ISR1);
	}
	return ret;
}

static ssize_t events_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	ssize_t n = 0;
	mutex_lock(&g->lock);
	n += sysfs_emit_at(buf, n, "us address isr/isr1 fcr/hsr/ctrl rx:offset tx:first after-fcr/hsr/ctrl/isr/isr1\n");
	for (unsigned int i = 0; i < g->trace_count; i++) {
		const struct edid_event *e = &g->trace[i];
		n += sysfs_emit_at(buf, n, "%u %02x %02x/%02x %02x/%02x/%02x %u:%d %u:%d %02x/%02x/%02x/%02x/%02x\n",
				e->us, e->addr, e->isr, e->isr1, e->fcr, e->hsr, e->control,
				e->rx, e->offset, e->tx, e->tx_first, e->after_fcr, e->after_hsr,
				e->after_ctrl, e->after_isr, e->after_isr1);
	}
	mutex_unlock(&g->lock);
	return n;
}
static DEVICE_ATTR_RO(events);

/* During audio negotiation NVIDIA reads the extension again after activating
 * HDMI. Keep the DDC pins owned until this worker has been stopped and joined. */
static int stream_ddc(void *context)
{
	struct hdmirx *d = context;
	unsigned int burst = 0;
	unsigned long burst_until = 0;

	while (!kthread_should_stop()) {
		unsigned long fast_until;
		int rc;
		mutex_lock(&d->ddc_service_lock);
		rc = vf_ddc_irq(&d->diag_ddc);
		mutex_unlock(&d->ddc_service_lock);
		if (rc < 0) {
			WRITE_ONCE(d->stream_ddc_error, rc);
			break;
		}
		/* An EDID read may start well after hotplug. The FIFO can run dry
		 * between scheduler sleeps. Keep a short polling window while the
		 * source is exchanging bytes, including reads after initial training. */
		if (rc)
			burst_until = (jiffies + msecs_to_jiffies(20)) ?: 1;
		if (rc && ++burst < 64) {
			cond_resched();
			continue;
		}
		burst = 0;
		fast_until = READ_ONCE(d->ddc_fast_until);
		if ((fast_until && time_before(jiffies, fast_until)) ||
		    (burst_until && time_before(jiffies, burst_until))) {
			udelay(3);
			cond_resched();
		} else {
			burst_until = 0;
			usleep_range(70, 140);
		}
	}
	while (!kthread_should_stop())
		msleep(10);
	return 0;
}

/* Scoped EDID probe. The source chooses whether and how much EDID to read. Use the
 * SDK slave register setup and HPD pulse, but poll pending status in process context:
 * an unacknowledged interrupt therefore cannot starve this single-core system. */
static int edid_probe(struct hdmirx *d, bool gpio_hpd)
{
	unsigned long deadline, fast_end, reads = 0, bytes = 0;
	u64 start;
	u32 setup, gate, mux, irq_mask = BIT(11); /* I2C3 hwirq 43, SYS IRQ enable bank 1 */
	unsigned int serviced = 0, samples = 0, scl_changes = 0, sda_changes = 0;
	unsigned int pins_pre = 0, pins_low = 0, pins_post = 0, pins_end = 0, last_pins = 0;
	u32 dir, latch, low_setup = 0, high_setup = 0, sl_mux = 0;
	u8 bus = 0, addr = 0, irq0 = 0, irq1 = 0;
	int ret;
	bool restored = true;

	d->trace_count = 0;
	if (!ddc || !hrx_5v(&d->core)) return -ENOLINK;
	ret = vf_ddc_init(&d->diag_ddc, &diag_ddc_ops, d);
	if (ret) return ret;
	if (d->direct1080) {
		ret = vf_ddc_set_edid(&d->diag_ddc, trialpcm ? hdmirx_audio1080_edid : hdmirx_trial1080_edid, 256);
	} else {
		unsigned long flags;
		u8 snapshot[256];
		spin_lock_irqsave(&d->ddc_lock, flags);
		memcpy(snapshot, d->edid, sizeof(snapshot));
		spin_unlock_irqrestore(&d->ddc_lock, flags);
		ret = vf_ddc_set_edid(&d->diag_ddc, snapshot, snapshot[126] ? 256 : 128);
	}
	if (ret) return ret;
	if ((readl(d->sys + 0x3c) & irq_mask) || !(readl(d->sys + 0x94) & BIT(18)))
		return -EBUSY;
	d->saved_gate0 = readl(d->sys + SYS_GATE0) & HRX_DDC_GATE0;
	mux = readl(d->sys + SYS_PINMUX_T + 20);
	dir = readl(d->sys + 0x358) & BIT(PAD_T21);
	latch = readl(d->sys + 0x354) & BIT(PAD_T21);
	if (gpio_hpd && (dir || ((mux >> 8) & 0xff))) return -EBUSY;
	for (int i = 0; i < 3; i++)
		d->saved_pin[i] = (u8)(mux >> ((i + 1) * 8));
	ret = take_gates(d, SYS_GATE2, HRX_GATE2_BITS, &gate);
	if (ret)
		return ret;
	if (readl(d->sys + SYS_GATE2) & HRX_GATE2_BITS) {
		ret = -EIO;
		goto restore_gates;
	}
	usleep_range(100, 200);
	setup = readl(d->ctrl + DW_SETUP_CTRL);
	ret = ddc_start(d);
	if (ret) goto restore_gates;
	if (readl(d->sys + 0x3c) & irq_mask) {
		ret = -EBUSY;
		goto stop;
	}
	ret = vf_ddc_enable(&d->diag_ddc);
	if (ret) goto stop;
	pins_pre = (readl(d->sys + SYS_GPIO3_IN) >> PAD_T21) & 7;
	sl_mux = readl(d->sys + SYS_PINMUX_T + 20);
	if (gpio_hpd) {
		/* Sole GPIO drive is LOW. Release to the board pull-up by returning to input. */
		sys_rmw(d, 0x354, BIT(PAD_T21), 0);
		sys_rmw(d, 0x358, 0, BIT(PAD_T21));
	} else {
		set_edid_hpd(d, 0);
	}
	msleep(100);
	low_setup = readl(d->ctrl + DW_SETUP_CTRL);
	pins_low = (readl(d->sys + SYS_GPIO3_IN) >> PAD_T21) & 7;
	if (gpio_hpd) {
		sys_rmw(d, 0x358, BIT(PAD_T21), 0);
		sys_rmw(d, 0x354, BIT(PAD_T21), latch);
	} else {
		set_edid_hpd(d, 1);
	}
	start = ktime_get_ns();
	high_setup = readl(d->ctrl + DW_SETUP_CTRL);
	pins_post = last_pins = (readl(d->sys + SYS_GPIO3_IN) >> PAD_T21) & 7;
	fast_end = jiffies + msecs_to_jiffies(850);
	deadline = jiffies + msecs_to_jiffies(7000);
	while (time_before(jiffies, deadline) && !o_cancel(d)) {
		u8 pending = ib(d, I2C_ISR), pending1 = ib(d, I2C_ISR1);
		pins_end = (readl(d->sys + SYS_GPIO3_IN) >> PAD_T21) & 7;
		scl_changes += !!((pins_end ^ last_pins) & 4);
		sda_changes += !!((pins_end ^ last_pins) & 2);
		last_pins = pins_end;
		samples++;
		/* A stream may proceed once the initial EDID reads and the fast HPD
		 * window have finished. Standalone discovery retains its full budget. */
		if (current == READ_ONCE(d->thread) && reads >= 2 &&
		    d->diag_ddc.queued_bytes >= d->diag_ddc.edid_size &&
		    ktime_get_ns() - start > 1500000000ULL)
			break;
		bus |= ib(d, 0x13); /* I2C3 slave status */
		addr = ib(d, I2C_ADDR_GOT);
		irq0 |= pending;
		irq1 |= pending1;
		if ((pending & 0x30) || (pending1 & 1)) {
			int handled;
			if ((pending & 0x20) && (ib(d, I2C_DEVCTL) & 0x40)) reads++;
			handled = service_edid(d, pending, pending1, start);
			if (handled < 0) { ret = handled; break; }
			if (++serviced == 256) { ret = -EOVERFLOW; break; }
			cond_resched();
		} else if (time_before(jiffies, fast_end)) {
			/* NVIDIA's first EDID transactions were 500–520 ms after HPD.
			 * Leave interrupts and scheduling on during this bounded fast poll. */
			udelay(3);
			cond_resched();
		} else {
			usleep_range(50, 100);
		}
	}
	if (trialpcm && current == READ_ONCE(d->thread) && !ret && !o_cancel(d) && hrx_5v(&d->core)) {
		struct task_struct *worker = kthread_run(stream_ddc, d, "hdmi-ddc");
		if (IS_ERR(worker)) {
			ret = PTR_ERR(worker);
		} else {
			run_stream(d, true);
			kthread_stop(worker);
			ret = READ_ONCE(d->stream_ddc_error);
		}
	}
stop:
	/* No IRQ handler is enabled. Sample results before resetting the slave. */
	bytes = (unsigned long)d->diag_ddc.queued_bytes;
	d->ddc_bytes += bytes;
	d->ddc_reads += reads;
	if (d->diag_ddc.enabled) {
		int result = vf_ddc_disable(&d->diag_ddc);
		if (result && !ret) ret = result;
	}
	hrx_pinmux(&d->core, PAD_T21, d->saved_pin[0]);
	writel(setup, d->ctrl + DW_SETUP_CTRL);
	restored = readl(d->ctrl + DW_SETUP_CTRL) == setup;
	ddc_stop(d);
restore_gates:
	put_gates(d, gate);
	restored = restored && (readl(d->sys + SYS_GATE2) & HRX_GATE2_BITS) == (gate & ~d->vin_held) &&
		(readl(d->sys + SYS_GATE0) & HRX_DDC_GATE0) == d->saved_gate0 &&
		readl(d->sys + SYS_PINMUX_T + 20) == mux && !(readl(d->sys + 0x3c) & irq_mask) &&
		(readl(d->sys + 0x358) & BIT(PAD_T21)) == dir &&
		(readl(d->sys + 0x354) & BIT(PAD_T21)) == latch;
	if (!restored) ret = -EIO;
	scnprintf(d->diag, sizeof(d->diag),
		  "edid-%s rc=%d polls=%u read_stops=%lu fifo_bytes=%lu restored=%u samples=%u "
		  "pins[HPD,SDA,SCL]=%x/%x/%x/%x mux=%08x setup_low=%08x setup_high=%08x "
		  "scl_changes=%u sda_changes=%u isr=%02x/%02x slave=%02x addr=%02x",
		  gpio_hpd ? "gpio" : "poll", ret, serviced, reads,
		  bytes, restored, samples, pins_pre, pins_low, pins_post,
		  pins_end, sl_mux, low_setup, high_setup, scl_changes, sda_changes,
		  irq0, irq1, bus, addr);
	return ret;
}

/* Register masks changed by the calibration implementation. Plain vendor
 * writes are restored as whole configuration words; report readback deltas. */
static const struct rx_field eq_fields[] = {
	{PHY_CTRL08,0x04ff0f00},{PHY_REFCNT,0xffff},{PHY_CTRL10,0xf00},
	{PHY_CTRL14,0x03030000},{PHY_EQ18,0x00ff0f03},{PHY_EQ1C,0x00101010},
	{PHY_CTRL34,0xfff0},{PHY_CTRL2C,U32_MAX},{PHY_PLL30,U32_MAX},
	{PHY_F0,0xe00}
};
static const struct rx_field lane_fields[] = {
	{PHY_LANE_130,0xffff},{PHY_LANE_EDGE,U32_MAX},{PHY_LANE_104,BIT(31)}
};
static const struct rx_field video_fields[] = {
	{DW_VENDOR_2C0,0x4},{DW_ERR_PROTECT,0x70000},{DW_PDEC_ERR_FILTER,0x27},
	{DW_PDEC_CTRL,0x9ffff171},{DW_PDEC_ASP_CTRL,0x7c},
	{DW_CEAVID_CONFIG,0x800007c0},{DW_MD_HCTRL1,U32_MAX},{0x144,U32_MAX},{0x16c,U32_MAX}
};
static void read_fields(void __iomem *base, const struct rx_field *f, size_t n, u32 *v)
{
	for (size_t i=0; i<n; i++) v[i]=readl(base+f[i].off);
}
static bool restore_fields(struct hdmirx *d, const char *group, void __iomem *base,
			   const struct rx_field *f, size_t n, const u32 *v)
{
	bool ok=true;
	for (int i=(int)n-1; i>=0; i--)
		writel((readl(base+f[i].off) & ~f[i].mask) | (v[i] & f[i].mask),base+f[i].off);
	for (size_t i=0; i<n; i++) {
		u32 val=readl(base+f[i].off);
		if ((val ^ v[i]) & f[i].mask) {
			size_t at=strlen(d->controls);
			scnprintf(d->controls+at,sizeof(d->controls)-at,"%s:%x %08x %08x %08x\n",
				  group,f[i].off,f[i].mask,v[i],val);
			ok=false;
		}
	}
	return ok;
}
static void select_lane(struct hdmirx *d, u32 lane)
{
	writel((readl(d->phy + PHY_LANE_SEL) & ~3u) | (lane & 3), d->phy + PHY_LANE_SEL);
}

static void config_video_path(struct hdmirx *d)
{
	void __iomem *c=d->ctrl;
	u32 v;
	writel(0,c+DW_VENDOR_2C0);
	writel((readl(c+DW_ERR_PROTECT) & ~0x70000u) | 0x40000,c+DW_ERR_PROTECT);
	writel(readl(c+DW_PDEC_ERR_FILTER) | 0x27,c+DW_PDEC_ERR_FILTER);
	v=(readl(c+DW_PDEC_CTRL) | 0x80000031u) & ~0x40u;
	writel(((v | 0x1100) & 0xffff9fbf) | 0x8000 | 0x1fff0000,c+DW_PDEC_CTRL);
	writel((readl(c+DW_PDEC_ASP_CTRL) & ~0x3cu) | 0x44,c+DW_PDEC_ASP_CTRL);
	v=(readl(c+DW_CEAVID_CONFIG) & ~0x3c0u) | (10u<<6);
	writel(v | 0x80000400,c+DW_CEAVID_CONFIG);
	msleep(200);
	writel((v | 0x400) & ~0x80000000u,c+DW_CEAVID_CONFIG);
	writel(0x200,c+DW_MD_HCTRL1);
	writel(0x2300,c+0x144);
	writel(0xcd2,c+0x16c);
}

/* Read each stripe at its centre in tile-mode-0 coordinates. */
static u32 stripe_offset(unsigned int stripe, unsigned int width, unsigned int height)
{
	u32 y = height / 2, x = (2 * stripe + 1) * width / 16;
	return ((y / 16) * hrx_vin_pitch(width) + x / 32) * 512 + (y % 16) * 32 + x % 32;
}

/* Isolated diagnostic with an already transmitting qualified CTA source. Frame and
 * status stay local to the VIN; the display and IRQ masks are never touched. */
/* Golden 0x801ad79c derives Fs from the recovered TMDS clock and ACR.
 * Header fields are from T_PDEC_AIF_HB, payload from T_PDEC_AIF_PB0.
 * A coding type of zero refers to the stream: this profile only offers LPCM.
 * The SPIN consumer must also reject IEC61937 bursts at the input. */
/* Called on the capture worker while its normal clock lease is held. */
static void service_audio_fifo(struct hdmirx *d, bool qualified)
{
	u32 ctrl;
	int rc;

	spin_lock(&d->audio_lock);
	if (!d->fifo_pending) {
		spin_unlock(&d->audio_lock);
		return;
	}
	if (!qualified || kthread_should_stop())
		rc = -ENOLINK;
	else if (time_after_eq(jiffies, d->fifo_deadline))
		rc = -ETIMEDOUT;
	else if ((ctrl = readl(d->ctrl + DW_AUD_FIFO_CTRL)) & 1)
		rc = -EBUSY;
	else {
		u32 status = readl(d->ctrl + DW_AUD_FIFO_STS);

		/* RETRY requires a passed start threshold and a live FIFO
		 * underflow or overflow. The interrupt latch can outlive both. */
		if (d->fifo_fault_only && (!(status & BIT(2)) || !(status & (BIT(3) | BIT(4))))) {
			rc = -EAGAIN;
			goto complete;
		}
		/* Factory post-START sequence 0x801708b0 -> 0x80171d08.
		 * Polling keeps IRQ evidence intact for the session owner. */
		d->fifo_pulses++;
		d->fifo_status[0] = status;
		d->fifo_irq[0] = readl(d->ctrl + DW_AUD_FIFO_ISTS);
		writel(ctrl | 1, d->ctrl + DW_AUD_FIFO_CTRL);
		readl(d->ctrl + DW_AUD_FIFO_CTRL);
		udelay(20);
		writel(ctrl, d->ctrl + DW_AUD_FIFO_CTRL);
		rc = readl(d->ctrl + DW_AUD_FIFO_CTRL) == ctrl ? 0 : -EIO;
		d->fifo_status[1] = readl(d->ctrl + DW_AUD_FIFO_STS);
		d->fifo_irq[1] = readl(d->ctrl + DW_AUD_FIFO_ISTS);
	}
complete:
	d->fifo_result = rc;
	d->fifo_pending = false;
	spin_unlock(&d->audio_lock);
	wake_up_all(&d->fifo_wait);
}

static void sample_audio(struct hdmirx *d, unsigned int clock_khz)
{
	typeof(d->audio) a = {};
	u32 mute, select;

	if (clock_khz) {
		a.cts = readl(d->ctrl + 0x390) & 0xfffff;
		a.n = readl(d->ctrl + 0x394) & 0xfffff;
		a.header = readl(d->ctrl + 0x3c4);
		a.payload = readl(d->ctrl + 0x3c8);
		a.sample_status = readl(d->ctrl + DW_PDEC_AUD_STS);
		hrx_audio_rate(&a, clock_khz, readl(d->ctrl + DW_PDEC_STS));
		if (readl(d->ctrl + DW_PDEC_GCP_AVMUTE) & BIT(1))
			a.pcm48 = 0;
	} else {
		/* capture_with_audio restores AUD_MUTE_CTRL with its saved register
		 * group after stopping VIN. Publish loss without touching it twice. */
		goto publish;
	}
	/* The tested source delivers silence with selector 2 and valid samples
	 * with selector 0. Scope the change to this verified LPCM generation.
	 * AVMUTE remains enabled, and all unrelated mute fields are retained. */
	select = a.pcm48 ? 0 : d->saved_pcm_mute;
	mute = readl(d->ctrl + DW_AUD_MUTE_CTRL);
	if ((mute & 0x78) != select) {
		writel((mute & ~0x78u) | select, d->ctrl + DW_AUD_MUTE_CTRL);
		if ((readl(d->ctrl + DW_AUD_MUTE_CTRL) & 0x78) != select)
			a.pcm48 = 0;
	}
publish:
	if (READ_ONCE(d->fifo_pending))
		service_audio_fifo(d, a.pcm48);
	if (clock_khz)
		a.fifo_status = readl(d->ctrl + DW_AUD_FIFO_STS);
	spin_lock(&d->audio_lock);
	d->audio = a;
	spin_unlock(&d->audio_lock);
}

/* Read both DE banks: a queued address can become active at any vblank.
 * Only the exclusive direct viewer writes them. No display clocks or DE
 * registers are changed here. The same gate/reset checks cover both banks. */
struct present_scanout {
	u32 busy, y, c, shadow_y, shadow_c;
	bool active, queued, held;
};

static int present_scanout(struct hdmirx *d, struct present_scanout *s)
{
	memset(s, 0, sizeof(*s));
	if (!d->de || (readl(d->sys + 0x64) & (BIT(0) | BIT(2))) ||
	    (readl(d->sys + 0x80) & (BIT(2) | BIT(3))))
		return -EBUSY;
	for (unsigned int i = 0; i < 2; i++) {
		void __iomem *bank = d->de + (i ? 0x800 : 0);
		u32 y = 0, c = 0;
		u32 ctrl = readl(bank + 0x190);
		bool on = ctrl & BIT(21);
		if (!i && (ctrl & 1)) {
			/* Shadow transaction can be between its Y and C writes. */
			s->busy = HRX_PRESENT_MASK;
			s->held = true;
		}
		if (on) {
			y = readl(bank + 0x164);
			c = readl(bank + 0x16c);
			s->busy |= hrx_present_page(y) | hrx_present_page(c) |
				hrx_present_page(readl(bank + 0x168)) |
				hrx_present_page(readl(bank + 0x170));
		}
		if (i) {
			s->y = y; s->c = c; s->active = on;
		} else {
			s->shadow_y = y; s->shadow_c = c; s->queued = on;
		}
	}
	WRITE_ONCE(d->front_y, s->y);
	WRITE_ONCE(d->shadow_y, s->shadow_y);
	return 0;
}

static bool present_signal(struct hdmirx *d)
{
	return (readl(d->phy + PHY_STS) & 2) &&
	       (readl(d->phy + PHY_CLKDET) & 0xffff) >= 35;
}

static int present_next(struct hdmirx *d, u32 previous, u32 active_y, u32 *y, u32 plane)
{
	struct present_scanout s;
	unsigned long deadline = jiffies + msecs_to_jiffies(15000);
	int ret;

	while (!o_cancel(d) && present_signal(d)) {
		unsigned long flags;
		u32 ready_y = 0, ready_c = 0;

		ret = present_scanout(d, &s);
		if (ret) return ret;
		spin_lock_irqsave(&d->present_lock, flags);
		if (d->frame_ready) {
			ready_y = d->present_frame.y;
			ready_c = d->present_frame.c;
		}
		spin_unlock_irqrestore(&d->present_lock, flags);
		if (ready_y)
			s.busy |= hrx_present_page(ready_y) | hrx_present_page(ready_c);
		if (active_y)
			s.busy |= hrx_present_page(active_y);
		*y = hrx_present_target(s.busy, previous);
		if (*y) {
			if (hrx_vin_set_buffer(&d->core, *y, *y + plane) != HRX_OK)
				return -ENOLINK;
			if (readl(d->vin + VIN_Y_O) != *y || readl(d->vin + VIN_Y_E) != *y ||
			    readl(d->vin + VIN_C_O) != *y + plane || readl(d->vin + VIN_C_E) != *y + plane)
				return -EIO;
			if (!active_y)
				WRITE_ONCE(d->writer_y, *y);
			return 0;
		}
		if (time_after_eq(jiffies, deadline)) return -ETIMEDOUT;
		if (READ_ONCE(d->frame_ready))
			wait_event_timeout(d->present_wait, !READ_ONCE(d->frame_ready) || o_cancel(d),
					   msecs_to_jiffies(2));
		else
			usleep_range(200, 350);
	}
	/* A cancel is not a loss: the stop then checks the link itself and parks no locked PLL */
	return o_cancel(d) ? -ECANCELED : -ENOLINK;
}

/* One-shot stop of the polled buffered capture. VIN is accessed only while the PHY reports a
 * pixel clock; -ENOLINK when it reports none (VIN left as it is, the stop decides). */
static int present_stop_shot(struct hdmirx *d)
{
	if (!hrx_vin_clock(&d->core))
		return -ENOLINK;
	writel((readl(d->vin + VIN_CNTR) & ~1u) | BIT(31), d->vin + VIN_CNTR);
	for (int i = 0; i < 100; i++) {
		if (!hrx_vin_clock(&d->core))
			return -ENOLINK;
		if (!(readl(d->vin + VIN_INT_STS) & BIT(31))) {
			WRITE_ONCE(d->writer_y, 0);
			return 0;
		}
		usleep_range(200, 400);
	}
	return -ETIMEDOUT;
}

static void present_publish(struct hdmirx *d, u32 y, u32 plane)
{
	struct hrx_present_frame *f = &d->present_frame;
	unsigned long flags;

	spin_lock_irqsave(&d->present_lock, flags);
	if (!++f->token) f->token++;
	f->y = y; f->c = y + plane; f->width = d->vin_w; f->height = d->vin_h;
	d->frame_ready = true;
	spin_unlock_irqrestore(&d->present_lock, flags);
	wake_up_interruptible(&d->present_wait);
}

/* irq_status bits above VIN_INT_STS[3:0]: vin_irq() switched its line off at the interrupt
 * controller and left VIN to the worker (polled from then on, see vin_line_off) */
#define VIN_IRQ_NOLINK	BIT(8)	/* +5V voted absent: nothing more was written */
#define VIN_IRQ_STUCK	BIT(9)	/* the status stayed set through two acknowledges */
#define VIN_IRQ_FLOOD	BIT(10)	/* over VIN_IRQ_BUDGET calls in one jiffy or back to back */
#define VIN_IRQ_NOCLOCK	BIT(11)	/* the PHY reported no pixel clock: VIN not accessed */
#define VIN_IRQ_OFF	(VIN_IRQ_NOLINK | VIN_IRQ_STUCK | VIN_IRQ_FLOOD | VIN_IRQ_NOCLOCK)
/* Two bounds on the calls, VIN_IRQ_BUDGET each. FINISH comes once a frame (16.7 ms apart at
 * 60 Hz) and an error status once per event after its acknowledge.
 * - Back to back: a level line that is still up as the handler returns enters it again within
 *   microseconds (the exception return, the cascade, at most another device's handler in
 *   between). A call that begins less than VIN_IRQ_GAP_NS after the previous call returned
 *   continues a burst; the call after VIN_IRQ_BUDGET of them switches the line off, however long
 *   each call takes: at most VIN_IRQ_BUDGET + 1 calls.
 * - Per jiffy (10 ms at HZ = 100), for events that come back after a longer gap: a storm that
 *   starts just before a jiffy ends gets the rest of it too, at most 2 * VIN_IRQ_BUDGET + 1 calls
 *   while a call takes less than 10 ms / 32.
 * The time is ktime_get_mono_fast_ns(), which may be read in any context. */
#define VIN_IRQ_BUDGET	32
#define VIN_IRQ_GAP_NS	250000u

/* The drm1 interrupt controller (arch/mips/hc16xx/irq.c) has neither irq_mask nor irq_disable
 * and its lines use handle_percpu_irq, which calls the handler again for as long as the level
 * line stays pending: disable_irq_nosync() changes a software flag only. So the line's bit in
 * the controller's enable word is cleared here as well. The handler runs with interrupts off on
 * a uniprocessor kernel (vin_irq_start refuses SMP), so this read-modify-write cannot interleave
 * with the controller driver's own, which run with interrupts off too. free_irq() clears the
 * same bit (irq_shutdown) and request_irq() sets it again (irq_startup). disable_irq_nosync()
 * stays for a controller with a mask and a level flow handler (the kernel proposal): there it
 * masks the line and keeps the flow handler from unmasking it when this handler returns. */
static void vin_line_off(struct hdmirx *d)
{
	disable_irq_nosync(d->vin_virq);
	writel(readl(d->sys + SYS_INTC_EN1) & ~VIN_INTC_BIT, d->sys + SYS_INTC_EN1);
	d->line_offs++;
}

static irqreturn_t vin_irq_off(struct hdmirx *d, u32 why, u32 status)
{
	vin_line_off(d);
	WRITE_ONCE(d->irq_status, READ_ONCE(d->irq_status) | why | (status & 0xd));
	wake_up(&d->vin_wait);
	return IRQ_HANDLED;
}

/* Hardware VIN FINISH IRQ (hwirq 56): fires at the end of active video during
 * vertical blanking (~666 us before the next frame's active lines start), so
 * reprogramming VIN_Y/C + hw_cfg_update happens strictly inside vblank with
 * zero mid-frame buffer switches and zero out-of-order frames.
 * The order is that of fgPSurFQ@video_in:281 (vin_isr, emulated): read VIN_INT_STS, vote +5V,
 * acknowledge, vote again, read VIN_INT_STS again. Before that this handler reads PHY 0x00 and
 * touches no VIN register unless the PHY reports a pixel clock. The vendor's handler does not
 * check: when TMDS goes, its PHY-unlock interrupt (hrx_phy_isr) parks the PLL on the reference
 * clock. This module polls the receiver, so nothing parks before this handler runs.
 * Where the vendor returns with the status still pending (+5V gone at the first vote) a
 * level-sensitive controller enters it again at once. Here every call ends with the status read
 * acknowledged (checked by the second read), with a status of 0 (IRQ_NONE), or with the line
 * switched off at the controller. */
static irqreturn_t vin_irq_event(struct hdmirx *d)
{
	u32 status;

	/* No VIN access without a pixel clock: one can stall the CPU until the clock returns (a
	 * stop at a 720p loss took 8.5 s, board log of 2026-11-20).
	 * The status stays pending; the worker frees the line and parks the PLL before VIN. */
	if (!hrx_vin_clock(&d->core))
		return vin_irq_off(d, VIN_IRQ_NOCLOCK, 0);
	status = readl(d->vin + VIN_INT_STS);
	if (!(status & 0xf))
		return IRQ_NONE;
	if (!hrx_5v_vote(&d->core))		/* the vendor returns, status pending */
		return vin_irq_off(d, VIN_IRQ_NOLINK, status);
	/* Only the bits read: an event after the read raises the line again instead of being
	 * cleared unseen by the vendor's 0x8000000f. */
	writel(status & 0xf, d->vin + VIN_INT_STS);
	if (!hrx_5v_vote(&d->core))		/* the vendor returns, status acknowledged */
		return vin_irq_off(d, VIN_IRQ_NOLINK, status);
	if (readl(d->vin + VIN_INT_STS) & status & 0xf) {
		/* Still set: once more for an event that came back at once, then give up. */
		writel(status & 0xf, d->vin + VIN_INT_STS);
		if (readl(d->vin + VIN_INT_STS) & status & 0xf)
			return vin_irq_off(d, VIN_IRQ_STUCK, status);
	}
	if ((status & 0xd) == 1 && READ_ONCE(d->irq_active)) {
		struct present_scanout s;
		u32 done_y = READ_ONCE(d->writer_y);
		u32 plane = d->irq_plane;
		u32 next_y = 0;
		unsigned long flags;

		if (!present_scanout(d, &s)) {
			s.busy |= hrx_present_page(done_y);
			next_y = hrx_present_target(s.busy, done_y);
		}
		if (next_y) {
			/* +5V gone: nothing latched, VIN keeps writing done_y */
			if (hrx_vin_set_buffer(&d->core, next_y, next_y + plane) != HRX_OK)
				return vin_irq_off(d, VIN_IRQ_NOLINK, status);
			WRITE_ONCE(d->writer_y, next_y);
			spin_lock_irqsave(&d->present_lock, flags);
			if (!++d->present_frame.token)
				d->present_frame.token++;
			d->present_frame.y = done_y;
			d->present_frame.c = done_y + plane;
			d->present_frame.width = d->vin_w;
			d->present_frame.height = d->vin_h;
			d->frame_ready = true;
			spin_unlock_irqrestore(&d->present_lock, flags);
			WRITE_ONCE(d->vin_count, READ_ONCE(d->vin_count) + 1);
			d->frame_at = jiffies;
			wake_up_interruptible(&d->present_wait);
			wake_up(&d->vin_wait);
		}
		return IRQ_HANDLED;
	}
	WRITE_ONCE(d->irq_status, READ_ONCE(d->irq_status) | (status & 0xd));
	wake_up(&d->vin_wait);
	return IRQ_HANDLED;
}

/* Whatever keeps the line up (an event that is back at once, a cause outside VIN_INT_STS),
 * the two budgets above bound the calls; a FINISH does not renew them. */
static irqreturn_t vin_irq(int irq, void *arg)
{
	struct hdmirx *d = arg;
	unsigned long now = jiffies;
	u64 entry = ktime_get_mono_fast_ns();
	irqreturn_t rc;

	if (now != d->irq_window) {
		d->irq_window = now;
		d->irq_calls = 0;
	}
	d->irq_burst = entry - d->irq_return < VIN_IRQ_GAP_NS ? d->irq_burst + 1 : 0;
	if (++d->irq_calls > VIN_IRQ_BUDGET || d->irq_burst >= VIN_IRQ_BUDGET)
		rc = vin_irq_off(d, VIN_IRQ_FLOOD, 0);
	else
		rc = vin_irq_event(d);
	d->irq_return = ktime_get_mono_fast_ns();
	return rc;
}

/* The interrupt is used only where vin_line_off() can switch it off: a uniprocessor kernel and
 * the controller's enable bank (DT reg 2) where drm1 has it, so that SYS_INTC_EN1 bit 24 (which
 * the start, retry and restore checks read) is the line's enable bit. Otherwise capture is
 * polled. */
static int vin_irq_start(struct hdmirx *d)
{
	struct device_node *np = of_find_compatible_node(NULL, NULL, "hichip,generic-intc");
	struct irq_domain *dom = np ? irq_find_host(np) : NULL;
	struct resource en;
	bool usable = !IS_ENABLED(CONFIG_SMP) && np && !of_address_to_resource(np, 2, &en) &&
		      en.start + 4 * (VIN_HWIRQ / 32) == HRX_SYS + SYS_INTC_EN1;

	of_node_put(np);
	d->vin_virq = usable && dom ? irq_create_mapping(dom, VIN_HWIRQ) : 0;
	d->irq_calls = d->irq_burst = 0;
	d->irq_window = jiffies;
	d->irq_return = 0;
	if (d->vin_virq <= 0 ||
	    request_irq(d->vin_virq, vin_irq, IRQF_NO_THREAD, "hdmirx-vin", d)) {
		d->vin_virq = 0;
		return -ENODEV;
	}
	return 0;
}

/* free_irq() switches the line off at the controller (irq_shutdown); VIN_INT_EN is cleared
 * by the stop, with a clock */
static void vin_irq_stop(struct hdmirx *d)
{
	WRITE_ONCE(d->irq_active, false);
	if (d->vin_virq > 0) {
		free_irq(d->vin_virq, d);
		d->vin_virq = 0;
	}
}

/* The source still sends the captured mode: signal, locks and mode-detector geometry */
static bool vin_link(struct hdmirx *d, const struct hrx_vin_cfg *vc)
{
	const struct hrx_timing *t = &d->core.t;

	return hrx_signal_ok(&d->core) &&
	       readw(d->ctrl + DW_MD_HACT_PX) == vc->width && readw(d->ctrl + DW_MD_VAL) == vc->height &&
	       readw(d->ctrl + DW_MD_HT1 + 2) == t->htot && readw(d->ctrl + DW_MD_VTL) == t->vtot;
}

/* After hrx_vin_disable(): up to 100 polls 1 ms apart for VIN to finish its frame. A VIN still
 * busy then is reset (SYS 0x84 bit 2, 10 ms) as the previous receiver did, but only while the PHY
 * reports a pixel clock (the TMDS clock or the parked reference), never without one; VIN is
 * polled only while that clock is reported. Both the busy wait and the reset go against the
 * vendor: its hdmi_rx_stop and unplug task run vin_disable, msleep(60) and a plain-store PHY reset
 * (SYS 0x84 = 0x2000, 0) with no busy poll and no VIN reset, and its vin_drv_open skips the
 * sub-reset while VIN is busy. Kept because VIN was still busy 100 ms after its stop in 9 board
 * sessions at 1080p (2026-11-20) and the reset recovered each.
 * 0: disabled and idle, *reset set if it took the reset; -ETIMEDOUT: not seen idle and the
 * clock went; -EIO: the reset did not take. */
static int vin_idle(struct hdmirx *d, u32 *status, bool *reset)
{
	for (int i = 0; i < 100; i++) {
		if (!hrx_vin_clock(&d->core))
			return -ETIMEDOUT;
		*status = readl(d->vin + VIN_INT_STS);
		if (!(*status & BIT(31)))
			return 0;
		usleep_range(1000, 1200);
	}
	if (!hrx_vin_clock(&d->core))
		return -ETIMEDOUT;
	*reset = true;
	sys_rmw(d, SYS_RESET, 0, BIT(2));
	msleep(10);
	sys_rmw(d, SYS_RESET, BIT(2), 0);
	if (!hrx_vin_clock(&d->core))	/* gone during the pulse: not read back, counted as busy */
		return -ETIMEDOUT;
	*status = readl(d->vin + VIN_INT_STS);
	if ((readl(d->sys + SYS_RESET) & BIT(2)) || (*status & BIT(31)) || (readl(d->vin + VIN_CNTR) & 1))
		return -EIO;
	return 0;
}

/* Stop VIN at the end of a capture. While the source still sends the captured mode (link) in
 * the vendor's hdmi_rx_stop order; after a loss or a mode change in the order of its unplug,
 * unlock and mode-change interrupts: PLL parked on the reference clock, VIN touched only if
 * the PHY then reports a clock (hrx_vin_quiesce). Then vin_idle(). -ENOLINK: no clock, VIN
 * neither read nor written. */
static int vin_stop(struct hdmirx *d, bool link, u32 *status, bool *reset)
{
	*status = 0;
	if (!hrx_vin_quiesce(&d->core, link))
		return -ENOLINK;
	return vin_idle(d, status, reset);
}

/* VIN found enabled, busy or with interrupt enables as a capture starts, judged from its
 * registers alone: left by a stop without a pixel clock or by an earlier instance of the
 * module. The caller has just seen the link; it is checked once more, without a PLL park,
 * and VIN is stopped with the source's clock (window starts read back, hrx_vin_disable).
 * -ENOLINK: the link went, relock; a VIN that may still run then keeps its clocks. */
static int vin_leftover(struct hdmirx *d, u32 *status, bool *reset)
{
	int rc;

	*status = readl(d->vin + VIN_INT_STS);
	if (!(readl(d->vin + VIN_CNTR) & 1) && !(*status & BIT(31)) &&
	    !(readl(d->vin + VIN_INT_EN) & 0xf)) {
		d->vin_left = false;
		WRITE_ONCE(d->writer_y, 0);
		return 0;
	}
	if (!hrx_signal_ok(&d->core)) {
		d->vin_left = true;
		return -ENOLINK;
	}
	hrx_vin_disable(&d->core);
	rc = vin_idle(d, status, reset);
	d->vin_left = rc != 0;
	if (!rc)
		WRITE_ONCE(d->writer_y, 0);
	return rc == -ETIMEDOUT ? -ENOLINK : rc;
}

/* At load: VIN's clock (SYS_GATE2 bit 9) open means an earlier instance stopped VIN without a
 * pixel clock and kept its clocks on (it gates them only once VIN is found stopped): VIN may
 * still run. After boot the bit is set (gated). This instance takes a clock reference on each of
 * VIN's live gates (VIN_LIVE_GATES) it finds open and keeps them in vin_held, as after a stop of
 * its own: the capture that finds VIN stopped gates them (put_gates), so a later load finds them
 * closed again. Called after register_gates(). */
static void vin_adopt(struct hdmirx *d)
{
	u32 open = ~readl(d->sys + SYS_GATE2) & VIN_LIVE_GATES;

	d->vin_left = open & BIT(9);
	if (!d->vin_left)
		return;
	for (size_t i = 0; i < ARRAY_SIZE(rx_gates); i++) {
		u32 bit = BIT(rx_gates[i].bit);

		if (rx_gates[i].offset == SYS_GATE2 && (open & bit) &&
		    !clk_prepare_enable(d->gate_clks[i]))
			d->vin_held |= bit;
	}
}

/* Probes that power the PHY (phy-base, mode-*, vin-*) would give a VIN that may still run
 * (vin_left) its pixel clock for hundreds of ms or seconds of calibration before anything stops
 * it, and it would resume DMA into the shared pool, which a sysfs probe does not own (no
 * /run/lxrx.lock). They are refused until a capture session (luxhdmi, which holds that lock) has
 * found VIN stopped. link-read and ctrl-interface leave the PHY as it is. */
static bool vin_probe_refused(const struct hdmirx *d, const char *probe)
{
	return d->vin_left && (!strcmp(probe, "phy-base") || !strncmp(probe, "mode-", 5) ||
			       !strncmp(probe, "vin-", 4));
}

/* A lost FINISH can leave an offscreen one-shot BUSY. The viewer owns
 * only the previous complete page until a future FINISH is published. */
static int vin_retry_allowed(struct hdmirx *d, const struct hrx_vin_cfg *vc, u32 y)
{
	struct present_scanout s;
	const struct hrx_timing *t = &d->core.t;
	u32 packets, format;

	unsigned long flags;
	u32 ready_y = 0, ready_c = 0;

	if (o_cancel(d) || !hrx_signal_ok(&d->core) ||
	    (readl(d->ctrl + DW_MD_STS) & BIT(3)) ||
	    readw(d->ctrl + DW_MD_HACT_PX) != vc->width || readw(d->ctrl + DW_MD_VAL) != vc->height ||
	    readw(d->ctrl + DW_MD_HT1 + 2) != t->htot || readw(d->ctrl + DW_MD_VTL) != t->vtot)
		return -ENOLINK;
	packets = readl(d->ctrl + DW_PDEC_STS);
	format = (packets & BIT(18)) && !(packets & BIT(28)) ?
		 (readl(d->ctrl + DW_PDEC_AVI_PB) >> 5) & 3 : 0;
	if (format != vc->cfmt)
		return -ENOLINK;
	spin_lock_irqsave(&d->present_lock, flags);
	if (d->frame_ready) {
		ready_y = d->present_frame.y;
		ready_c = d->present_frame.c;
	}
	spin_unlock_irqrestore(&d->present_lock, flags);
	if ((readl(d->sys + SYS_GATE2) & BIT(9)) ||
	    (readl(d->sys + SYS_RESET) & BIT(2)) || (readl(d->sys + SYS_INTC_EN1) & VIN_INTC_BIT) ||
	    (readl(d->vin + VIN_INT_EN) & 0xf) || present_scanout(d, &s) ||
	    !hrx_present_page(y) ||
	    ((s.busy | hrx_present_page(ready_y) | hrx_present_page(ready_c)) & hrx_present_page(y)))
		return -EBUSY;
	return 0;
}

static int vin_retry_shot(struct hdmirx *d, const struct hrx_vin_cfg *vc, u32 y, u32 plane,
			  const u32 *original_extra, bool *reset_touched)
{
	u32 active[ARRAY_SIZE(vin_cfg)], ctrl;
	int rc = vin_retry_allowed(d, vc, y);

	if (rc) return rc;
	ctrl = readl(d->vin + VIN_CNTR) & ~(BIT(31) | 1u);
	if (readl(d->vin + VIN_Y_O) != y || readl(d->vin + VIN_Y_E) != y ||
	    readl(d->vin + VIN_C_O) != y + plane || readl(d->vin + VIN_C_E) != y + plane)
		return -EIO;
	if (!hrx_vin_retry_take(&d->vin_retries))
		return -EAGAIN;
	d->vin_restarts++;
	if (present_stop_shot(d)) {
		/* Still busy after the one-shot stop (or no clock: vin_retry_allowed refuses): reset as
		 * the previous receiver did (it recovered these 1080p stalls on the board), only while
		 * the link and the PHY clock are confirmed just before (vin_retry_allowed ->
		 * hrx_signal_ok). Against the vendor, which never resets a busy VIN (vin_idle). Only the
		 * polled buffered capture gets here: vin_retry_allowed refuses while VIN_INT_EN is set. */
		rc = vin_retry_allowed(d, vc, y);
		if (rc) return rc;
		read_fields(d->vin, vin_cfg, ARRAY_SIZE(vin_cfg), active);
		*reset_touched = true;
		sys_rmw(d, SYS_RESET, 0, BIT(2));
		msleep(10);
		sys_rmw(d, SYS_RESET, BIT(2), 0);
		if (!hrx_vin_clock(&d->core))	/* the stop restores VIN (reset_touched) */
			return -ENOLINK;
		if ((readl(d->sys + SYS_RESET) & BIT(2)) ||
		    (readl(d->vin + VIN_INT_STS) & BIT(31)) || (readl(d->vin + VIN_CNTR) & 1))
			return -EIO;
		if (!restore_fields(d, "vin-restart", d->vin, vin_cfg, ARRAY_SIZE(vin_cfg), active) ||
		    !restore_fields(d, "vin-extra", d->vin, reset_fields, ARRAY_SIZE(reset_fields), original_extra))
			return -EIO;
	}
	writel(ctrl | BIT(31), d->vin + VIN_CNTR);
	if ((readl(d->vin + VIN_CNTR) & ~BIT(31)) != ctrl)
		return -EIO;
	rc = vin_retry_allowed(d, vc, y);
	if (rc) return rc;
	writel(readl(d->vin + VIN_INT_STS) & 0xf, d->vin + VIN_INT_STS);
	if (readl(d->vin + VIN_INT_STS) & (BIT(31) | 0xd))
		return -EIO;
	WRITE_ONCE(d->writer_y, y);
	writel(ctrl | BIT(31) | 1, d->vin + VIN_CNTR);
	return 0;
}

/* Golden 0x801ae36c sets only these three fields at HDMI RX start.
 * Snapshot both before the first change. On release re-read each live
 * word so changes to neighbour masters during capture survive.
 * The drm1 kernel is uniprocessor; IRQ exclusion serializes each group. */
static bool vin_ddr_scope(struct hdmirx *d, bool enable)
{
	static const u16 off[] = { SYS_DDR_PRI0, SYS_DDR_PRI1 };
	static const u32 mask[] = { 0x20000c00, 0x0000ff00 };
	static const u32 factory[] = { 0, 0x2000 };
	unsigned long flags;
	bool ok = true;

	local_irq_save(flags);
	if (enable) {
		for (int i = 0; i < 2; i++)
			d->ddr_before[i] = readl(d->sys + off[i]);
		d->ddr_uses++;
		d->ddr_restore_ok = 0;
	}
	for (int n = 0; n < 2; n++) {
		int i = enable ? n : 1 - n;
		u32 want = enable ? factory[i] : d->ddr_before[i] & mask[i];
		u32 live = readl(d->sys + off[i]), actual;

		if ((live & mask[i]) != want)
			writel((live & ~mask[i]) | want, d->sys + off[i]);
		actual = readl(d->sys + off[i]);
		if (enable) d->ddr_applied[i] = actual;
		else d->ddr_after[i] = actual;
		if ((actual & mask[i]) != want) ok = false;
	}
	if (enable) {
		d->ddr_apply_ok = ok;
		d->ddr_active = 1;
	} else {
		d->ddr_restore_ok = ok;
		d->ddr_active = 0;
	}
	local_irq_restore(flags);
	return ok;
}

static int capture_frame(struct hdmirx *d, bool streaming, bool reset, bool continuous)
{
	u32 original_extra[ARRAY_SIZE(reset_fields)];
	struct hrx *h = &d->core;
	struct hrx_timing *t = &h->t;
	u32 saved[ARRAY_SIZE(vin_cfg)], ctrl = 0, gate = 0, status = 0, initial = 0, seen = 0, stop_status = 0;
	u32 plane, color, polarity, cfg_end, changed = 0;
	u32 frame_y = buf_phys;
	bool buffered = false, reset_touched = reset, retry_pending = false, ddr_scope = false, irq_mode = false;
	bool started = false, stop_reset = false;
	u8 pre[8][3], post[8][3];
	void __iomem *mem;
	struct hrx_vin_cfg vc = { .width = t->hact, .height = t->vact };
	unsigned int clock_khz = hrx_capture_clock(h, streaming ? d->direct1080 : trial1080);
	size_t n;
	int ret = -EINVAL, frame_result = 0, stop = 1;	/* 1: VIN not stopped yet */
	const char *frame_fault = NULL;
	unsigned int consecutive = 0;
	bool restored = true;

	if (!clock_khz || !hrx_signal_ok(h) || (readl(d->ctrl + DW_MD_STS) & BIT(3)))
		return -ENOLINK;
	if (streaming) {
		unsigned long flags;
		spin_lock_irqsave(&d->present_lock, flags);
		d->capture_started = true;
		buffered = d->buffered;
		spin_unlock_irqrestore(&d->present_lock, flags);
	}
	d->mode_valid = true;
	if (buf_phys != CAPTURE_PHYS ||
	    region_intersects(buf_phys, BUF_SIZE, IORESOURCE_SYSTEM_RAM, IORES_DESC_NONE) != REGION_DISJOINT)
		return -EBUSY;
	plane = hrx_vin_plane_size(vc.width,vc.height);
	if (plane != (vc.width == 1920 ? 2088960 : 921600) || 2 * plane > BUF_SIZE)
		return -ERANGE;
	if ((readl(d->sys + SYS_INTC_EN1) & VIN_INTC_BIT) || (readl(d->sys + SYS_RESET) & BIT(2)))
		return -EBUSY;
	if (!request_mem_region(buf_phys, 2 * plane, "luxhdmi-frame")) return -EBUSY;
	if (buffered) {
		if (!request_mem_region(buf_phys + HRX_PRESENT_SLOT_BYTES, 2 * plane, "luxhdmi-frame-1")) {
			release_mem_region(buf_phys, 2 * plane);
			return -EBUSY;
		}
		if (!request_mem_region(buf_phys + 2 * HRX_PRESENT_SLOT_BYTES, 2 * plane, "luxhdmi-frame-2")) {
			release_mem_region(buf_phys + HRX_PRESENT_SLOT_BYTES, 2 * plane);
			release_mem_region(buf_phys, 2 * plane);
			return -EBUSY;
		}
		if (!request_mem_region(buf_phys + 3 * HRX_PRESENT_SLOT_BYTES, 2 * plane, "luxhdmi-frame-3")) {
			release_mem_region(buf_phys + 2 * HRX_PRESENT_SLOT_BYTES, 2 * plane);
			release_mem_region(buf_phys + HRX_PRESENT_SLOT_BYTES, 2 * plane);
			release_mem_region(buf_phys, 2 * plane);
			return -EBUSY;
		}
	}
	mem = ioremap(buf_phys, 2 * plane);
	if (!mem) { ret = -ENOMEM; goto release; }
	ret = take_gates(d, SYS_GATE2, BIT(9), &gate);
	if (ret)
		goto unmap_capture;
	if (readl(d->sys + SYS_GATE2) & BIT(9)) { ret = -EIO; goto close_gate; }
	usleep_range(100,200);
	/* Link only, no PLL park: a source that left since the check above means relock. */
	if (!hrx_signal_ok(h)) { ret = -ENOLINK; goto close_gate; }
	/* VIN still running from a stop without a clock or from an earlier module instance */
	ret = vin_leftover(d, &initial, &reset_touched);
	if (ret)
		goto close_gate;
	color = readl(d->ctrl + DW_PDEC_STS);
	vc.cfmt = (color & BIT(18)) && !(color & BIT(28)) ? (readl(d->ctrl + DW_PDEC_AVI_PB) >> 5) & 3 : 0;
	if (vc.cfmt > 2) { ret = -EINVAL; goto close_gate; }
	polarity = readl(d->ctrl + DW_HDMI_STS);
	t->hpol = (polarity >> 8) & 1;
	t->vpol = (polarity >> 9) & 1;
	if (d->vin_orig_valid) {
		/* VIN as it was before the capture that could not restore it */
		memcpy(saved, d->vin_orig.cfg, sizeof(saved));
		memcpy(original_extra, d->vin_orig.extra, sizeof(original_extra));
		ctrl = d->vin_orig.ctrl;
		reset_touched = true;
	} else {
		ctrl = readl(d->vin + VIN_CNTR);
		read_fields(d->vin,vin_cfg,ARRAY_SIZE(vin_cfg),saved);
		read_fields(d->vin, reset_fields, ARRAY_SIZE(reset_fields), original_extra);
	}
	if (reset) {
		/* vin-reset diagnostic: the clock is checked again after the 10 ms sub-reset */
		if (hrx_vin_setup(h, &vc) != HRX_OK) {
			ret = -ENOLINK;
			goto restore;
		}
	} else {
		hrx_vin_configure_idle(h, &vc);
	}
	if (buffered) {
		ret = present_next(d, 0, 0, &frame_y, plane);
		if (ret) goto restore;
		continuous = true;
	} else {
		if (hrx_vin_set_buffer(h,buf_phys,buf_phys+plane) != HRX_OK) {
			ret = -ENOLINK; goto restore;
		}
		if (readl(d->vin + VIN_Y_O) != buf_phys || readl(d->vin + VIN_Y_E) != buf_phys ||
		    readl(d->vin + VIN_C_O) != buf_phys+plane || readl(d->vin + VIN_C_E) != buf_phys+plane) {
			ret = -EIO; goto restore;
		}
	}
	/* Sample before and after at the same positions, with no CPU writes to the frame. */
	for (unsigned int i=0; i<8; i++) {
		u32 at = stripe_offset(i, vc.width, vc.height);
		pre[i][0] = readb(mem+at); pre[i][1] = readb(mem+plane+at); pre[i][2] = readb(mem+plane+at+1);
	}
	if (READ_ONCE(ddr1080) && d->ddr_vf320 && d->direct1080 && buffered &&
	    vc.width == 1920 && vc.height == 1080 && vc.cfmt == 0 && clock_khz == 148500) {
		ddr_scope = true;
		if (!vin_ddr_scope(d, true)) { ret = -EIO; goto restore; }
	}
	d->vin_count = 0;
	hrx_vin_retry_frame(&d->vin_retries, 0);
	/* The PHY reports the source's clock immediately before VIN starts (no park at start). */
	if (!hrx_signal_ok(h)) {
		ret = -ENOLINK;
		goto restore;
	}
	writel(readl(d->vin + VIN_INT_STS) & 0xf, d->vin + VIN_INT_STS);
	if (buffered && streaming && !vin_irq_start(d)) {
		irq_mode = true;
		d->vin_w = vc.width;
		d->vin_h = vc.height;
		d->irq_plane = plane;
		WRITE_ONCE(d->irq_status, 0);
		WRITE_ONCE(d->irq_active, true);
		writel(0xd, d->vin + VIN_INT_EN);
	}
	writel((readl(d->vin + VIN_CNTR) & ~BIT(9)) | (continuous ? BIT(9) : 0) | BIT(31) | 1,
	       d->vin + VIN_CNTR);
	started = true;
	do {
		/* Acknowledge only completed frames and leave the VIN running. A
		 * missing subsequent FINISH terminates the session within 200ms. */
		bool ready = false;
		const char *fault = "no-finish";

		if (irq_mode) {
			u32 last_count = READ_ONCE(d->vin_count);
			wait_event_timeout(d->vin_wait,
					   READ_ONCE(d->vin_count) != last_count ||
					   READ_ONCE(d->irq_status) ||
					   o_cancel(d) || !present_signal(d),
					   msecs_to_jiffies(200));
			if (o_cancel(d))
				break;
			if (!present_signal(d)) {
				frame_result = -ENOLINK;
				break;
			}
			/* Take and clear in one step: vin_irq() can add an error
			 * bit between a separate read and the clearing write. */
			status = xchg(&d->irq_status, 0);
			if (status & VIN_IRQ_OFF) {
				/* vin_irq() switched its line off: no pixel clock, +5V gone, an acknowledge
				 * that did not take, or a flood. The stop below decides with the PHY. */
				d->vin_fault = status & VIN_IRQ_NOCLOCK ? "irq-noclock" :
					       status & VIN_IRQ_NOLINK ? "irq-nolink" :
					       status & VIN_IRQ_STUCK ? "irq-stuck" : "irq-flood";
				d->vin_fault_status = status;
				frame_fault = d->vin_fault;
				frame_result = status & VIN_IRQ_FLOOD ? -EPIPE : -ENOLINK;
				break;
			}
			if (READ_ONCE(d->vin_count) != last_count && !(status & 0xc)) {
				ready = true;
				status = 1;
			}
			seen |= status;
		} else {
			for (int i = 0; i < 600; i++) {
				/* every poll of VIN behind the PHY's clock, in every mode */
				if (!present_signal(d)) {
					frame_result = -ENOLINK;
					break;
				}
				status = readl(d->vin + VIN_INT_STS);
				seen |= status;
				if (status & 0xd) {
					ready = (status & 0xd) == 1;
					break;
				}
				if (streaming && o_cancel(d))
					break;
				usleep_range(200, 300);
			}
		}
		if (streaming && o_cancel(d))
			break;
		if (buffered && ready) {
			if (!irq_mode && !continuous) {
				frame_result = present_stop_shot(d);
				if (frame_result == -ENOLINK)
					break;
				if (frame_result) { fault = "finish-busy"; goto failed_shot; }
			}
			if (ddr_scope && !READ_ONCE(ddr1080)) {
				if (!vin_ddr_scope(d, false)) {
					frame_result = -EIO;
					break;
				}
				ddr_scope = false;
			}
			/* A late input/overflow error invalidates the whole frame,
			 * including one received between the FINISH read and idle. */
			if (!irq_mode) {
				status = readl(d->vin + VIN_INT_STS);
				seen |= status;
				ready = (status & 0xd) == 1;
			}
		}
		if (!ready) {
			if (streaming && !frame_result && (status & 0xc)) {
				d->dropped++;
				hrx_vin_retry_frame(&d->vin_retries, 0);
				if (!irq_mode)
					writel(status & 0xf, d->vin + VIN_INT_STS);
				/* The error may be the source leaving: the link is checked before VIN is
				 * touched again, and a lost link is a loss (no VIN read below). */
				if (++consecutive <= 6) {
					if (!hrx_signal_ok(h)) {
						frame_result = -ENOLINK;
						break;
					}
					if (buffered && !irq_mode) {
						frame_result = present_stop_shot(d);
						if (frame_result == -ENOLINK)
							break;
						if (frame_result) { fault = "error-busy"; goto failed_shot; }
						writel(readl(d->vin + VIN_INT_STS) & 0xf, d->vin + VIN_INT_STS);
						WRITE_ONCE(d->writer_y, frame_y);
						writel(readl(d->vin + VIN_CNTR) | BIT(31) | 1, d->vin + VIN_CNTR);
					}
					usleep_range(1500, 2000);
					continue;
				}
			}
			if (frame_result) break;
			if (status & 0xc) fault = "input-error";
			frame_result = (status & 0xc) ? -EPIPE : -ETIMEDOUT;
			goto failed_shot;
		}
		if (!streaming)
			break;
		consecutive = 0;
		if (!vin_link(d, &vc)) {
			frame_result = -ENOLINK;
			break;
		}
		if (retry_pending) {
			d->vin_recovered++;
			retry_pending = false;
		}
		if (!d->vin_on) {
			d->y_phys = buf_phys;
			d->c_phys = buf_phys + plane;
			d->plane_size = plane;
			d->vin_w = vc.width;
			d->vin_h = vc.height;
			d->connects++;
			d->vin_on = 1;
			h->cfmt = vc.cfmt;
			t->tmds_khz = clock_khz;
			t->fps_milli = 60000;
			d->state = "locked";
		}
		if (trialpcm && !(READ_ONCE(d->vin_count) % 3))
			sample_audio(d, clock_khz);
		if (!irq_mode) {
			WRITE_ONCE(d->vin_count, READ_ONCE(d->vin_count) + 1);
			d->frame_at = jiffies;
			writel(status & 0xf, d->vin + VIN_INT_STS);
			if (buffered) {
				u32 presented = READ_ONCE(d->presented);
				present_publish(d, frame_y, plane);
				frame_result = present_next(d, frame_y, 0, &frame_y, plane);
				if (frame_result) break;
				writel(readl(d->vin + VIN_INT_STS) & 0xf, d->vin + VIN_INT_STS);
				writel(readl(d->vin + VIN_CNTR) | BIT(31) | 1, d->vin + VIN_CNTR);
				if (vinrecover && vc.width == 1920)
					hrx_vin_retry_frame(&d->vin_retries, READ_ONCE(d->presented) != presented);
			}
		}
		continue;

failed_shot:
		hrx_vin_retry_frame(&d->vin_retries, 0);
		d->vin_fault = fault;
		frame_fault = fault;
		d->vin_fault_status = status;
		/* VIN only with the PHY's clock; without it the stop decides (vin_retry_shot refuses) */
		d->vin_fault_now = hrx_vin_clock(h) ? readl(d->vin + VIN_INT_STS) : 0;
		if (!vinrecover || !buffered || !d->vin_on || vc.width != 1920 || retry_pending)
			break;
		d->vin_retry_rc = vin_retry_shot(d, &vc, frame_y, plane, original_extra, &reset_touched);
		if (d->vin_retry_rc) {
			if (d->vin_retry_rc == -EIO) frame_result = -EIO;
			break;
		}
		d->dropped += !(status & 0xc);
		consecutive = 0;
		frame_result = 0;
		frame_fault = NULL;
		retry_pending = true;
	} while (streaming);
	if (streaming && frame_result < 0)
		WRITE_ONCE(d->vin_frame_fault, frame_fault ?:
			   (frame_result == -ENOLINK ? "link-lost" : "capture-error"));
	if (irq_mode)
		vin_irq_stop(d);
	if (streaming) {
		d->stop_at = jiffies;
		if (trialpcm)
			sample_audio(d, 0);
		d->vin_on = 0;
		d->state = "stopping-vin";
	}
	/* While the source still sends the captured mode, the vendor's hdmi_rx_stop order;
	 * after a loss or a mode change the order of its interrupts (PLL parked first, VIN
	 * touched only with a clock). A VIN that stays busy is reset only with a clock. */
	stop = vin_stop(d, vin_link(d, &vc), &stop_status, &stop_reset);
	ret = frame_result;
	if (!stop && stop_reset) {
		d->vin_fault = "stop-reset";
		d->vin_fault_now = stop_status;
		if (ret != -EIO)
			ret = -ETIMEDOUT;	/* as the previous receiver after its stop reset */
	}
	if (streaming) {
		d->idle_at = jiffies;
		d->state = "restoring-vin";
	}
	n = strlen(d->controls);
	n += scnprintf(d->controls+n,sizeof(d->controls)-n,"VIN status %08x -> %08x seen=%08x stop=%08x cfmt=%d polarities=%u%u\nY,Cb,Cr:",
		       initial,status,seen,stop_status,vc.cfmt,t->hpol,t->vpol);
	for (unsigned int i=0; i<8; i++) {
		u32 at = stripe_offset(i, vc.width, vc.height);
		post[i][0] = readb(mem+at); post[i][1] = readb(mem+plane+at); post[i][2] = readb(mem+plane+at+1);
		changed += memcmp(pre[i],post[i],3) != 0;
		n += scnprintf(d->controls+n,sizeof(d->controls)-n," %u,%u,%u",post[i][0],post[i][1],post[i][2]);
	}
	scnprintf(d->controls+n,sizeof(d->controls)-n," changed=%u/8\n",changed);
restore:
	if (stop > 0)	/* configured, not started: the same stop before the restore */
		stop = vin_stop(d, ret != -ENOLINK && vin_link(d, &vc), &stop_status, &stop_reset);
	reset_touched |= stop_reset;
	if (stop) {
		/* No pixel clock (or a reset that did not take): VIN is not written or reset here.
		 * While it may still run, its clocks stay on (put_gates) and vin_writer keeps the
		 * frame it was aimed at: once a clock returns VIN may write there again, after this
		 * session has released the pool. The next start stops it with the source's clock
		 * (vin_leftover) and restores this snapshot. */
		d->vin_left = started || stop != -ENOLINK;
		WRITE_ONCE(d->writer_y, d->vin_left ? (READ_ONCE(d->writer_y) ?: frame_y) : 0);
		if (!d->vin_orig_valid) {
			memcpy(d->vin_orig.cfg, saved, sizeof(saved));
			memcpy(d->vin_orig.extra, original_extra, sizeof(original_extra));
			d->vin_orig.ctrl = ctrl;
			d->vin_orig_valid = true;
		}
		d->vin_fault = stop == -ENOLINK ? "stop-no-clock" :
			       stop == -EIO ? "stop-reset-failed" : "stop-busy";
		d->vin_fault_now = stop_status;
		if (ret != -EIO)
			ret = stop == -EIO ? -EIO : -ENOLINK;
	} else {
		WRITE_ONCE(d->writer_y, 0);
		writel(readl(d->vin+VIN_INT_STS) & 0xf,d->vin+VIN_INT_STS);
		restored = restore_fields(d,"vin",d->vin,vin_cfg,ARRAY_SIZE(vin_cfg),saved);
	}
	if (ddr_scope && !vin_ddr_scope(d, false)) restored = false;
	if (!stop && reset_touched &&
	    !restore_fields(d,"vin-extra",d->vin,reset_fields,ARRAY_SIZE(reset_fields),original_extra))
		restored = false;
	if (!stop) {
		writel(ctrl | BIT(31),d->vin+VIN_CNTR);
		cfg_end=readl(d->vin+VIN_CNTR);
		if (((ctrl ^ cfg_end) & ~BIT(31)) || (readl(d->vin+VIN_INT_STS) & BIT(31)) ||
		    (readl(d->vin+VIN_INT_EN) & 0xf)) restored = false;
		d->vin_left = false;
		d->vin_orig_valid = false;
	}
	if (readl(d->sys + SYS_INTC_EN1) & VIN_INTC_BIT) restored = false;
close_gate:
	put_gates(d, gate);
	if ((readl(d->sys+SYS_GATE2) & BIT(9)) != (gate & ~d->vin_held) || !restored) ret = -EIO;
unmap_capture:
	iounmap(mem);
release:
	if (buffered) {
		release_mem_region(buf_phys + 3 * HRX_PRESENT_SLOT_BYTES, 2 * plane);
		release_mem_region(buf_phys + 2 * HRX_PRESENT_SLOT_BYTES, 2 * plane);
		release_mem_region(buf_phys + HRX_PRESENT_SLOT_BYTES, 2 * plane);
	}
	release_mem_region(buf_phys,2*plane);
	if (streaming) d->vin_restored_at = jiffies;
	return ret;
}

/* Apply the packet decoder and stereo audio configuration traced in the
 * factory controller setup. Restore just these fields after loss or stop. */
static int capture_with_audio(struct hdmirx *d)
{
	static const struct rx_field fields[] = {
		{DW_AUD_MUTE_CTRL,0x80180078}, {DW_AUD_SAO_CTRL,0x7ff},
		{DW_AUD_FIFO_CTRL,1}, {DW_AUD_FIFO_TH,0x07ffffff},
		{DW_PDEC_CTRL,0x9ffff171}, {DW_PDEC_ASP_CTRL,0x7c}
	};
	u32 saved[ARRAY_SIZE(fields)], div = readl(d->sys + 0x9c) & 0xff800000;
	u32 pdec;
	int ret;

	read_fields(d->ctrl, fields, ARRAY_SIZE(fields), saved);
	if (saved[2] & 1)
		return -EBUSY;
	pdec = (saved[4] | 0x80000031u) & ~0x40u;
	writel(((pdec | 0x1100) & 0xffff9fbf) | 0x8000 | 0x1fff0000, d->ctrl + DW_PDEC_CTRL);
	writel((saved[5] & ~0x3cu) | 0x44, d->ctrl + DW_PDEC_ASP_CTRL);
	d->saved_pcm_mute = saved[0] & 0x78;
	writel(saved[0] | 0x80180000, d->ctrl + DW_AUD_MUTE_CTRL);
	writel(saved[1] & ~0x7ffu, d->ctrl + DW_AUD_SAO_CTRL);
	writel(saved[2] | 1, d->ctrl + DW_AUD_FIFO_CTRL);
	udelay(20);
	writel(saved[2], d->ctrl + DW_AUD_FIFO_CTRL);
	writel((saved[3] & ~0x07ffffffu) | 0x1406030, d->ctrl + DW_AUD_FIFO_TH);
	/* Golden 0x801ad5f0: ceil(294 MHz / 48 kHz / 128) in [31:23]. */
	sys_rmw(d, 0x9c, 0xff800000, 48u << 23);
	ret = capture_frame(d, true, false, true);
	d->state = "restoring-audio";
	sys_rmw(d, 0x9c, 0xff800000, div);
	if (!restore_fields(d, "hdmi-audio", d->ctrl, fields, ARRAY_SIZE(fields), saved) ||
	    (readl(d->sys + 0x9c) & 0xff800000) != div)
		ret = -EIO;
	d->audio_restored_at = jiffies;
	d->state = "restoring-phy";
	return ret;
}

/* Use the vendor classifier's ten powered counter samples, <6 spread and
 * +/-4 count tolerance. Only the two advertised 8-bpc clocks buy extra time. */
static void check_training_clock(struct hdmirx *d, struct hrx_cold_training *training)
{
	u32 low = 65535, high = 0;
	for (int i = 0; i < 10; i++) {
		u32 value;
		if (o_cancel(d) || !hrx_5v(&d->core) || !(readl(d->phy + PHY_STS) & 2))
			goto absent;
		value = readl(d->phy + PHY_CLKDET) & 0xffff;
		low = min(low, value);
		high = max(high, value);
		if (i < 9) usleep_range(50, 70);
	}
	if (hrx_training_rate(low, high, d->direct1080)) {
		hrx_training_clock(training, 1, msecs_to_jiffies(6000));
		d->training_granted = 1;
		return;
	}
absent:
	training->clock = 0;
}

/* HPD and DDC are handled separately. Only vin-* enables the VIN gate. */
static int link_probe(struct hdmirx *d, const char *name, unsigned long relock_until,
		      struct hrx_cold_training *training)
{
	/* Masks are exactly the fields set/cleared by LIDXZPXh; PHY_CTRL20 has a whole-word write. */
	static const u16 po[] = { PHY_F0, PHY_F4, PHY_EC, PHY_CTRL10, PHY_CTRL04, PHY_CTRL20, PHY_PLL30 };
	static const u32 rw[] = { 0x101, 1, 0x00770000, 0x001c0000, BIT(31), U32_MAX, 9 };
	const u32 mask = BIT(11) | BIT(12);
	u32 gate = 0, if_orig = 0, phy_orig[ARRAY_SIZE(po)];
	u32 ps = 0, cs = 0, clk = 0, clk_min = 65535, clk_max = 0, hsize = 0, vsize = 0;
	u32 ht = 0, vt = 0, b4 = 0, b8 = 0, iff = 0, cfg = 0;
	bool streaming = !strcmp(name, "vin-stream");
	bool reset = !strcmp(name, "vin-reset");
	bool continuous = streaming || !strcmp(name, "vin-cont");
	bool cea_only = streaming || !strcmp(name, "vin-cea");
	bool video = !strcmp(name, "mode-config");
	bool shot = reset || continuous || cea_only || streaming || !strcmp(name, "vin-frame");
	bool eq = shot || video || !strcmp(name,"mode-eq");
	bool timing = eq || !strcmp(name, "mode-timing");
	u32 es[ARRAY_SIZE(eq_fields)], ls[3][ARRAY_SIZE(lane_fields)], vs[ARRAY_SIZE(video_fields)];
	u32 lane_saved=0, eq_ret=0, ac_before=0, ac_active=0, ac_after=0;
	int eq_profile=-1, phy_class=-1;
	bool iface = !strcmp(name, "ctrl-interface"), phy = timing || !strcmp(name, "phy-base");
	bool eq_saved = false, cea_touched = false, cold_phy20 = false;
	bool phy_idle_on_entry = false;
	struct hrx_timing mode = {};
	u32 md_h = 0, md_v = 0, md_bad = 0, cea_saved = 0;
	u32 base_bad = 0, bad_mask = 0, bad_saved = 0, bad_read = 0, gate_read;
	bool restored = true;
	int ret = 0;

	if (!hrx_5v(&d->core)) return -ENOLINK;
	ret = take_gates(d, SYS_GATE2, mask, &gate);
	if (ret)
		return ret;
	if (readl(d->sys + SYS_GATE2) & mask) { ret = -EIO; goto gate_out; }
	usleep_range(100, 200);
	d->controls[0] = 0;
	if (iface) {
		if_orig = readl(d->ctrl + DW_DMI_DISABLE_IF);
		hrx_interface_pulse(&d->core);
		iff = readl(d->ctrl + DW_DMI_DISABLE_IF);
		if ((iff & 0x7f) != 0x7f) ret = -EIO; /* the HC16xx implements the low seven IF bits */
	} else if (phy) {
		for (size_t i = 0; i < ARRAY_SIZE(po); i++)
			phy_orig[i] = readl(d->phy + po[i]);
		phy_idle_on_entry = !(readl(d->phy + PHY_F0) & 1) &&
				    !(readl(d->phy + PHY_CTRL04) & BIT(31));
		hrx_phy_base(&d->core); /* analog setup only; no shared SYS reset pulse */
		cfg = readl(d->phy + PHY_F0);
		if ((cfg & 0x101) != 0x101) { ret = -EIO; goto restore_link; }
		msleep(220); /* receiver initially reports partial lines while locking */
		if (eq) {
			if (streaming) {
				/* The desktop may stop TMDS while +5V and DDC remain high.
				 * Only the powered PHY can tell us when clock returns. */
				ps = readl(d->phy + PHY_STS);
				clk = readl(d->phy + PHY_CLKDET);
				clk_min = clk_max = clk & 0xffff;
				if (!(ps & 2) || clk_min < 35) {
					if (training) training->clock = 0;
					eq_ret = HRX_NOSIGNAL;
					ret = -ENOLINK;
					goto restore_link;
				}
				clk_min = 65535;
				clk_max = 0;
				if (training) {
					check_training_clock(d, training);
					relock_until = hrx_training_until(training);
				}
			}
			ac_before=readl(d->phy+PHY_AC);
			lane_saved=readl(d->phy+PHY_LANE_SEL);
			read_fields(d->phy,eq_fields,ARRAY_SIZE(eq_fields),es);
			for (int l=0;l<3;l++) {
				select_lane(d,l);
				read_fields(d->phy,lane_fields,ARRAY_SIZE(lane_fields),ls[l]);
			}
			select_lane(d,lane_saved);
			eq_saved = true;
			d->diag_deadline=jiffies+msecs_to_jiffies(9000);
			if (relock_until && time_before(relock_until, d->diag_deadline))
				d->diag_deadline = relock_until;
			d->cold_calibration = training;
			eq_ret = hrx_phy_calibrate(&d->core);
			d->cold_calibration = NULL;
			d->diag_deadline=0;
			/* Clock can stabilize during EQ, including just as the short
			 * timer fires. Permit a retry up to the same fixed endpoint. */
			if (training && !training->extended && (int)eq_ret == HRX_CANCEL)
				check_training_clock(d, training);
			ac_active=readl(d->phy+PHY_AC);
			eq_profile=d->core.eq_profile; phy_class=d->core.phy_clk;
			if ((int)eq_ret!=HRX_OK) ret=-ENOLINK;
			if (streaming && (ret || !hrx_signal_ok(&d->core))) {
				ret = -ENOLINK;
				goto restore_link;
			}
			if (cea_only && !ret) {
				cea_touched = true;
				cea_saved = readl(d->ctrl + DW_CEAVID_CONFIG);
				u32 v = (cea_saved & ~0x3c0u) | (10u << 6) | 0x400;
				writel(v | BIT(31), d->ctrl + DW_CEAVID_CONFIG);
				msleep(200);
				writel(v & ~BIT(31), d->ctrl + DW_CEAVID_CONFIG);
			}
			if (video) {
				read_fields(d->ctrl,video_fields,ARRAY_SIZE(video_fields),vs);
				if (!ret) config_video_path(d);
			}
			msleep(180);
		}
	}
	for (unsigned int i = 0; i < 10; i++) {
		clk = readl(d->phy + PHY_CLKDET);
		clk_min = min(clk & 0xffff, clk_min);
		clk_max = max(clk & 0xffff, clk_max);
		usleep_range(1000, 1200);
	}
	ps = readl(d->phy + PHY_STS);
	cs = readl(d->ctrl + DW_PLL_LCK_STS);
	b4 = readl(d->phy + PHY_LOCK_B4); b8 = readl(d->phy + PHY_LOCK_B8);
	hsize = readw(d->ctrl + DW_MD_HACT_PX);
	vsize = readw(d->ctrl + DW_MD_VAL);
	ht = readw(d->ctrl + DW_MD_HT1 + 2); vt = readw(d->ctrl + DW_MD_VTL);
	if (!ret && timing && hrx_signal_ok(&d->core) && clk_min >= 35 && clk_max - clk_min < 6) {
		md_h = readl(d->ctrl + DW_MD_HCTRL1);
		md_v = readl(d->ctrl + DW_MD_VCTRL);
		hrx_mode_selectors(&d->core);
		mode = d->core.t;
		hsize = mode.hact; vsize = mode.vact; ht = mode.htot; vt = mode.vtot;
		if (!hsize || !vsize || ht < hsize || vt < vsize || !hrx_signal_ok(&d->core)) ret = -ENOLINK;
		if (!ret && shot)
			ret = streaming && trialpcm ? capture_with_audio(d) :
				capture_frame(d, streaming, reset, continuous);
		/* vin_link reads these same counters on each frame. With the saved
		 * VCTRL selector reinstalled, a stable 720p source can read 344
		 * active lines and appear to have changed mode on its first IRQ. */
		writel((readl(d->ctrl + DW_MD_HCTRL1) & ~0x20) | (md_h & 0x20), d->ctrl + DW_MD_HCTRL1);
		writel((readl(d->ctrl + DW_MD_VCTRL) & ~0x12) | (md_v & 0x12), d->ctrl + DW_MD_VCTRL);
		md_bad = ((readl(d->ctrl + DW_MD_HCTRL1) ^ md_h) & 0x20) |
			 ((readl(d->ctrl + DW_MD_VCTRL) ^ md_v) & 0x12);
		restored = !md_bad;
	} else if (timing) ret = -ENOLINK;
restore_link:
	if (iface) {
		writel(if_orig, d->ctrl + DW_DMI_DISABLE_IF);
		restored = readl(d->ctrl + DW_DMI_DISABLE_IF) == if_orig;
	} else if (phy) {
		size_t n = 0;
		if (eq_saved) {
			if (cea_touched) {
				writel(cea_saved, d->ctrl + DW_CEAVID_CONFIG);
				if (((readl(d->ctrl + DW_CEAVID_CONFIG) ^ cea_saved) & 0x800007c0))
					restored = false;
			}
			if (video && !restore_fields(d,"ctrl",d->ctrl,video_fields,ARRAY_SIZE(video_fields),vs))
				restored=false;
			for (int l=0;l<3;l++) {
				select_lane(d,l);
				if (!restore_fields(d,"lane",d->phy,lane_fields,ARRAY_SIZE(lane_fields),ls[l]))
					restored=false;
			}
			select_lane(d,lane_saved);
			if (!restore_fields(d,"eq",d->phy,eq_fields,ARRAY_SIZE(eq_fields),es))
				restored=false;
			ac_after=readl(d->phy+PHY_AC);
			n=strlen(d->controls);
			n+=scnprintf(d->controls+n,sizeof(d->controls)-n,
				"ac read-only before/active/after %08x %08x %08x\n", ac_before,ac_active,ac_after);
		}
		for (int i = ARRAY_SIZE(po) - 1; i >= 0; i--)
			writel((readl(d->phy + po[i]) & ~rw[i]) | (phy_orig[i] & rw[i]), d->phy + po[i]);
		usleep_range(1000, 1200);
		for (size_t i = 0; i < ARRAY_SIZE(po); i++) {
			u32 value = readl(d->phy + po[i]);
			n += scnprintf(d->controls+n,sizeof(d->controls)-n,"%02x %08x %08x %08x\n",
				       po[i], rw[i], phy_orig[i], value);
			if ((value ^ phy_orig[i]) & rw[i]) {
				if (streaming && po[i] == PHY_CTRL20 &&
				    hrx_cold_phy20_settled(phy_idle_on_entry, phy_orig[i], value)) {
					cold_phy20 = true;
					continue;
				}
				if (!bad_mask) {
					base_bad = po[i];
					bad_mask = rw[i];
					bad_saved = phy_orig[i];
					bad_read = value;
				}
				restored = false;
			}
		}
	}
gate_out:
	put_gates(d, gate);
	gate_read = readl(d->sys + SYS_GATE2) & mask;
	restored = restored && gate_read == (gate & ~d->vin_held);
	if (!restored) ret = -EIO;
	scnprintf(d->diag, sizeof(d->diag),
		  "%s rc=%d restored=%u tmds=%u counter=%u..%u phy_state=%u pll=%u lanes=%u%u%u "
		  "md=%ux%u total=%ux%u if_before=%03x if_after=%03x active_phy_f0=%08x sync=%ux%u offset=%ux%u md_restore_delta=%02x eq_status=%d eq_profile=%d phy_class=%d",
		  name, ret, restored && !cold_phy20, (ps >> 1) & 1, clk_min, clk_max, clk >> 28, cs & 1,
		  (b4 >> 9) & 1, (b4 >> 25) & 1, (b8 >> 9) & 1,
		  hsize, vsize, ht, vt, if_orig, iff, cfg, mode.hsync, mode.vsync, mode.hofs, mode.vofs, md_bad, (int)eq_ret, eq_profile, phy_class);
	if (cold_phy20) {
		size_t n = strlen(d->diag);
		scnprintf(d->diag + n, sizeof(d->diag) - n, " cold_phy20=00000000->68686868");
	}
	if (!restored) {
		size_t n = strlen(d->diag);
		scnprintf(d->diag + n, sizeof(d->diag) - n,
			  " base_off=%02x mask=%08x before=%08x read=%08x gate2=%08x/%08x",
			  base_bad, bad_mask, bad_saved, bad_read, gate, gate_read);
	}
	if (streaming && trialpcm && d->vin_count) {
		size_t n = strlen(d->diag);
		scnprintf(d->diag + n, sizeof(d->diag) - n,
			  " stop_ms[detect,vin_idle,vin_restore,audio,phy]=%u,%u,%u,%u,%u",
			  jiffies_to_msecs(d->stop_at - d->frame_at),
			  jiffies_to_msecs(d->idle_at - d->stop_at),
			  jiffies_to_msecs(d->vin_restored_at - d->idle_at),
			  jiffies_to_msecs(d->audio_restored_at - d->vin_restored_at),
			  jiffies_to_msecs(jiffies - d->audio_restored_at));
		dev_info(&d->pdev->dev, "%s\n", d->diag);
	}
	return ret;
}

/* One explicit probe per write. None starts VIN, pulses HPD, resets the PHY,
 * or scans an entire register bank. "gates" touches only always-on SYS.
 * Other probes only read one peripheral register after its gate reads back open. */
static ssize_t diagnostic_store(struct device *dev, struct device_attribute *attr,
				const char *buf, size_t count)
{
	struct hdmirx *d = g;
	bool gates = sysfs_streq(buf, "gates");
	bool i2c = sysfs_streq(buf, "ddc-status");
	bool phy = sysfs_streq(buf, "phy-status");
	bool controller = sysfs_streq(buf, "controller-status");
	bool vin = sysfs_streq(buf, "vin-status");
	u32 g0, g2, mask, off, before, after, reg = 0;
	int ret = 0;

	bool gpio_hpd = sysfs_streq(buf, "edid-gpio");
	bool edid = gpio_hpd || sysfs_streq(buf, "edid-poll");
	const char *link = sysfs_streq(buf, "link-read") ? "link-read" :
		sysfs_streq(buf, "ctrl-interface") ? "ctrl-interface" :
		sysfs_streq(buf, "phy-base") ? "phy-base" :
		sysfs_streq(buf, "mode-timing") ? "mode-timing" :
		sysfs_streq(buf, "mode-eq") ? "mode-eq" :
		sysfs_streq(buf, "mode-config") ? "mode-config" :
		sysfs_streq(buf, "vin-frame") ? "vin-frame" :
		sysfs_streq(buf, "vin-cea") ? "vin-cea" :
		sysfs_streq(buf, "vin-reset") ? "vin-reset" :
		sysfs_streq(buf, "vin-cont") ? "vin-cont" : NULL;
	if (!gates && !i2c && !phy && !controller && !vin && !edid && !link) return -EINVAL;
	mutex_lock(&d->lock);
	if (d->removing) { ret = -ENODEV; goto unlock; }
	if (d->session || d->enabled) { ret = -EBUSY; goto unlock; }
	mutex_lock(&d->clock_lock);
	if (link && vin_probe_refused(d, link)) {
		scnprintf(d->diag, sizeof(d->diag),
			  "%s refused: VIN may still run (vin_left); a capture session stops it first", link);
		ret = -EBUSY;
		mutex_unlock(&d->clock_lock);
		goto unlock;
	}
	if (link) {
		scnprintf(d->diag, sizeof(d->diag), "%s prerequisites not met", link);
		ret = link_probe(d, link, 0, NULL);
		mutex_unlock(&d->clock_lock);
		goto unlock;
	}
	if (edid) {
		scnprintf(d->diag, sizeof(d->diag), "edid-poll prerequisites not met");
		ret = edid_probe(d, gpio_hpd);
		mutex_unlock(&d->clock_lock);
		goto unlock;
	}
	g0 = readl(d->sys + SYS_GATE0);
	g2 = readl(d->sys + SYS_GATE2);
	off = i2c ? SYS_GATE0 : SYS_GATE2;
	mask = i2c ? HRX_DDC_GATE0 : HRX_GATE2_BITS;
	before = i2c ? g0 : g2;
	ret = acquire_gates(d, before & mask);
	if (ret) {
		mutex_unlock(&d->clock_lock);
		goto unlock;
	}
	after = readl(d->sys + off);
	if (after & mask) { ret = -EIO; goto restore; }
	usleep_range(100, 200);
	if (i2c) reg = ib(d, I2C_HSR);
	if (controller) reg = readl(d->ctrl + DW_SETUP_CTRL);
	if (phy) reg = readl(d->phy + PHY_STS);
	if (vin) {
		/* VIN only while the PHY (its gate opened with VIN's) reports a pixel clock */
		reg = readl(d->phy + PHY_STS);
		if (reg & 2)
			reg = readl(d->vin + VIN_INT_STS);
		else
			ret = -ENOLINK;
	}
restore:
	release_gates(d, before & mask);
	if ((readl(d->sys + off) & mask) != (before & mask)) ret = -EIO;
	scnprintf(d->diag, sizeof(d->diag),
		  "%.*s rc=%d gate0=%08x gate2=%08x opened=%08x reg=%08x restored=%08x",
		  (int)strcspn(buf, "\n"), buf, ret, g0, g2, after, reg, readl(d->sys + off));
	mutex_unlock(&d->clock_lock);
unlock:
	mutex_unlock(&d->lock);
	return ret ? ret : count;
}

static ssize_t diagnostic_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	ssize_t n;
	mutex_lock(&g->lock);
	n = sysfs_emit(buf, "%s\n", g->diag[0] ? g->diag : "idle");
	mutex_unlock(&g->lock);
	return n;
}
static DEVICE_ATTR_RW(diagnostic);

static ssize_t controls_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	ssize_t n;
	mutex_lock(&g->lock);
	n = sysfs_emit(buf, "phy_offset rw_mask before restored\n%s",g->controls);
	mutex_unlock(&g->lock);
	return n;
}
static DEVICE_ATTR_RO(controls);

static struct attribute *attrs[] = {
	&dev_attr_enable.attr, &dev_attr_status.attr, &dev_attr_regs.attr, &dev_attr_diagnostic.attr, &dev_attr_events.attr, &dev_attr_controls.attr, NULL
};
static const struct bin_attribute *const bin_attrs[] = { &bin_attr_edid, NULL };
static const struct attribute_group group = { .attrs = attrs, .bin_attrs = bin_attrs };

/* ---------------- module ---------------- */

static struct miscdevice direct1080_device;

/* The menu owns the receiver for the lifetime of its open file, including SIGKILL. */
static int session_open(struct inode *ino, struct file *f)
{
	int ret;
	mutex_lock(&g->lock);
	if (g->enabled || g->session)
		ret = -EBUSY;
	else if (!hrx_5v(&g->core))
		ret = -ENOLINK;
	else if (!ddc || !capture)
		ret = -EOPNOTSUPP;
	else if (!(ret = set_enabled(true, f->private_data == &direct1080_device)))
		g->session = true;
	mutex_unlock(&g->lock);
	return ret;
}

static int session_release(struct inode *ino, struct file *f)
{
	mutex_lock(&g->lock);
	set_enabled(false, false);
	spin_lock(&g->present_lock);
	g->buffered = false;
	g->frame_ready = false;
	g->capture_started = false;
	spin_unlock(&g->present_lock);
	g->session = false;
	mutex_unlock(&g->lock);
	return 0;
}

/* The caller keeps its SPIN and playback descriptors open throughout the
 * request. Serialize callers with release and reject stale progress epochs.
 * Only the RX worker may access the powered controller. */
static int request_audio_fifo(struct hdmirx *d, u32 epoch, bool fault_only)
{
	int rc;

	if (!trialpcm)
		return -EOPNOTSUPP;
	mutex_lock(&d->lock);
	spin_lock(&d->audio_lock);
	if (!d->session || !d->audio.pcm48)
		rc = -ENOLINK;
	else if (d->fifo_pulses && epoch == d->fifo_epoch)
		rc = -EALREADY;
	else if (epoch != d->fifo_epoch + !!d->fifo_pulses)
		rc = -ESTALE;
	else if (time_before(jiffies, d->fifo_next))
		rc = -EAGAIN;
	else {
		u32 prior_count = d->fifo_pulses;
		d->fifo_next = jiffies + msecs_to_jiffies(2000);
		d->fifo_deadline = jiffies + msecs_to_jiffies(350);
		d->fifo_result = -ETIMEDOUT;
		d->fifo_fault_only = fault_only;
		d->fifo_pending = true;
		spin_unlock(&d->audio_lock);
		wait_event_timeout(d->fifo_wait, !READ_ONCE(d->fifo_pending),
				   msecs_to_jiffies(350));
		spin_lock(&d->audio_lock);
		d->fifo_pending = false;
		if (d->fifo_pulses != prior_count)
			d->fifo_epoch = epoch;
		rc = d->fifo_result;
	}
	spin_unlock(&d->audio_lock);
	mutex_unlock(&d->lock);
	return rc;
}

static long session_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct hrx_present_done done;
	struct hrx_present_frame f;
	struct present_scanout scan;
	unsigned long flags;
	int rc = 0;

	switch (cmd) {
	case HRX_AUDIO_RESYNC:
	case HRX_AUDIO_RETRY: {
		u32 epoch;
		if (copy_from_user(&epoch, (void __user *)arg, sizeof(epoch))) return -EFAULT;
		return request_audio_fifo(g, epoch, cmd == HRX_AUDIO_RETRY);
	}
	case HRX_PRESENT_ENABLE:
		if (arg) return -EINVAL;
		if (present_scanout(g, &scan)) return -EBUSY;
		spin_lock_irqsave(&g->present_lock, flags);
		if (g->capture_started && !g->buffered)
			rc = -EBUSY;
		else
			g->buffered = true;
		spin_unlock_irqrestore(&g->present_lock, flags);
		return rc;
	case HRX_PRESENT_FRAME:
		spin_lock_irqsave(&g->present_lock, flags);
		if (!g->frame_ready)
			rc = -EAGAIN;
		f = g->present_frame;
		spin_unlock_irqrestore(&g->present_lock, flags);
		if (rc) return rc;
		return copy_to_user((void __user *)arg, &f, sizeof(f)) ? -EFAULT : 0;
	case HRX_PRESENT_DONE:
		if (copy_from_user(&done, (void __user *)arg, sizeof(done))) return -EFAULT;
		rc = present_scanout(g, &scan);
		if (rc) return rc;
		spin_lock_irqsave(&g->present_lock, flags);
		if (!g->frame_ready || done.token != g->present_frame.token) {
			/* Multi-slot capture may publish a newer frame while userspace
			 * waits for DE vblank to latch the previous one. Count a verified
			 * active latch without clearing the newer ready frame. */
			if (g->frame_ready && !scan.held && done.active_y && done.active_c &&
			    hrx_present_page(done.active_y) &&
			    scan.y == done.active_y && scan.c == done.active_c &&
			    scan.shadow_y == scan.y && scan.shadow_c == scan.c) {
				WRITE_ONCE(g->presented, g->presented + 1);
				rc = 0;
			} else {
				rc = -ESTALE;
			}
		} else if (scan.held)
			rc = -EAGAIN;
		else if (done.active_y || done.active_c) {
			if (done.active_y != g->present_frame.y || done.active_c != g->present_frame.c)
				rc = -EINVAL;
			else if (scan.y != done.active_y || scan.c != done.active_c ||
				 scan.shadow_y != scan.y || scan.shadow_c != scan.c)
				rc = -EAGAIN;
			if (!rc) {
				WRITE_ONCE(g->presented, g->presented + 1);
				g->frame_ready = false;
			}
		} else if (scan.queued || scan.active) {
			rc = -EAGAIN;
		} else {
			g->frame_ready = false;
		}
		spin_unlock_irqrestore(&g->present_lock, flags);
		if (!rc) wake_up_all(&g->present_wait);
		return rc;
	default:
		return -ENOTTY;
	}
}

static __poll_t session_poll(struct file *file, poll_table *wait)
{
	poll_wait(file, &g->present_wait, wait);
	return READ_ONCE(g->frame_ready) ? EPOLLIN | EPOLLRDNORM : 0;
}

static const struct file_operations session_ops = {
	.owner = THIS_MODULE, .open = session_open, .release = session_release,
	.unlocked_ioctl = session_ioctl, .poll = session_poll,
};
static struct miscdevice session_device = {
	.minor = MISC_DYNAMIC_MINOR, .name = "luxhdmi", .fops = &session_ops, .mode = 0600,
};

/* Both nodes share the exclusive session and synchronize on g->lock. */
static struct miscdevice direct1080_device = {
	.minor = MISC_DYNAMIC_MINOR, .name = "luxhdmi-1080", .fops = &session_ops, .mode = 0600,
};

static int __init hdmirx_init(void)
{
	struct hdmirx *d;
	int ret;

	d = kzalloc(sizeof(*d), GFP_KERNEL);
	if (!d)
		return -ENOMEM;
	mutex_init(&d->lock);
	mutex_init(&d->clock_lock);
	d->ddr_vf320 = !IS_ENABLED(CONFIG_SMP) &&
		       of_property_match_string(of_root, "compatible", "hichip,hc16xx-d3100") >= 0 &&
		       of_property_match_string(of_root, "model", "Hichip HC16xx D3100 (VF320)") >= 0;
	mutex_init(&d->ddc_service_lock);
	spin_lock_init(&d->ddc_lock);
	spin_lock_init(&d->audio_lock);
	spin_lock_init(&d->present_lock);
	init_waitqueue_head(&d->present_wait);
	init_waitqueue_head(&d->vin_wait);
	init_waitqueue_head(&d->fifo_wait);
	memcpy(d->edid, trialpcm ? hdmirx_audio720_edid : hdmirx_default_edid, sizeof(d->edid));
	d->state = "off";
	d->sys = ioremap(HRX_SYS, 0x2000);
	d->ctrl = ioremap(HRX_CTRL, 0x2000);
	d->phy = ioremap(HRX_PHY, 0x200);
	d->vin = ioremap(HRX_VIN, 0x100);
	d->de = ioremap(0x18808000, 0x1000);
	d->i2c = ioremap(DDC_BASE, 0x40);
	if (!d->sys || !d->ctrl || !d->phy || !d->vin || !d->i2c) {
		ret = -ENOMEM;
		goto unmap;
	}
	hrx_init(&d->core, &ops, d);
	d->pdev = platform_device_register_simple("hc16xx-hdmirx", -1, NULL, 0);
	if (IS_ERR(d->pdev)) {
		ret = PTR_ERR(d->pdev);
		goto unmap;
	}
	g = d;
	ret = register_gates(d);
	if (ret) goto unreg;
	vin_adopt(d);	/* SYS_GATE2 read; references on VIN's gates an earlier instance left open */
	ret = misc_register(&session_device);
	if (ret) goto unreg;
	if (trial1080) {
		ret = misc_register(&direct1080_device);
		if (ret) goto unreg_session;
	}
	ret = sysfs_create_group(&d->pdev->dev.kobj, &group);
	if (ret) {
		if (trial1080) misc_deregister(&direct1080_device);
		goto unreg_session;
	}
	dev_info(&d->pdev->dev, "loaded: gate2 %08x (HRX %s), T21=%u, pinmux T20-23 %08x; write 1 to enable\n",
		 readl(d->sys + SYS_GATE2), readl(d->sys + SYS_GATE2) & HRX_GATE2_BITS ? "gated" : "on",
		 (readl(d->sys + SYS_GPIO3_IN) >> PAD_T21) & 1, readl(d->sys + SYS_PINMUX_T + 20));
	if (d->vin_left)
		dev_warn(&d->pdev->dev, "VIN clock found ungated: VIN may still run until a capture stops it (held %08x)\n",
			 d->vin_held);
	return 0;
unreg_session:
	misc_deregister(&session_device);
unreg:
	unregister_gates(d);	/* clocks taken by vin_adopt stay prepared: the bits stay open */
	platform_device_unregister(d->pdev);
unmap:
	if (d->sys) iounmap(d->sys);
	if (d->ctrl) iounmap(d->ctrl);
	if (d->phy) iounmap(d->phy);
	if (d->vin) iounmap(d->vin);
	if (d->de) iounmap(d->de);
	if (d->i2c) iounmap(d->i2c);
	kfree(d);
	g = NULL;
	return ret;
}

static void __exit hdmirx_exit(void)
{
	struct hdmirx *d = g;

	/* A sysfs enable can already be waiting on this lock. Stop admission
	 * before joining the worker. It releases clock_lock so blocked regs
	 * readers can finish when sysfs_remove_group drains the callbacks. */
	mutex_lock(&d->lock);
	d->removing = true;
	set_enabled(false, false);
	mutex_unlock(&d->lock);
	if (trial1080) misc_deregister(&direct1080_device);
	misc_deregister(&session_device);
	sysfs_remove_group(&d->pdev->dev.kobj, &group);
	if (d->vin_held)
		/* VIN was stopped without a pixel clock and may still run: its gates stay open (the
		 * clock framework warns below that they are still prepared). The next load finds VIN's
		 * clock open, takes references on the open gates (vin_adopt) and its first capture
		 * start stops VIN from its registers (vin_leftover), then gates them. */
		dev_warn(&d->pdev->dev, "VIN may still run: SYS_GATE2 %08x left ungated\n", d->vin_held);
	unregister_gates(d);
	platform_device_unregister(d->pdev);
	iounmap(d->sys);
	iounmap(d->ctrl);
	iounmap(d->phy);
	iounmap(d->vin);
	if (d->de) iounmap(d->de);
	iounmap(d->i2c);
	kfree(d);
}

module_init(hdmirx_init);
module_exit(hdmirx_exit);
MODULE_DESCRIPTION("HC16xx (VF320) HDMI receiver bring-up");
MODULE_LICENSE("GPL");
