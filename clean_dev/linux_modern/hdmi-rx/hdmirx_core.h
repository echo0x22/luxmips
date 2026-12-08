/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * HC16xx (VF320 / HiChip D3100) HDMI receiver core: Synopsys DesignWare HDMI RX controller
 * at 0x18810000, HiChip analog PHY at 0x18814000, video-in DMA ("VIN", HDMI instance) at
 * 0x18862000. OS-independent: all I/O goes through struct hrx_ops so the same code runs in
 * the kernel module and in the host trace test (tests/), which replays the vendor driver's
 * emulated MMIO sequence (docs/linux/reverse/HDMI_RX.md, "Emulated vendor trace").
 *
 * Every register write below is the vendor libviddrv.a write, in the vendor order; the
 * vendor function is named in a comment as obf8@file:line (see HDMI_RX.md for the map).
 * Loops are bounded and cancellable; the vendor loops are not.
 */
#ifndef HDMIRX_CORE_H
#define HDMIRX_CORE_H

#ifdef __KERNEL__
#include <linux/types.h>
#else
#include <stdint.h>
typedef uint32_t u32;
typedef uint16_t u16;
typedef uint8_t u8;
#endif

/* physical register blocks */
#define HRX_SYS		0x18800000u
#define HRX_CTRL	0x18810000u
#define HRX_PHY		0x18814000u
#define HRX_VIN		0x18862000u

/* SYS registers used */
#define SYS_GATE0	0x060	/* clock gates, 1 = gated: bit 27 = I2C4_CLK (DDC slave I2C3) */
#define SYS_GATE1	0x064	/* bit 6 = VIN_CLK (other VIN instance, not needed for HDMI) */
#define SYS_RESET	0x084	/* bit 13 = HDMI RX PHY, bit 12 = DDC I2C3, bit 2 = VIN (HDMI) */
#define SYS_GATE2	0x08c	/* bit 9 = VID_HDMI (VIN), bit 11 = HRX, bit 12 = HRX_IAUDCLK */
#define SYS_GPIO3_IN	0x350	/* GPIO bank 3 input: bit 21 = T21 (+5V / plugged) */
#define SYS_PINMUX_T	0x560	/* one byte per T pad */
#define SYS_DDR_PRI0	0x1010	/* DDR arbiter priorities, touched by vendor hdmi_rx_start */
#define SYS_DDR_PRI1	0x1080

#define HRX_GATE2_BITS	((1u << 9) | (1u << 11) | (1u << 12))
#define HRX_DDC_GATE0	(1u << 27)

#define PAD_T21		21	/* HPD / +5V detect */
#define PAD_T22		22	/* DDC SDA = UART0 TX */
#define PAD_T23		23	/* DDC SCL = UART0 RX */

/* DesignWare HDMI RX controller (names from the vendor DWARF, = Synopsys names) */
#define DW_SETUP_CTRL	0x000	/* bit0 hot_plug_detect, 27:24 hot_plug_detect_input_A..D */
#define DW_PLL_LCK_STS	0x030	/* bit0 pll_locked */
#define DW_ERR_PROTECT	0x084
#define DW_HDMI_STS	0x0bc	/* bit8 hs_pol_adj, bit9 vs_pol_adj */
#define DW_HDCP_CTRL	0x0c0
#define DW_HDCP_SETTINGS 0x0c4
#define DW_HDCP_SEED	0x0c8
#define DW_HDCP_BKSV1	0x0cc
#define DW_HDCP_BKSV0	0x0d0
#define DW_HDCP_KEY1	0x0d8
#define DW_HDCP_KEY0	0x0dc
#define DW_HDCP_STS	0x0fc	/* bit0 key write ok */
#define DW_MD_HCTRL1	0x140	/* bit5 hact_pix_src */
#define DW_MD_HT1	0x14c	/* 15:0 hofs_pix, 31:16 htot_pix */
#define DW_MD_HACT_PX	0x150
#define DW_MD_VCTRL	0x158	/* bit4 v_offs_lin_mode */
#define DW_MD_VOL	0x164
#define DW_MD_VAL	0x168
#define DW_MD_VTL	0x170
#define DW_MD_STS	0x180	/* bit3 ilace */
#define DW_AUD_FIFO_CTRL 0x240
#define DW_AUD_FIFO_STS 0x27c
#define DW_AUD_FIFO_ISTS 0xfb0
#define DW_AUD_FIFO_TH	0x244
#define DW_AUD_MUTE_CTRL 0x258
#define DW_AUD_SAO_CTRL	0x260
#define DW_VENDOR_2C0	0x2c0	/* written a<<2 by the vendor (QGWpWKyd); not a Synopsys register */
#define DW_PDEC_CTRL	0x300
#define DW_PDEC_ERR_FILTER 0x33c
#define DW_PDEC_ASP_CTRL 0x340
#define DW_PDEC_STS	0x360	/* bit18 avi_rcv, bit28 dvidet */
#define DW_PDEC_AUD_STS	0x364	/* [3:0] sample, DSD, DST, HBR */
#define DW_PDEC_GCP_AVMUTE 0x380	/* bit1 SET_AVMUTE */
#define DW_PDEC_AVI_HB	0x3a0
#define DW_PDEC_AVI_PB	0x3a4
#define DW_CEAVID_CONFIG 0x400
#define DW_VENDOR_418	0x418	/* bit0 polled after PLL lock ("CEA en") */
#define DW_PDEC_ISTS	0xf80
#define DW_PDEC_ICLR	0xf88
#define DW_AUD_CEC_ICLR	0xfa0
#define DW_AUD_FIFO_ICLR 0xfb8
#define DW_MD_IEN	0xfcc
#define DW_MD_ICLR	0xfd0
#define DW_HDMI_ICLR	0xfe8
#define DW_DMI_SW_RST	0xff0
#define DW_DMI_DISABLE_IF 0xff4
#define DW_CEC_CTRL	0x1f00
#define DW_CEC_ADDR_L	0x1f14
#define DW_CEC_ADDR_H	0x1f18
#define DW_CEC_LOCK	0x1fc0
#define DW_CEC_WAKEUP	0x1fc4

