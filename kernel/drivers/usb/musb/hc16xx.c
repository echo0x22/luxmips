// SPDX-License-Identifier: GPL-2.0

/*
 * Hichip Technology MUSB Glue Layer
 *
 * Copyright (c) 2021, by Hichip Technology
 *
 *
 * Based on code from
 * Hichip Technology Co., Ltd. <www.hichiptech.com>
 *
 * This file is part of the Inventra Controller Driver for Linux.
 */
#include <linux/module.h>
#include <linux/clk.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/platform_device.h>
#include <linux/dma-mapping.h>
#include <linux/usb/usb_phy_generic.h>
#include <linux/platform_data/usb-omap.h>
#include <linux/version.h>

#include <linux/usb/composite.h>
#include <linux/usb/gadget.h>


#include <linux/delay.h>

#include "musb_core.h"

/* #include <hc_clk_gate.h> -- vendor clock-gating header; forward-port TODO */
#include <linux/time.h>


#define DEBUG

/* DMA disabled for the initial forward-port: bring MUSB up in PIO mode first,
 * wire the vendor hcusbhsdma glue once the controller + intc IRQ path is proven.
 * #define CONFIG_USB_HC_DMA */

#ifdef CONFIG_USB_HC_DMA
#include "hcusbhsdma.h"
#elif defined CONFIG_USB_INVENTRA_DMA
/* musbhs_dma_controller_create() is declared in musb_dma.h (via musb_core.h) */
#endif



/* predefined index for usb controller */
enum {
	USB_PORT_0	= 0,
	USB_PORT_1,
    USB_PORT_MAX
};
struct hcusb_info {
	u8			usb_port;
	const char		*s;
};

struct hcusb_info hcusb_controller[];

/* get usb device mode contorller name */
inline const char *get_udc_name(uint8_t usb_port)
{
    if(usb_port >= USB_PORT_MAX)
        return NULL;
    return hcusb_controller[usb_port].s;
}



/*
 * H16xx specific definitions
 */
/* USB 2.0 OTG module registers */
// #define USB_REVISION_REG 0x00
// #define USB_CTRL_REG 0x04
// #define USB_STAT_REG 0x08
// #define USB_EMULATION_REG 0x0c
// /* 0x10 Reserved */
// #define USB_AUTOREQ_REG 0x14
// #define USB_SRP_FIX_TIME_REG 0x18
// #define USB_TEARDOWN_REG 0x1c
// #define EP_INTR_SRC_REG 0x20
// #define EP_INTR_SRC_SET_REG 0x24
// #define EP_INTR_SRC_CLEAR_REG 0x28
// #define EP_INTR_MASK_REG 0x2c
// #define EP_INTR_MASK_SET_REG 0x30
// #define EP_INTR_MASK_CLEAR_REG 0x34
// #define EP_INTR_SRC_MASKED_REG 0x38
// #define CORE_INTR_SRC_REG 0x40
// #define CORE_INTR_SRC_SET_REG 0x44
// #define CORE_INTR_SRC_CLEAR_REG 0x48
// #define CORE_INTR_MASK_REG 0x4c
// #define CORE_INTR_MASK_SET_REG 0x50
// #define CORE_INTR_MASK_CLEAR_REG 0x54
// #define CORE_INTR_SRC_MASKED_REG 0x58
// /* 0x5c Reserved */
// #define USB_END_OF_INTR_REG 0x60

/* Control register bits */
// #define HC16XX_SOFT_RESET_MASK 1

// #define USB_MENTOR_CORE_OFFSET 0x400

struct hc16xx_glue {
    struct device *dev;
    struct platform_device *musb;
    struct platform_device *phy;
    struct clk *phy_clk;
    struct clk *clk;
};

struct hc_musb_board_data {
    u8 interface_type;
    u8 mode; // usb mode(host/peripheral/otg)
    u16 power;
    unsigned extvbus : 1;
    void (*set_phy_power)(struct musb *musb, u8 on);
    void (*clear_irq)(struct musb *musb);
    void (*set_mode)(struct musb *musb, u8 mode);
    void (*reset)(struct musb *musb);

    bool is_support_host;
    bool is_support_peripheral;
    struct musb *musb;

    // used for detect disconnet or not when in peripheral mode
    bool is_g_connecting;
    bool is_detect_busy;
	bool dis_g_plugout;

    // used for setting usb mode(host/peripheral/otg)
    struct work_struct set_mode_work;

    // used for detecting plugout when working on gadget mode
    struct workqueue_struct *gadget_detect_wq;
    struct delayed_work gadget_detect_work;
};

#define H16XX_MUSB_PORT0 0xB8844000
#define H16XX_MUSB_PORT1 0xB8850000

#define HWREG(x) (*((volatile unsigned long *)(x)))
#define HWREGH(x) (*((volatile unsigned short *)(x)))
#define HWREGB(x) (*((volatile unsigned char *)(x)))

static int hc_musb_set_power(int state);
static void hcmusb_set_phy_power(struct musb *musb, u8 on);
static void hcmusb_clear_irq(struct musb *musb);
static void hcmusb_reset(struct musb *musb);
static void hcmusb_set_mode(struct musb *musb, u8 mode);
static u32 hcmusb_get_port(struct musb *musb);
static int hc_musb_recover(struct musb *musb);
static void setmode_handler(struct work_struct *work);
static void musb_g_timer_workqueue(struct work_struct *work);

static struct usb_phy hc_usb_phy[2];

struct hcusb_info hcusb_controller[] = {
	[USB_PORT_0].s = "musb-hdrc.0.auto",
	[USB_PORT_1].s = "musb-hdrc.1.auto",
	{  } /* end of list */
};

static struct musb_fifo_cfg hcusb_mode_cfg[] = {
    {
        .hw_ep_num = 1,
        .style = FIFO_TX,
        .maxpacket = 512,
    },
    {
        .hw_ep_num = 1,
        .style = FIFO_RX,
        .maxpacket = 512,
    },
    {
        .hw_ep_num = 2,
        .style = FIFO_TX,
        .maxpacket = 512,
    },
    {
        .hw_ep_num = 2,
        .style = FIFO_RX,
        .maxpacket = 512,
    },
    {
        .hw_ep_num = 3,
        .style = FIFO_TX,
        .maxpacket = 512,
    },
    {
        .hw_ep_num = 3,
        .style = FIFO_RX,
        .maxpacket = 512,
    },
    {
        .hw_ep_num = 4,
        .style = FIFO_TX,
        .maxpacket = 512,
    },
    {
        .hw_ep_num = 4,
        .style = FIFO_RX,
        .maxpacket = 512,
    },
    {
        .hw_ep_num = 5,
        .style = FIFO_TX,
        .maxpacket = 512,
    },
    {
        .hw_ep_num = 5,
        .style = FIFO_RX,
        .maxpacket = 512,
    },
};

static struct usb_otg hcmusb_otg[2];

static struct musb_hdrc_config hc_musb_config[2] = {
    {
        .fifo_cfg = hcusb_mode_cfg,
        .fifo_cfg_size = ARRAY_SIZE(hcusb_mode_cfg),
        .multipoint = 1,
        .dyn_fifo = 1,
        .num_eps = 7,
        .ram_bits = 12,
    },
    {
        .fifo_cfg = hcusb_mode_cfg,
        .fifo_cfg_size = ARRAY_SIZE(hcusb_mode_cfg),
        .multipoint = 1,
        .dyn_fifo = 1,
        .num_eps = 7,
        .ram_bits = 12,
    },
};

static struct hc_musb_board_data hc_board_data[2] = {
    {
        .set_phy_power = hcmusb_set_phy_power,
        .clear_irq = hcmusb_clear_irq,
        .reset = hcmusb_reset,
        .set_mode = hcmusb_set_mode,
        .is_support_host = 0,
        .is_support_peripheral = 0,
    },
    {
        .set_phy_power = hcmusb_set_phy_power,
        .clear_irq = hcmusb_clear_irq,
        .reset = hcmusb_reset,
        .set_mode = hcmusb_set_mode,
        .is_support_host = 0,
        .is_support_peripheral = 0,
    },
};

static struct musb_hdrc_platform_data hc_musb_data[2] = {
    {
        .mode = MUSB_HOST, // MUSB_HOST / MUSB_PERIPHERAL,
        .min_power = 25, /* x2 = 50 mA drawn from VBUS as peripheral */
        .power = 250, /* Max 250 mA VBUS for host mode */
        .config = &hc_musb_config[0],
        .board_data = &hc_board_data[0],
    },
    {
        .mode = MUSB_HOST,
        .min_power = 25, /* x2 = 50 mA drawn from VBUS as peripheral */
        .power = 250, /* Max 250 mA VBUS for host mode */
        .config = &hc_musb_config[1],
        .board_data = &hc_board_data[1],
    },
};

static int hc_musb_set_power(int state)
{
    return 0;
}

/*
 * hc16xx_musb_enable - enable interrupts
 */
static void hc16xx_musb_enable(struct musb *musb)
{
    /*
     * The intc 'mc'/'dma' lines are enabled by the irqchip during
     * request_irq (enable word 0x1880003c reads 0x003C0000). Do NOT RMW
     * the shared intc enable word here: it races the irqchip's own RMW of
     * the same register and can drop a neighbour's enable bit on the
     * reset/recovery path. Let the irqchip own it.
     */
}

/*
 * hc16xx_musb_disable - disable HDRC and flush interrupts
 */
static void hc16xx_musb_disable(struct musb *musb)
{
}

#define portstate(stmt) stmt

static void hc16xx_musb_set_vbus(struct musb *musb, int is_on)
{
    WARN_ON(is_on && is_peripheral_active(musb));
}

#define POLL_SECONDS 2

// #if LINUX_VERSION_CODE < KERNEL_VERSION(4, 14, 0)
// static struct timer_list otg_workaround;
// #define DEV_TIMER &otg_workaround
// static void otg_timer(unsigned long _musb)
// #else
// #define DEV_TIMER &musb->dev_timer
// static void otg_timer(struct timer_list *t)
// #endif
// {
// #if LINUX_VERSION_CODE < KERNEL_VERSION(4, 14, 0)
//     struct musb *musb = (void *)_musb;
// #else
//     struct musb *musb = from_timer(musb, t, dev_timer);
// #endif
//     void __iomem *mregs = musb->mregs;
//     u8 devctl = 0;
//     unsigned long flags = 0;

//     /*
//      * We poll because AM35x's won't expose several OTG-critical
//      * status change events (from the transceiver) otherwise.
//      */
//     devctl = musb_readb(mregs, MUSB_DEVCTL);
//     dev_dbg(musb->controller, "Poll devctl %02x (%s)\n", devctl,
//         usb_otg_state_string(musb->xceiv->otg->state));

//     spin_lock_irqsave(&musb->lock, flags);
//     switch (musb->xceiv->otg->state) {
//     case OTG_STATE_A_WAIT_BCON:
//         devctl &= ~MUSB_DEVCTL_SESSION;
//         musb_writeb(musb->mregs, MUSB_DEVCTL, devctl);

//         devctl = musb_readb(musb->mregs, MUSB_DEVCTL);
//         if (devctl & MUSB_DEVCTL_BDEVICE) {
//             musb->xceiv->otg->state = OTG_STATE_B_IDLE;
//             MUSB_DEV_MODE(musb);
//         } else {
//             musb->xceiv->otg->state = OTG_STATE_A_IDLE;
//             MUSB_HST_MODE(musb);
//         }
//         break;
//     case OTG_STATE_A_WAIT_VFALL:
//         musb->xceiv->otg->state = OTG_STATE_A_WAIT_VRISE;
//         break;
//     case OTG_STATE_B_IDLE:
//         devctl = musb_readb(mregs, MUSB_DEVCTL);
//         if (devctl & MUSB_DEVCTL_BDEVICE)
//             mod_timer(DEV_TIMER, jiffies + POLL_SECONDS * HZ);
//         else
//             musb->xceiv->otg->state = OTG_STATE_A_IDLE;
//         break;
//     default:
//         break;
//     }
//     spin_unlock_irqrestore(&musb->lock, flags);
// }

// static void hc16xx_musb_try_idle(struct musb *musb, unsigned long timeout)
// {
//     static unsigned long last_timer = 0;

//     if (timeout == 0)
//         timeout = jiffies + msecs_to_jiffies(3);

//     /* Never idle if active, or when VBUS timeout is not set as host */
//     if (musb->is_active ||
//         (musb->a_wait_bcon == 0 &&
//          musb->xceiv->otg->state == OTG_STATE_A_WAIT_BCON)) {
//         dev_dbg(musb->controller, "%s active, deleting timer\n",
//             usb_otg_state_string(musb->xceiv->otg->state));
//         del_timer(DEV_TIMER);
//         last_timer = jiffies;
//         return;
//     }

//     if (time_after(last_timer, timeout) && timer_pending(DEV_TIMER)) {
//         dev_dbg(musb->controller,
//             "Longer idle timer already pending, ignoring...\n");
//         return;
//     }
//     last_timer = timeout;

//     dev_dbg(musb->controller,
//         "%s inactive, starting idle timer for %u ms\n",
//         usb_otg_state_string(musb->xceiv->otg->state),
//         jiffies_to_msecs(timeout - jiffies));
//     mod_timer(DEV_TIMER, timeout);
// }