/* HiChip HDMI RX PHY */
#define PHY_STS		0x000	/* bit1 TMDS clock present */
#define PHY_CTRL04	0x004
#define PHY_CTRL08	0x008	/* bit26 bypass_clk_det_status, equ_nc_peac fields */
#define PHY_REFCNT	0x00c	/* reference counter, byte-swapped 16 bit */
#define PHY_CTRL10	0x010
#define PHY_CTRL14	0x014
#define PHY_EQ18	0x018
#define PHY_EQ1C	0x01c
#define PHY_CTRL20	0x020
#define PHY_CTRL2C	0x02c
#define PHY_PLL30	0x030
#define PHY_PLL30_REFCLK 0x0187000du	/* rMnqIrfn: PLL onto its reference clock (da_pll_refclk_sel) */
#define PHY_2C_REFCLK	0x01001e00u	/* yYBkBGyf with it */
#define PHY_CTRL34	0x034
#define PHY_CLKDET	0x054	/* 15:0 measured clock counter, 31:28 phy_init_state (8 = done) */
#define PHY_A0		0x0a0
#define PHY_AC		0x0ac
#define PHY_B0		0x0b0
#define PHY_LOCK_B4	0x0b4	/* bit9 ch0 lock, bit25 ch1 lock */
#define PHY_LOCK_B8	0x0b8	/* bit9 ch2 lock */
#define PHY_EC		0x0ec
#define PHY_F0		0x0f0	/* bit0 dphd_en, bit8 ana_rstn, 11:9 eq trigger */
#define PHY_F4		0x0f4	/* bit0 hd_rstn */
#define PHY_LANE_SEL	0x100
#define PHY_LANE_104	0x104
#define PHY_LANE_EDGE	0x108
#define PHY_LANE_130	0x130
#define PHY_HIST	0x140	/* 16 histogram words, 0x140..0x17c */

/* VIN (HDMI instance) */
#define VIN_CNTR	0x00	/* bit0 en, bit9 continuous capture, bit31 hw_cfg_update */
#define VIN_INT_EN	0x04
#define VIN_INT_STS	0x08	/* 3:0 W1C (finish, frame start, overflow, input err), bit31 busy */
#define VIN_COUNT	0x0c	/* 12:0 pixels per line, 27:16 lines */
#define VIN_CFG0	0x10
#define VIN_CFG1	0x14
#define VIN_RGB_SET	0x20
#define VIN_RGB_C00	0x24
#define VIN_RGB_C01	0x28
#define VIN_RGB_C10	0x2c
#define VIN_RGB_C12	0x30
#define VIN_RGB_C21	0x34
#define VIN_Y_O		0x50
#define VIN_C_O		0x54
#define VIN_Y_E		0x58
#define VIN_C_E		0x5c
#define VIN_H_SYNC	0x70
#define VIN_OV_SYNC	0x74
#define VIN_EV_SYNC	0x78
#define VIN_H_ACT	0x7c
#define VIN_OV_ACT	0x80
#define VIN_EV_ACT	0x84

struct hrx_ops {
	u32 (*rd)(void *c, u32 pa);
	u16 (*rd16)(void *c, u32 pa);
	void (*wr)(void *c, u32 pa, u32 v);
	void (*wr8)(void *c, u32 pa, u8 v);
	void (*delay_us)(void *c, unsigned int us);	/* may sleep */
	int (*cancelled)(void *c);			/* nonzero: abort long operations */
	void (*log)(void *c, const char *msg, u32 a, u32 b);
	/* atomic read-modify-write of SYS_RESET, whose other bits belong to other blocks */
	void (*sys_rmw)(void *c, u32 pa, u32 clr, u32 set);
};

struct hrx_timing {
	u32 htot, hsync, hofs, hact;	/* pixels */
	u32 vtot, vsync, vofs, vact;	/* lines */
	u32 ilace, hpol, vpol;
	u32 tmds_khz;			/* from the PHY clock class */
	u32 fps_milli;
};