static irqreturn_t hc_musb_isr_handler(int irq, void *hci)
{
    struct musb *musb = hci;
    __attribute__((unused)) void __iomem *reg_base = musb->ctrl_base;
    struct device *dev = musb->controller;
    struct musb_hdrc_platform_data *plat = dev_get_platdata(dev);
    struct hc_musb_board_data *data = plat->board_data;
    unsigned long flags;
    irqreturn_t ret = IRQ_NONE;
    u32 epintr = 0, usbintr = 0;
    int err = 0;
    u32 musb_mregs = (u32)musb->mregs;

    spin_lock_irqsave(&musb->lock, flags);

    /* tx(l), rx(h) */
    musb->int_rx = HWREGH(musb_mregs + MUSB_INTRRX);
    musb->int_tx = HWREGH(musb_mregs + MUSB_INTRTX);
    musb->int_rx &= HWREGH(musb_mregs + MUSB_INTRRXE);
    musb->int_tx &= HWREGH(musb_mregs + MUSB_INTRTXE);
    epintr = musb->int_rx | musb->int_tx;

    usbintr = HWREGB(musb_mregs + MUSB_INTRUSB);
    usbintr &= HWREGB(musb_mregs + MUSB_INTRUSBE);

    musb->int_usb = usbintr;

    // ulIndex = hcmusb_get_port(musb);

    err = musb->int_usb & MUSB_INTR_VBUSERROR;
    // u8 devctl = musb_readb(musb_mregs, MUSB_DEVCTL);
    if (err) {
        printk("---->musb int vbus err\n");
        musb->int_usb &= ~MUSB_INTR_VBUSERROR;
        musb->xceiv->otg->state = OTG_STATE_A_WAIT_VFALL;
        // mod_timer(DEV_TIMER, jiffies + POLL_SECONDS * HZ);
        WARNING("VBUS error workaround (delay coming)\n");
    }

    if (plat->mode == MUSB_HOST) {
        MUSB_HST_MODE(musb);
        //musb->xceiv->otg->state = OTG_STATE_A_WAIT_VRISE;
        // musb->xceiv->otg->state = OTG_STATE_B_HOST;
        musb->xceiv->otg->state = OTG_STATE_B_HOST;
        // musb->xceiv->otg->state = OTG_STATE_A_HOST;
        portstate(musb->port1_status |= USB_PORT_STAT_POWER);
        // del_timer(DEV_TIMER);
    } else if (plat->mode == MUSB_PERIPHERAL) {
        musb->is_active = 0;
        MUSB_DEV_MODE(musb);
        musb->xceiv->otg->state = OTG_STATE_B_PERIPHERAL;
        // musb->xceiv->otg->state = OTG_STATE_A_PERIPHERAL;
        portstate(musb->port1_status &= ~USB_PORT_STAT_POWER);
    }

    /* Drop spurious RX and TX if device is disconnected */
    if (musb->int_usb & MUSB_INTR_DISCONNECT) {
        musb->int_tx = 0;
        musb->int_rx = 0;
	}

    #if 1 //TODO: add method for gadget mode disconnect
    if( (plat->mode == MUSB_PERIPHERAL) && \
            (!musb->int_tx) && (!musb->int_rx) && \
            ((musb->int_usb & MUSB_INTR_SUSPEND) == MUSB_INTR_SUSPEND) && \
            (data->is_g_connecting == true) && \
            (data->is_detect_busy == false)){
        // printk("==> usb gadget mode : suppend interrupt\n");
        queue_delayed_work(data->gadget_detect_wq,
                        &data->gadget_detect_work,
                        msecs_to_jiffies(100));
    }
    #endif

    if (musb->int_tx || musb->int_rx || musb->int_usb)
        ret |= musb_interrupt(musb);

    /* EOI needs to be written for the IRQ to be re-asserted. */
    if (ret == IRQ_HANDLED || epintr || usbintr) {
        /* clear level interrupt */
		// if (data->clear_irq)
		//     data->clear_irq(musb);
        /* write EOI */
        //musb_writel(reg_base, USB_END_OF_INTR_REG, 0);
    }

    /* Poll for ID change */
    // if (musb->xceiv->otg->state == OTG_STATE_B_IDLE)
    //     mod_timer(DEV_TIMER, jiffies + POLL_SECONDS * HZ);

    spin_unlock_irqrestore(&musb->lock, flags);

    return ret;
}

static int hc16xx_musb_set_mode(struct musb *musb, u8 musb_mode)
{
    struct device *dev = musb->controller;
    struct musb_hdrc_platform_data *plat = dev_get_platdata(dev);
    struct hc_musb_board_data *data = plat->board_data;
    int retval = 0;

    if (data->set_mode)
        data->set_mode(musb, musb_mode);
    else
        retval = -EIO;

    return retval;
}

static int hc16xx_musb_init(struct musb *musb)
{
    struct device *dev = musb->controller;
    struct musb_hdrc_platform_data *plat = dev_get_platdata(dev);
    struct hc_musb_board_data *data = plat->board_data;
    struct platform_device *parent = to_platform_device(dev->parent);
    __attribute__((unused)) void __iomem *reg_base = musb->ctrl_base;
    u32 rev = 0;
    int err = 0;
    u32 tmpVal = 0;
    u32 ulIndex = 0x0;

	/* clear level interrupt */
	if (data->clear_irq)
		data->clear_irq(musb);

    ulIndex = hcmusb_get_port(musb);
    if (ulIndex != 0 && ulIndex != 1)
        return -1;
    /*
     * USB0/USB1 controller clock is left enabled by the bootloader (the RTOS
     * drives MUSB before handoff, and the BL log shows "[musb] connect").
     * Vendor did hc_clk_enable(USBn_CLK) via hc_clk_gate.h -- forward-port that
     * (clk framework or a ctrl_base clock-gate poke) only if probe shows the
     * clock is actually off.
     */

    err = device_property_read_u32(&parent->dev, "ctrl_base", &tmpVal);
    if (err < 0)
        dev_err(dev, "---->usb#%u get ctrl base error\n", ulIndex);

    musb->ctrl_base = (void __iomem *)tmpVal;

    /* Returns zero if e.g. not clocked */
    rev = musb_readl(musb->mregs, MUSB_HWVERS);
    if (!rev)
        return -ENODEV;

    hc_usb_phy[ulIndex].otg = &hcmusb_otg[ulIndex];
    err = usb_phy_init(&hc_usb_phy[ulIndex]);
    if (err < 0)
        dev_err(dev, "---->usb#%u phy init failed\n", ulIndex);

    musb->xceiv = &hc_usb_phy[ulIndex];

// #if LINUX_VERSION_CODE < KERNEL_VERSION(4, 14, 0)
//     setup_timer(DEV_TIMER, otg_timer, (unsigned long)musb);
// #else
//     timer_setup(DEV_TIMER, otg_timer, 0);
// #endif

    /* Reset the controller */
    //musb_writel(reg_base, USB_CTRL_REG, HC16XX_SOFT_RESET_MASK);

    /* Start the on-chip PHY and its PLL. */
    if (data->set_phy_power)
        data->set_phy_power(musb, 1);

    /* Reset the musb */
    if (data->reset)
        data->reset(musb);

    musb->isr = hc_musb_isr_handler;

	data->musb = musb;
	INIT_WORK(&data->set_mode_work, setmode_handler);

    data->gadget_detect_wq = alloc_workqueue("hcusb_g_det", WQ_UNBOUND, 0);
    if(!data->gadget_detect_wq) {
        pr_err("cannot alloc workqueue for gadget detecting\n");
		return -1;
    }
    INIT_DELAYED_WORK(&data->gadget_detect_work,
            (void *)musb_g_timer_workqueue);

    return 0;
}

static int hc16xx_musb_exit(struct musb *musb)
{
    struct device *dev = musb->controller;
    struct musb_hdrc_platform_data *plat = dev_get_platdata(dev);
    struct hc_musb_board_data *data = plat->board_data;
    // u32 ulIndex = hcmusb_get_port(musb);

    // del_timer_sync(DEV_TIMER);

    /* Shutdown the on-chip PHY and its PLL. */
    if (data->set_phy_power)
        data->set_phy_power(musb, 0);

    /* probe-failure cleanup may run before xceiv is attached -- guard it
     * and never put the static hc_usb_phy[] transceiver whose .dev is NULL
     * (which would fault in put_device() during unbind/rebind). */
    if (!IS_ERR_OR_NULL(musb->xceiv) && musb->xceiv->dev)
        usb_put_phy(musb->xceiv);

    return 0;
}

static void hc16xx_read_fifo(struct musb_hw_ep *hw_ep, u16 len, u8 *buf)
{
    u8 *dst = buf;
    u32 copy_left = len;
    void __iomem *fifo = hw_ep->fifo;

    while (copy_left) {
        if (!IS_ALIGNED((u32)dst, 4) || copy_left < 4) {
            *dst++ = __raw_readb(fifo);
            copy_left--;
            continue;
        }
        if (copy_left >= 4) {
            ioread32_rep(fifo, dst, copy_left >> 2);
            dst += copy_left & ~0x03;
            copy_left &= 0x03;
        }
    }
}

static void hc16xx_write_fifo(struct musb_hw_ep *hw_ep, u16 len,
                    const u8 *buf)
{
    const u8 *src = buf;
    void __iomem *fifo = hw_ep->fifo;
    u32 copy_left = len;

    if (unlikely(len == 0))
        return;

    prefetch((u8 *)src);

    while (copy_left) {
        if (!IS_ALIGNED((u32)src, 4) || copy_left < 4) {
            __raw_writeb(*src, fifo);
            src++;
            copy_left--;
            continue;
        }
        if (copy_left >= 4) {
            iowrite32_rep(fifo, src, copy_left >> 2);
            src += copy_left & ~0x03;
            copy_left &= 0x03;
        }
    }
}

#ifdef CONFIG_USB_INVENTRA_DMA
/* USB1 (the on-board RTL8733BU) can wedge HS-DMA when an RX packet is
 * short or not word-aligned. Use PIO for the entire port, rather than
 * enabling DMA for part of an URB and unmapping it on the final packet.
 * USB0 retains its original DMA controller and mass-storage behavior.
 * The glue's DT index is stable across probe order and unbind/rebind.
 */
static bool usb1_pio = true;
module_param(usb1_pio, bool, 0444);
MODULE_PARM_DESC(usb1_pio, "Use PIO on HC16xx USB1 (default true)");

static struct dma_controller *hc16xx_inventra_dma_init(struct musb *musb,
                                                      void __iomem *base)
{
    u32 index;

    if (usb1_pio && musb->controller->parent &&
        !device_property_read_u32(musb->controller->parent, "index_num", &index) &&
        index == USB_PORT_1) {
        dev_info(musb->controller, "HC16xx USB1: PIO (HS-DMA disabled)\n");
        return NULL;
    }
    return musbhs_dma_controller_create(musb, base);
}
#endif

static const struct musb_platform_ops hc16xx_ops = {
    .quirks = MUSB_DMA_INVENTRA | MUSB_INDEXED_EP,
    .init = hc16xx_musb_init,
    .exit = hc16xx_musb_exit,

    .read_fifo = hc16xx_read_fifo,
    .write_fifo = hc16xx_write_fifo,

#ifdef CONFIG_USB_HC_DMA
    .dma_init = hc_musbhs_dma_controller_create,
    .dma_exit = hc_musbhs_dma_controller_destroy,
#elif defined CONFIG_USB_INVENTRA_DMA
    .dma_init = hc16xx_inventra_dma_init,
    .dma_exit = musbhs_dma_controller_destroy,
#endif
    .enable = hc16xx_musb_enable,
    .disable = hc16xx_musb_disable,

    .set_mode = hc16xx_musb_set_mode,
    // .try_idle = hc16xx_musb_try_idle,
    .recover = hc_musb_recover,

    .set_vbus = hc16xx_musb_set_vbus,
};

static const struct platform_device_info hc16xx_dev_info[2] = {
    {
        .name = "musb-hdrc",
        .id = PLATFORM_DEVID_AUTO,
        .dma_mask = DMA_BIT_MASK(32),
    },
    {
        .name = "musb-hdrc",
        .id = PLATFORM_DEVID_AUTO,
        .dma_mask = DMA_BIT_MASK(32),
    },
};

#if LINUX_VERSION_CODE < KERNEL_VERSION(4, 9, 0)
static u8 musb_get_mode(struct device *dev)
{
    enum usb_dr_mode mode;

    mode = usb_get_dr_mode(dev);
    switch (mode) {
    case USB_DR_MODE_HOST:
        return MUSB_PORT_MODE_HOST;

    case USB_DR_MODE_PERIPHERAL:
        return MUSB_PORT_MODE_GADGET;

    case USB_DR_MODE_UNKNOWN:
    case USB_DR_MODE_OTG:
    default:
        return MUSB_PORT_MODE_DUAL_ROLE;
    }
}
#endif