struct hrx_audio {
	u32 cts, n, rate, header, payload, sample_status, fifo_status;
	int pcm48;
};

void hrx_audio_rate(struct hrx_audio *a, u32 tmds_khz, u32 packet_status);

enum hrx_result { HRX_OK = 1, HRX_NOSIGNAL = 0, HRX_CANCEL = -1, HRX_TIMEOUT = -2 };

struct hrx {
	const struct hrx_ops *ops;
	void *ctx;
	int phy_clk;		/* index into the vendor clock table, -1 unknown */
	int phy_factor;		/* 0..3: x1, x1.25, x1.5, x2 (deep colour) */
	u32 clk_counter;	/* last PHY_CLKDET sample */
	int eq_profile;		/* 0..3 which vendor EQ profile was accepted, -1 none */
	u32 avi_hb, avi_pb, pdec_sts, hdmi_sts, md_sts;
	int vic, cfmt;		/* AVI: VIC, Y1Y0 (0 RGB, 1 422, 2 444) */
	int dvi;
	struct hrx_timing t;
	u32 ddr_saved[2];
	int ddr_touched;
};

/* the vendor 16-entry PHY clock table (T_PHY_CLK_PARAM, libviddrv .data) */
struct hrx_phy_clk {
	u32 det;		/* expected PHY_CLKDET counter at factor 1 */
	u32 pll_manual;		/* PHY_PLL30 base */
	u32 sample_edge;	/* PHY_LANE_EDGE base */
	u32 clk_hz;
	u32 cpi_min, cpp_min, cpi_max, cpp_max;
};
extern const struct hrx_phy_clk hrx_phy_clks[16];

void hrx_init(struct hrx *h, const struct hrx_ops *ops, void *ctx);
u32 hrx_5v(struct hrx *h);			/* +5V / cable present (T21 input) */
u32 hrx_5v_vote(struct hrx *h);			/* ten samples of it, strict majority */
int hrx_phy_park(struct hrx *h);		/* PLL onto its reference clock; 1: PHY reports a clock */
int hrx_vin_clock(struct hrx *h);		/* PHY 0x00 bit 1: TMDS clock or the parked reference */
void hrx_interface_pulse(struct hrx *h);
void hrx_phy_base(struct hrx *h);
int hrx_phy_calibrate(struct hrx *h);
void hrx_ctrl_open(struct hrx *h);		/* hdmi_rx_init: interface reset, CEC */
void hrx_start(struct hrx *h, int ddr_prio);	/* hdmi_rx_start minus DDC/EDID */
void hrx_hpd(struct hrx *h, int on);		/* SETUP_CTRL hot_plug_detect only */
int hrx_acquire(struct hrx *h, unsigned int max_tries);	/* wKNgHRIL + iSZRPwBT */
void hrx_mode_selectors(struct hrx *h);
int hrx_measure(struct hrx *h);			/* AVI, DVI, polarity, MD timing */
int hrx_signal_ok(struct hrx *h);
void hrx_arm(struct hrx *h);			/* vendor post-connect writes */		/* 5V, TMDS clock, PLL, channel lock */
void hrx_stop(struct hrx *h);

/* pinmux hook for the HPD pulse (T21 function 3 = controller HPD output, 0 = GPIO input) */
void hrx_pinmux(struct hrx *h, unsigned int pad, u8 func);

/* VIN: capture into two-plane MB (tile mode 0, 32x16) buffers, 4:2:0 or 4:2:2 */
struct hrx_vin_cfg {
	u32 width, height;	/* active picture from hrx_measure */
	int cfmt;		/* input colour: 0 RGB, 1 YCbCr 4:2:2, 2 YCbCr 4:4:4 */
	int out420;		/* 1: store 4:2:0 (display plane format), 0: 4:2:2 */
};
u32 hrx_capture_clock(const struct hrx *h, int allow1080);
u32 hrx_vin_pitch(u32 width);			/* bytes per tile row of 32-pixel tiles / 16 rows */
u32 hrx_vin_plane_size(u32 width, u32 rows);
int hrx_vin_setup(struct hrx *h, const struct hrx_vin_cfg *cfg);	/* sub-reset unless busy (1 read);
									   HRX_NOSIGNAL: no clock after it */
void hrx_vin_configure_idle(struct hrx *h, const struct hrx_vin_cfg *cfg);
int hrx_vin_set_buffer(struct hrx *h, u32 y_phys, u32 c_phys);	/* HRX_NOSIGNAL: +5V gone */
void hrx_vin_enable(struct hrx *h, int on);
void hrx_vin_disable(struct hrx *h);		/* vendor vin_disable, window starts read back */
int hrx_vin_quiesce(struct hrx *h, int link);	/* 1: disabled with a clock, 0: left untouched */
u32 hrx_vin_status(struct hrx *h);		/* VIN_INT_STS, W1C of the low 4 bits */

#endif