static int hc16xx_probe(struct platform_device *pdev)
{
    struct musb_hdrc_platform_data *plat = NULL;
    struct platform_device *musb;
    struct hc16xx_glue *glue;
    struct platform_device_info pinfo;
    struct clk *phy_clk;
    struct clk *clk;
    u32 ulIndex = 0x0;
    int err = 0;
    int ret = -ENOMEM;

    glue = kzalloc(sizeof(*glue), GFP_KERNEL);
    if (!glue)
        goto err0;

    ulIndex = 0xFF;
    err = device_property_read_u32(&pdev->dev, "index_num", &ulIndex);
    if (err < 0) {
        printk("---->probe get index num error\n");
    }
    if (ulIndex >= ARRAY_SIZE(hc_musb_data)) {
        dev_err(&pdev->dev, "index_num must be 0 or 1\n");
        kfree(glue);
        return -EINVAL;
    }

    plat = &hc_musb_data[ulIndex];
    plat->mode = musb_get_mode(&pdev->dev);

    phy_clk = NULL;
    clk = NULL;

    glue->dev = &pdev->dev;
    glue->phy_clk = phy_clk;
    glue->clk = clk;

    plat->platform_ops = &hc16xx_ops;

    glue->phy = usb_phy_generic_register();
    if (IS_ERR(glue->phy)) {
        ret = PTR_ERR(glue->phy);
        goto err7;
    }
    platform_set_drvdata(pdev, glue);

    /*
     * 7.1 forward-port: DT IRQs are resolved lazily from the parent's of_node
     * and are NOT present in pdev->resource, and the synthetic child musb
     * device has no of_node -- so the vendor's "pinfo.res = pdev->resource"
     * left the child without the "mc"/"dma" IRQs ("IRQ mc not found"). Build
     * an explicit resource table (mem + named IRQs) for the child here.
     */
    {
        static struct resource musb_res[2][3];
        struct resource *mem = platform_get_resource(pdev, IORESOURCE_MEM, 0);
        int irq_mc = platform_get_irq_byname(pdev, "mc");
        int irq_dma = platform_get_irq_byname(pdev, "dma");
        struct resource *r = musb_res[ulIndex & 1];

        if (!mem || irq_mc <= 0 || irq_dma <= 0) {
            dev_err(&pdev->dev, "missing res (mem=%p mc=%d dma=%d)\n",
                    mem, irq_mc, irq_dma);
            ret = -ENODEV;
            goto err8;
        }
        r[0] = *mem;
        r[1] = (struct resource){ .start = irq_mc, .end = irq_mc,
                                  .flags = IORESOURCE_IRQ, .name = "mc" };
        r[2] = (struct resource){ .start = irq_dma, .end = irq_dma,
                                  .flags = IORESOURCE_IRQ, .name = "dma" };
        dev_info(&pdev->dev, "musb%u: mem %pR mc=%d dma=%d\n",
                 ulIndex, mem, irq_mc, irq_dma);

        pinfo = hc16xx_dev_info[ulIndex];
        pinfo.parent = &pdev->dev;
        pinfo.res = r;
        pinfo.num_res = 3;
        pinfo.data = plat;
        pinfo.size_data = sizeof(*plat);
    }

    glue->musb = musb = platform_device_register_full(&pinfo);
    if (IS_ERR(musb)) {
        ret = PTR_ERR(musb);
        dev_err(&pdev->dev, "failed to register musb device: %d\n",
            ret);
        goto err8;
    }

    return 0;

err8:
    usb_phy_generic_unregister(glue->phy);

err7:
    clk_disable(clk);

    // err6:
    clk_disable(phy_clk);

    // err5:
    clk_put(clk);

    // err4:
    clk_put(phy_clk);

    // err3:
    kfree(glue);

err0:
    return ret;
}

static void hc16xx_remove(struct platform_device *pdev)
{
    struct hc16xx_glue *glue = platform_get_drvdata(pdev);

    pr_debug("$$$:  hc16xx_remove\n");

    platform_device_unregister(glue->musb);
    usb_phy_generic_unregister(glue->phy);
    clk_disable(glue->clk);
    clk_disable(glue->phy_clk);
    clk_put(glue->clk);
    clk_put(glue->phy_clk);
    kfree(glue);
}

#ifdef CONFIG_PM_SLEEP
static int hc16xx_suspend(struct device *dev)
{
    struct hc16xx_glue *glue = dev_get_drvdata(dev);
    struct musb_hdrc_platform_data *plat = dev_get_platdata(dev);
    struct hc_musb_board_data *data = plat->board_data;

    /* Shutdown the on-chip PHY and its PLL. */
    /* set_phy_power(musb, on) needs a musb ptr not in scope here; PM PHY power
     * is not needed for initial bring-up -- forward-port TODO. */
    (void)data;

    clk_disable(glue->phy_clk);
    clk_disable(glue->clk);

    return 0;
}

static int hc16xx_resume(struct device *dev)
{
    struct hc16xx_glue *glue = dev_get_drvdata(dev);
    struct musb_hdrc_platform_data *plat = dev_get_platdata(dev);
    struct hc_musb_board_data *data = plat->board_data;
    int ret = 0;

    /* Start the on-chip PHY and its PLL. */
    (void)data;	/* set_phy_power(musb,on): PM PHY power TODO (see suspend) */

    ret = clk_enable(glue->phy_clk);
    if (ret) {
        dev_err(dev, "failed to enable PHY clock\n");
        return ret;
    }

    ret = clk_enable(glue->clk);
    if (ret) {
        dev_err(dev, "failed to enable clock\n");
        return ret;
    }

    return 0;
}
#endif

static const struct of_device_id hc16xx_id_table[] = {
    {
        .compatible = "hichip,hc16xx-musb",
    },
    {},
};
MODULE_DEVICE_TABLE(of, hc16xx_id_table);

static SIMPLE_DEV_PM_OPS(hc16xx_pm_ops, hc16xx_suspend, hc16xx_resume);

static struct platform_driver hc16xx_driver = {
    .probe = hc16xx_probe,
    .remove = hc16xx_remove,
    .driver =
        {
            .name = "musb-hc16xx",
            .pm = &hc16xx_pm_ops,
            .of_match_table = of_match_ptr(hc16xx_id_table),
        },
};

MODULE_DESCRIPTION("H16xx MUSB Glue Layer");
MODULE_AUTHOR("Brad Yan <brad.yan@hichiptech.com>");
MODULE_LICENSE("GPL v2");
module_platform_driver(hc16xx_driver);

#define SCTRL_DEVRST0_USB0 ((uint32_t)0x10000000)
#define SCTRL_DEVRST1_USB1 ((uint32_t)0x20000000)
#define SCTRL_DEVCLKRST1_USB0 ((uint32_t)0x01000000)
#define SCTRL_DEVCLKRST1_USB1 ((uint32_t)0x02000000)
#define USB_O_UTMI 0x00000380
#define USB_O_VBUS 0x00000381
#define USB_O_POWER 0x00000001 // USB Power
#define USB_POWER_SOFTCONN 0x00000040 // Soft Connect/Disconnect

static void hcmusb_set_phy_power(struct musb *musb, u8 on)
{
    u32 musb_base = (u32)musb->mregs;
    u32 ulTmpVal = 0x10;
    switch (musb->port_mode) {
    case MUSB_HOST:
    case MUSB_OTG:
        ulTmpVal = 0x8c; // disable OTG, host mode
        break;
    case MUSB_PERIPHERAL:
        ulTmpVal = 0x9c; // disable OTG, peripheral mode
        break;
    default:
        printk(" ==> musb: set phy power error\n");
        break;
    }
    if (on) {
        *((uint32_t *)(musb_base + USB_O_UTMI)) &= 0xFFFFFF6F;
        *((uint32_t *)(musb_base + USB_O_UTMI)) |= (0x01 | ulTmpVal);
        udelay(900);
        *((uint32_t *)(musb_base + USB_O_UTMI)) &= ~(0x01);
    } else {
        *((uint32_t *)(musb_base + USB_O_UTMI)) |= (0x01 | ulTmpVal);
        *((uint32_t *)(musb_base + USB_O_UTMI)) &= 0xFFFFFF6F;
    }
    dev_dbg(musb->controller,
        " ==> musb: hcmusb_set_phy_power:port#%u, on:%u, mode:%u (%u:host, %u:peripheral, %u:otg)\n",
        hcmusb_get_port(musb), on, musb->port_mode, MUSB_HOST,
        MUSB_PERIPHERAL, MUSB_OTG);

    return;
}


static void hcmusb_clear_irq(struct musb *musb)
{
    return;
}



static void hcmusb_reset(struct musb *musb)
{
    u32 musb_base = (u32)musb->mregs;
    uint8_t tmp;

    switch (musb_base) {
    case H16XX_MUSB_PORT0:
        printk("---> usb#0 reset\n");
        *((volatile uint32_t *)(0xB8800064)) &= ~SCTRL_DEVCLKRST1_USB0;
        udelay(900);
        *((volatile uint32_t *)(0xB8800080)) |= SCTRL_DEVRST0_USB0;
        udelay(900);
        *((volatile uint32_t *)(0xB8800080)) &= ~SCTRL_DEVRST0_USB0;

        /* set disconnect threshold voltage */
        tmp = *((volatile uint8_t*)0xB8845004);
        tmp &= ~(0xf << 4);
        tmp |= (0xd << 4);  // 675mV
        *((volatile uint8_t*)0xB8845004) = tmp;

        /* 降低CPU访问USB IO寄存器的时钟频率为99MZ */
        *((volatile uint8_t*)0xB880007c) |= (0x1 << 12);

#if 0 // !note: 目前不需要配置usb physetting
    /* 配置usb physetting */
    *((volatile uint8_t*)0xB8845100) = 0x1f; // [2:0] always enable pre-emphasis
    *((volatile uint8_t*)0xB8845102) = 0x56; // [6:4] HS eye tuning
    *((volatile uint8_t*)0xB8845103) = 0xe0; // [6:2] odt, default:0xd4,0xfc:fastest rise time; 0xc0:slowest rise time. bit7 default is 1
    *((volatile uint8_t*)0xB8845105) = 0xbc; // [4:2] TX HS pre_emphasize stength
#endif

        break;
    case H16XX_MUSB_PORT1:
        printk("---> usb#1 reset\n");
        *((volatile uint32_t *)(0xB8800064)) &= ~SCTRL_DEVCLKRST1_USB1;
        udelay(900);
        *((volatile uint32_t *)(0xB8800084)) |= SCTRL_DEVRST1_USB1;
        udelay(900);
        *((volatile uint32_t *)(0xB8800084)) &= ~SCTRL_DEVRST1_USB1;

        /* set disconnect threshold voltage */
        tmp = *((volatile uint8_t*)0xB8845104);
        tmp &= ~(0xf << 4);
        tmp |= (0xd << 4);  // 675mV
        *((volatile uint8_t*)0xB8845104) = tmp;

        /* 降低CPU访问USB IO寄存器的时钟频率为99MZ */
        *((volatile uint8_t*)0xB880007c) |= (0x1 << 13);

#if 0 // !note: 目前不需要配置usb physetting
    /* 配置usb physetting */
    *((volatile uint8_t*)0xB8845000) = 0x1f; // [2:0] always enable pre-emphasis
    *((volatile uint8_t*)0xB8845002) = 0x56; // [6:4] HS eye tuning
    *((volatile uint8_t*)0xB8845003) = 0xe0; // [6:2] odt, default:0xd4,0xfc:fastest rise time; 0xc0:slowest rise time. bit7 default is 1
    *((volatile uint8_t*)0xB8845005) = 0xbc; // [4:2] TX HS pre_emphasize stength
#endif

        break;
    default:
        dev_err(musb->controller, "---------->musb reset error\n");
        break;
    }
    hcmusb_set_phy_power(musb, 1);

    HWREGB(musb_base + USB_O_POWER) &= (~USB_POWER_SOFTCONN);
    // msleep(100);
    udelay(900);
    HWREGB(musb_base + USB_O_POWER) |= USB_POWER_SOFTCONN;
//    msleep(5);
    udelay(900);

    return;
}

static void __hcmusb_16xx_set_mode(struct musb *musb, u8 mode)
{
    u32 musb_base = (u32)musb->mregs;
    u8 reg;

    // struct device *dev = musb->controller;
    // struct musb_hdrc_platform_data *plat = dev_get_platdata(dev);
    // struct hc_musb_board_data *data = plat->board_data;

    printk("---> usb#%u mode : 0x%u (0x%x:host, 0x%x:peripheral, 0x%x:otg)\n",
            hcmusb_get_port(musb),
            mode, MUSB_HOST, MUSB_PERIPHERAL, MUSB_OTG);

    if (mode == MUSB_HOST) {
        HWREGB(musb_base + USB_O_UTMI) = (0x1 << 7);
        udelay(1);

        reg = HWREGB(musb_base + USB_O_UTMI);
        reg |= ((0x1 << 7) | (0x3 << 2)); // disable OTG function
        reg &= ~(0x1 << 4); // set as host mode
        HWREGB(musb_base + USB_O_UTMI) = reg;
    } else if (mode == MUSB_PERIPHERAL) {
        HWREGB(musb_base + USB_O_UTMI) = ((0x1 << 7) | (0x1 << 4));
        mdelay(1);

        reg = HWREGB(musb_base + USB_O_UTMI);
        reg |= ((0x1 << 7) | (0x3 << 2)); // disable OTG function
        reg |= (0x1 << 4); // set as peripheral
        HWREGB(musb_base + USB_O_UTMI) = reg;
    } else if (mode == MUSB_OTG) {
        pr_warn("not support OTG mode now !!!");
        // return;
    } else {
        pr_err("musb : error usb mode(%u) !!!\n", mode);
        return;
    }

    reg = HWREGB(musb_base + MUSB_DEVCTL);
    reg &= ~MUSB_DEVCTL_SESSION;
    HWREGB(musb_base + MUSB_DEVCTL) = reg;
    mdelay(1);

    reg = HWREGB(musb_base + MUSB_DEVCTL);
    reg |= MUSB_DEVCTL_SESSION;
    HWREGB(musb_base + MUSB_DEVCTL) = reg;

    reg = HWREGB(musb_base + MUSB_POWER);
    reg |= MUSB_POWER_SOFTCONN;
    HWREGB(musb_base + MUSB_POWER) = reg;
    mdelay(1);
}


static void __hcmusb_15xx_set_mode(struct musb *musb, u8 mode)
{
    u32 musb_base = (u32)musb->mregs;
    u8 reg;
    u32 usb_port = hcmusb_get_port(musb);

    printk("---> usb#%u mode : 0x%u (0x%x:host, 0x%x:peripheral, 0x%x:otg)\n",
            hcmusb_get_port(musb),
            mode, MUSB_HOST, MUSB_PERIPHERAL, MUSB_OTG);

    if (mode == MUSB_HOST) {
        if(usb_port == 0){
            reg = HWREGB(musb_base + USB_O_UTMI);
            reg |= (0x1 << 7);  // bit[7]=1  OTG_DIS
            HWREGB(musb_base + USB_O_UTMI) = reg;
        }else{
            reg = HWREGB(musb_base + USB_O_UTMI);
            reg &= ~(0x1 << 6);  // bit[6]=0 id=0
            HWREGB(musb_base + USB_O_UTMI) = reg;
        }
    } else if (mode == MUSB_PERIPHERAL) {
        if(usb_port == 0){
            reg = HWREGB(musb_base + USB_O_UTMI);
            reg &= ~(0x1 << 7);  // bit[7]=0  OTG_DIS
            HWREGB(musb_base + USB_O_UTMI) = reg;
            HWREGH(musb_base + 0x1020) = 0x10c0; //configure phy vbus/avalid/bvalid =1
        }else{
            reg = HWREGB(musb_base + USB_O_UTMI);
            reg |= (0x1 << 6);  // bit[6]=1 id=1
            HWREGB(musb_base + USB_O_UTMI) = reg;
        }
    } else if (mode == MUSB_OTG) {
        pr_warn("not support OTG mode now !!!");
        // return;
    } else {
        pr_err("musb : error usb mode(%u) !!!\n", mode);
        return;
    }

    reg = HWREGB(musb_base + MUSB_DEVCTL);
    reg &= ~MUSB_DEVCTL_SESSION;
    HWREGB(musb_base + MUSB_DEVCTL) = reg;
    mdelay(1);

    reg = HWREGB(musb_base + MUSB_DEVCTL);
    reg |= MUSB_DEVCTL_SESSION;
    HWREGB(musb_base + MUSB_DEVCTL) = reg;

    reg = HWREGB(musb_base + MUSB_POWER);
    reg |= MUSB_POWER_SOFTCONN;
    HWREGB(musb_base + MUSB_POWER) = reg;
    mdelay(1);
}


static void hcmusb_set_mode(struct musb *musb, u8 mode)
{
   	void __iomem    *regs;
    u32 chipset;
    struct device *dev;
    struct musb_hdrc_platform_data *plat;
    struct hc_musb_board_data *data;

    regs = musb->mregs;
    chipset = *(volatile u32 *)(0xb8800000);
    chipset = (chipset >> 16) & 0xffff;
    dev = musb->controller;
    plat = dev_get_platdata(dev);
    data = plat->board_data;

    /* Reset the musb */
    if (data->reset) {
        data->reset(musb);
    }

	/*  Set INT enable registers, enable interrupts */
	musb->intrtxe = musb->epmask;
	musb_writew(regs, MUSB_INTRTXE, musb->intrtxe);
	musb->intrrxe = musb->epmask & 0xfffe;
	musb_writew(regs, MUSB_INTRRXE, musb->intrrxe);
	musb_writeb(regs, MUSB_INTRUSBE, 0xf7);

    musb_platform_enable(musb);

    if(chipset == 0x1600)
        __hcmusb_16xx_set_mode(musb, mode);
    else
        __hcmusb_15xx_set_mode(musb, mode);

    plat->mode = mode;
    data->mode = mode;

    if (plat->mode == MUSB_HOST) {
        MUSB_HST_MODE(musb);
        musb->xceiv->otg->state = OTG_STATE_B_HOST;
        // del_timer(DEV_TIMER);
    } else if (plat->mode == MUSB_PERIPHERAL) {
        musb->is_active = 0;
        MUSB_DEV_MODE(musb);
        musb->xceiv->otg->state = OTG_STATE_B_PERIPHERAL;
    }

    schedule_work(&data->set_mode_work);
}


static u32 hcmusb_get_port(struct musb *musb)
{
    return ((u32)musb->mregs == H16XX_MUSB_PORT0 ? 0 : 1);
}



static int hc_musb_recover(struct musb *musb)
{
    u32 musb_base = (u32)musb->mregs;
    u32 chipset, usb_port;
    u8 reg;

    struct device *dev = musb->controller;
    struct musb_hdrc_platform_data *plat = dev_get_platdata(dev);
    struct hc_musb_board_data *data = plat->board_data;

    reg = HWREGB(musb_base + MUSB_DEVCTL);
    if((reg & (0x1 << 7)) == 0x0){
        dev_warn( musb->controller, "usb port#%u : HOST mode\n",
            hcmusb_get_port(musb));
        mdelay(1);
        return 0;
    }

    dev_warn(musb->controller, "usb port#%u : recover as HOST mode from BABBLE\n",
            hcmusb_get_port(musb));

    chipset = *(volatile u32 *)(0xb8800000);
    chipset = (chipset >> 16) & 0xffff;
    if(chipset == 0x1600){
        /* Reset the musb */
        if (data->reset)
            data->reset(musb);
        __hcmusb_16xx_set_mode(musb, MUSB_HOST);
    }else{
        // patch: usb#0 放开VBUS
        usb_port = hcmusb_get_port(musb);
        if( (usb_port == 0) && \
                (HWREG(musb_base + USB_O_UTMI + 0x4) == 0x1f)){
            HWREGB(musb_base + USB_O_UTMI) &= ~(0x1 << 7);
            HWREGH(musb_base + 0x1020) = 0x0;
            udelay(10);
            dev_warn(musb->controller, "--> 0x%x(word): 0x%lx\n",
                musb_base + USB_O_UTMI,
                HWREG(musb_base + USB_O_UTMI));
            dev_warn(musb->controller, "--> 0x%x(word): 0x%lx\n",
                musb_base + USB_O_UTMI + 0x4,
                HWREG(musb_base + USB_O_UTMI + 0x4));
        }

        __hcmusb_15xx_set_mode(musb, MUSB_HOST);

        //!note: 如果usb#0的状态机依然为0x1F, 那就有可能是因为 VBUS pin
        //       此时外接一个上拉电路, 这里需要将整个usb#0复位
        if(HWREG(musb_base + USB_O_UTMI + 0x4) == 0x1f)
            hcmusb_set_mode(musb, MUSB_HOST);
    }

    return 0;
}



#include <linux/stddef.h>
#include <linux/kernel.h>

static void setmode_handler(struct work_struct *work)
{
    struct hc_musb_board_data *data =
        container_of(work, struct hc_musb_board_data, set_mode_work);
    struct musb *musb = data->musb;
    struct device *dev = musb->controller;
    struct musb_hdrc_platform_data *plat = dev_get_platdata(dev);
    u8 mode = data->mode;

    if (mode == MUSB_HOST) {
        if ((data->is_support_host == 0) &&
            (data->is_support_peripheral == 0)) {
            data->is_support_host = 1;
            data->is_support_peripheral = 1;
            musb_gadget_setup(musb);
        }
#if LINUX_VERSION_CODE < KERNEL_VERSION(4, 17, 0)
        musb->port_mode = MUSB_PORT_MODE_HOST;
#else
        musb->port_mode = MUSB_HOST;
#endif
    } else if (mode == MUSB_PERIPHERAL) {
        if ((data->is_support_host == 0) &&
            (data->is_support_peripheral == 0)) {
            data->is_support_host = 1;
            data->is_support_peripheral = 1;
            musb_host_setup(musb, plat->power);
        }
#if LINUX_VERSION_CODE < KERNEL_VERSION(4, 17, 0)
        musb->port_mode = MUSB_PORT_MODE_GADGET;
#else
        musb->port_mode = MUSB_PERIPHERAL;
#endif
    } else if (mode == MUSB_OTG) {
        pr_warn(" ==> setmode_handler --> not support OTG mode now !!!");
        // musb_host_setup(musb, plat->power);
        // musb_gadget_setup(musb);
    } else {
        pr_err(" ==> setmode_handler --> musb : error usb mode(%u) !!!\n",
               mode);
		return;
	}
}

static void musb_g_timer_workqueue(struct work_struct *work)
{
#define LINE_STATE_MASK     (BIT_MASK(2) | BIT_MASK(3))
#define LINE_STATE_CHIP_K   (BIT_MASK(3))

    struct hc_musb_board_data *data =
        container_of(work, struct hc_musb_board_data, gadget_detect_work.work);
    struct musb *musb = data->musb;
    struct device *dev = musb->controller;
    struct musb_hdrc_platform_data *plat = dev_get_platdata(dev);
    uint32_t flags = 0;
    void __iomem *musb_base = musb->mregs;
    uint8_t reg;
    u8 power;
    ktime_t start;
    bool is_disconnect = false;

    printk(" ==> [%s:%d] musb timer\n", __FUNCTION__, __LINE__);

    if(plat->mode != MUSB_PERIPHERAL)
        return;

    spin_lock_irqsave(&musb->lock, flags);

    data->is_detect_busy = true;

    power = musb_readb(musb_base, MUSB_POWER);
	power |= MUSB_POWER_RESUME;
	musb_writeb(musb_base, MUSB_POWER, power);

    // mdelay(20);
    mdelay(50);

    start = ktime_get();

    // loop not more than 50ms
    do {
        reg = *((volatile uint8_t *)(musb_base + 0x383));
        if((reg & LINE_STATE_MASK) == LINE_STATE_CHIP_K) {
            is_disconnect = true;
            break;
        }
    } while (ktime_to_ms(ktime_sub(ktime_get(), start)) < 50);

    // note: must read register before stop resume signal
    power = musb_readb(musb_base, MUSB_POWER);
	power &= ~MUSB_POWER_RESUME;
	musb_writeb(musb_base, MUSB_POWER, power);

    if(!is_disconnect) {
        spin_unlock_irqrestore(&musb->lock, flags);
        data->is_detect_busy = false;
        return;
    }

    dev_info(dev, "==> usb gadget mode : disconnet\n");
    musb->int_tx = 0;
    musb->int_rx = 0;
    musb->int_usb = MUSB_INTR_DISCONNECT;
    // data->is_g_connecting = false;

    musb_interrupt(musb);

    data->is_detect_busy = false;
    spin_unlock_irqrestore(&musb->lock, flags);
}

struct usb_udc {
	struct usb_gadget_driver	*driver;
	struct usb_gadget		*gadget;
	struct device			dev;
	struct list_head		list;
	bool				vbus;
};

void musb_g_disconnect_notify(struct usb_composite_dev *cdev)
{
	int index;
    struct usb_udc *udc = cdev->gadget->udc;
	char *envp[2] = { "USB_STATE=DISCONNECTED", NULL };

	for (index = 0; index < 2; index++) {
		if (!strcmp(hcusb_controller[index].s,
			    dev_name(&cdev->gadget->udc->dev)))
			goto found;
	}

	pr_err("couldn't find an available UDC\n");
	return;

found:

    if(hc_board_data[index].is_g_connecting != false) {
        printk(" ==> usb#%d gadget disconnet\n", index);

        kobject_uevent_env(&udc->dev.kobj, KOBJ_CHANGE, envp);

       // sys_notify_event(USB_GADGET_NOTIFY_DISCONNECT,
       //                     (void *)(hcusb_controller[index].s));
        hc_board_data[index].is_g_connecting = false;
    }
}
EXPORT_SYMBOL_GPL(musb_g_disconnect_notify);

void musb_g_connect_notify(struct usb_composite_dev *cdev)
{
	int index;
    struct usb_udc *udc = cdev->gadget->udc;
	char *envp[2] = { "USB_STATE=CONFIGURED", NULL };

	for (index = 0; index < 2; index++) {
		if (!strcmp(hcusb_controller[index].s,
			    dev_name(&cdev->gadget->udc->dev)))
			goto found;
	}

	pr_err("couldn't find an available UDC\n");
	return;

found:
	if (hc_board_data[index].is_g_connecting != true) {
		printk(" ==> usb#%d gadget connet\n", index);

        kobject_uevent_env(&udc->dev.kobj, KOBJ_CHANGE, envp);
		// sys_notify_event(USB_GADGET_NOTIFY_CONNECT,
		// 		 (void *)(hcusb_controller[index].s));
		hc_board_data[index].is_g_connecting = true;
	}
}
EXPORT_SYMBOL_GPL(musb_g_connect_notify);

