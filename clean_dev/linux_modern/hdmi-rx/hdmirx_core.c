// SPDX-License-Identifier: GPL-2.0-only
/*
 * HC16xx HDMI receiver core, ported from the vendor libviddrv.a (HCRTOS SDK 2024.02,
 * src/bus/hdmi_rx/ and src/driver/vin/H1600/) by decompilation + Unicorn emulation.
 * Comments name the vendor function as obf8@cu:line; HDMI_RX.md lists them.
 * Differences from the vendor on purpose: bounded/cancellable loops, no HDCP keys
 * (zeros are loaded as the vendor does without a key), no GPIO/HRX interrupts (polled),
 * no CEC interrupt enable, RMW instead of plain writes to the shared SYS reset register
 * (through ops->sys_rmw, atomic in the kernel).
 * VIN and its pixel clock: after a loss hrx_vin_quiesce() parks the PLL on its reference clock
 * and touches VIN only if the PHY then reports a clock, as the vendor's unplug, unlock and
 * mode-change interrupts do. The vendor itself still disables VIN without a reported clock in
 * two places: hdmi_rx_stop, which checks nothing, and its task after a park that found none.
 * Here a stop disables VIN only after hrx_signal_ok() (+5V, PHY clock, PLL and lane locks) or
 * after a park that reported a clock, and touches VIN not at all otherwise.
 * Buffer writes vote +5V before each word as the vendor does. The module (hdmirx_main.c) checks
 * the PHY clock (PHY 0x00 bit 1, alone or within hrx_signal_ok or present_signal) before each
 * VIN access or short run of accesses, and again after each sleep or wait (the 10 ms VIN reset
 * pulses here and in the module, the busy polls, the frame waits) before VIN is touched again.
 * Within a run (a stop's disable, a restore, a configuration) no further check is made: a
 * check narrows the window in which the source can leave, it cannot close it. The module's busy
 * wait and VIN reset after a stop go against the vendor (it has neither); hdmirx_main.c
 * vin_idle() says why they are kept.
 */
#include "hdmirx_core.h"
#ifdef __KERNEL__
#include <linux/math64.h>
#endif

/* ACR and Audio InfoFrame from the locked link. The PCM profile advertises
 * only LPCM. CT=0 means the source describes the format in the stream. */
void hrx_audio_rate(struct hrx_audio *a, u32 tmds_khz, u32 packet_status)
{
	unsigned long long numerator, hz;
	u32 denominator;

	a->rate = a->pcm48 = 0;
	if (!a->cts || !a->n || a->cts > 0xfffff || a->n > 0xfffff ||
	    !tmds_khz || tmds_khz > 600000)
		return;
	denominator = 128 * a->cts;
	numerator = (unsigned long long)tmds_khz * 1000 * a->n + denominator / 2;
#ifdef __KERNEL__
	hz = div_u64(numerator, denominator);
#else
	hz = numerator / denominator;
#endif
	if (hz > 0xffffffffu)
		return;
	a->rate = hz;
	a->pcm48 = (a->sample_status & 15) == 1 && hz >= 47760 && hz <= 48240 &&
		(a->header & 0x1fff) == 0xa01 &&
		((a->payload >> 4) & 15) <= 1 && (a->payload & 7) <= 1 &&
		!(a->payload >> 24) &&
		(!(a->payload & 0x1c00) || (a->payload & 0x1c00) == 0xc00) &&
		!(packet_status & (1u << 28));
}

#define RD(a)		h->ops->rd(h->ctx, (a))
#define RD16(a)		h->ops->rd16(h->ctx, (a))
#define WR(a, v)	h->ops->wr(h->ctx, (a), (v))
#define WR8(a, v)	h->ops->wr8(h->ctx, (a), (v))
#define DELAY(us)	h->ops->delay_us(h->ctx, (us))
#define STOP()		(h->ops->cancelled && h->ops->cancelled(h->ctx))
#define LOG(m, a, b)	do { if (h->ops->log) h->ops->log(h->ctx, (m), (a), (b)); } while (0)

#define C(off)		(HRX_CTRL + (off))
#define P(off)		(HRX_PHY + (off))
#define S(off)		(HRX_SYS + (off))
#define V(off)		(HRX_VIN + (off))

static inline void rmw(struct hrx *h, u32 a, u32 clr, u32 set)
{
	WR(a, (RD(a) & ~clr) | set);
}

/* SYS_RESET carries the reset bits of other blocks: the host makes the RMW atomic */
static void sys_rmw(struct hrx *h, u32 a, u32 clr, u32 set)
{
	if (h->ops->sys_rmw)
		h->ops->sys_rmw(h->ctx, a, clr, set);
	else
		rmw(h, a, clr, set);
}

/* JYzkYIgaJoDStzWbvZyBqvhFMFUemrCe: T_PHY_CLK_PARAM[16] (det, pll_manual, sample_edge, clk) */
const struct hrx_phy_clk hrx_phy_clks[16] = {
	{ 440, 0x0107490c, 0x00105d74,  27000000, 9, 4, 2, 4 },
	{ 220, 0x0107110c, 0x00107ac0,  54000000, 1, 1, 2, 4 },
	{ 160, 0x0107110c, 0x0016a8c8,  74250000, 1, 1, 2, 4 },
	{  80, 0x01071108, 0x0025c3f8, 148500000, 1, 1, 4, 4 },
	{  40, 0x01071108, 0x00970fe0, 297000000, 1, 1, 4, 4 },
	{ 110, 0x01071108, 0x0025c3f8, 108000000, 1, 1, 4, 4 },
	{ 135, 0x0107110c, 0x0025c3f8,  89000000, 1, 1, 2, 4 },
	{ 183, 0x0107110c, 0x00108780,  65000000, 1, 1, 2, 4 },
	{ 140, 0x0107110c, 0x0015d200,  85500000, 1, 1, 2, 4 },
	{ 297, 0x0107110c, 0x000a1e80,  40000000, 1, 1, 2, 4 },
	{ 472, 0x0107490c, 0x000747c0,  25200000, 9, 4, 2, 4 },
	{  95, 0x01071108, 0x0025c3f8, 125000000, 1, 1, 4, 4 },
	{  88, 0x01071108, 0x0025c3f8, 135000000, 1, 1, 4, 4 },
	{  73, 0x01071108, 0x0025c3f8, 162000000, 1, 1, 4, 4 },
	{ 126, 0x0107110c, 0x0025c3f8,  95000000, 1, 1, 2, 4 },
	{ 168, 0x0107110c, 0x0016a8c8,  70000000, 1, 1, 2, 4 },
};
/* WHWLAzct's local copy of the counters (entry 8 is 139 here, 140 in the table above) */
static const u32 clk_det[16] = { 440, 220, 160, 80, 40, 110, 135, 183, 139, 297, 472, 95, 88, 73, 126, 168 };
/* sLsMAdCvlmCkCFywzFmGsVQNaZkFsvcs = {1.0, 1.25, 1.5, 2.0}, kept as quarters (no FPU in the kernel) */
static const u32 factor_q[4] = { 4, 5, 6, 8 };

/* (u32)(x * factor) and (u32)(x / factor) as the vendor's soft-float does (truncation) */
static u32 fmul(u32 x, int f) { return x * factor_q[f] / 4; }	/* x < 2^29 here */
static u32 fdiv(u32 x, int f) { return x * 4 / factor_q[f]; }

void hrx_init(struct hrx *h, const struct hrx_ops *ops, void *ctx)
{
	unsigned int i;
	char *p = (char *)h;

	for (i = 0; i < sizeof(*h); i++)
		p[i] = 0;
	h->ops = ops;
	h->ctx = ctx;
	h->phy_clk = -1;
	h->eq_profile = -1;
}

void hrx_pinmux(struct hrx *h, unsigned int pad, u8 func)
{
	WR8(S(SYS_PINMUX_T) + pad, func);	/* pinmux_configure() for T pads */
}

/* MErFdxVP@hdmi_rx_hpd:37: GPIO 117 (T21) input level */
u32 hrx_5v(struct hrx *h)
{
	return (RD(S(SYS_GPIO3_IN)) >> PAD_T21) & 1;
}

/* DIBvtIKE@video_in:434: ten samples of the +5V input, present on a strict majority */
u32 hrx_5v_vote(struct hrx *h)
{
	unsigned int i, high = 0;

	for (i = 0; i < 10; i++)
		high += hrx_5v(h);
	return high > 10 - high;
}

/* IOckLKAY@hdmi_rx_ctrl_hal:366 */
void hrx_interface_pulse(struct hrx *h)
{
	WR(C(DW_DMI_DISABLE_IF), 1);
	DELAY(1000);
	WR(C(DW_DMI_DISABLE_IF), 0x1ff);
	DELAY(1000);
}

/* zWvnJfvc@hdmi_rx_ctrl_hal:345 */
static void ctrl_sw_reset(struct hrx *h)
{
	WR(C(DW_DMI_SW_RST), 0xff);
	DELAY(10);
}

/* iXvzKDQx@hdmi_rx_ctrl_lld:1060 (logical address 0; gcuLUwkE's CEC IEN memcpy not done) */
static void cec_init(struct hrx *h)
{
	rmw(h, C(DW_CEC_CTRL), 0x10, 0);	/* UqbgASgN */
	WR8(C(DW_CEC_ADDR_L), 1);		/* EnlCkQpv(0) */
	WR8(C(DW_CEC_ADDR_H), 0);
	rmw(h, C(DW_CEC_WAKEUP), 0, 1);		/* UYmVzYIJ */
	rmw(h, C(DW_CEC_LOCK), 1, 0);		/* DFQWrGVE */
}

/* QGWpWKyd@hdmi_rx_ctrl_hal:1467: dummy read, plain write a << 2 */
static void ctrl_2c0(struct hrx *h, u32 a)
{
	(void)RD(C(DW_VENDOR_2C0));
	WR(C(DW_VENDOR_2C0), a << 2);
}

/* klgMeNMJ@hdmi_rx_ctrl_hal:1409 */
static void hdcp_enable(struct hrx *h, int en)
{
	u32 v = (RD(C(DW_HDCP_CTRL)) & ~0x01000000u) | ((u32)(en & 1) << 24);

	WR(C(DW_HDCP_CTRL), v);
	if (en == 1)
		WR(C(DW_HDCP_CTRL), v | 5);
}

/* ARLBJuco@hdmi_rx_phy_hal:55: PHY reset (vendor writes 0x2000 then 0 to the whole register) */
static void phy_sys_reset(struct hrx *h)
{
	sys_rmw(h, S(SYS_RESET), 0, 1u << 13);
	DELAY(10000);
	sys_rmw(h, S(SYS_RESET), 1u << 13, 0);
}

void hrx_ctrl_open(struct hrx *h)
{
	hrx_pinmux(h, PAD_T21, 0);		/* VieweXua: select "hotplugin" (T21 GPIO input) */
	hrx_interface_pulse(h);			/* ZvvkxBBW@hdmi_rx_api:816 */
	ctrl_sw_reset(h);
	cec_init(h);
}

void hrx_start(struct hrx *h, int ddr_prio)
{
	if (ddr_prio && !h->ddr_touched) {	/* hdmi_rx_start: DDR arbiter */
		h->ddr_saved[0] = RD(S(SYS_DDR_PRI0));
		WR(S(SYS_DDR_PRI0), h->ddr_saved[0] & 0xdffff3ffu);
		h->ddr_saved[1] = RD(S(SYS_DDR_PRI1));
		WR(S(SYS_DDR_PRI1), (h->ddr_saved[1] & 0xffff00ffu) | 0x2000);
		h->ddr_touched = 1;
	}
	ctrl_2c0(h, 1);				/* zbOPFcQD(1) */
	phy_sys_reset(h);			/* fMPXpulo */
}

/* CgoAZvgG / GgclZvZX@hdmi_rx_ctrl_hal:227/215 */
void hrx_hpd(struct hrx *h, int on)
{
	u32 v = RD(C(DW_SETUP_CTRL));

	if (on)
		WR(C(DW_SETUP_CTRL), v | 0x0f000001);
	else
		WR(C(DW_SETUP_CTRL), v & ~0x0f000001u);
}

/* JLSbxzLH@hdmi_rx_phy_hal:210 */
static u32 phy_clk_present(struct hrx *h)
{
	return (RD(P(PHY_STS)) >> 1) & 1;
}

/* The PHY reports a clock for VIN: the TMDS clock, or the reference clock after hrx_phy_park() */
int hrx_vin_clock(struct hrx *h)
{
	return (int)phy_clk_present(h);
}

/* Unplug, PHY unlock and mode change in WJfWOEXC / hamCQvlj / TQMdBDFE@hdmi_rx_ctrl_lld: the
 * PLL goes onto its reference clock (rMnqIrfn: dummy read, plain store; yYBkBGyf), then
 * JLSbxzLH is polled up to 2001 times 1 us apart. VIN is touched only if a clock is reported. */
int hrx_phy_park(struct hrx *h)
{
	unsigned int n = 2001;
	u32 clk;

	(void)RD(P(PHY_PLL30));
	WR(P(PHY_PLL30), PHY_PLL30_REFCLK);
	WR(P(PHY_CTRL2C), PHY_2C_REFCLK);
	do {
		clk = phy_clk_present(h);
		DELAY(1);
	} while (--n && !clk);
	if (!clk)
		LOG("hdmirx: no PHY clock on the reference PLL after %u polls, VIN left alone", 2001, 0);
	return (int)clk;
}

/* mwSNsyNv@hdmi_rx_phy_lld:55: wait for the TMDS clock, give up when the cable goes */
static int phy_wait_clock(struct hrx *h)
{
	unsigned int i = 0;

	for (;;) {
		u32 clk;

		i++;
		clk = phy_clk_present(h);
		DELAY(1000);
		if (i == 60001 || !hrx_5v(h) || STOP())
			break;
		if (clk)
			return 1;
	}
	LOG("hdmirx: TMDS clock wait timeout (5V=%u, tries=%u)", hrx_5v(h), i);
	return 0;
}

/* WHWLAzct@hdmi_rx_phy_hal:794: classify the TMDS clock from 10 stable counter samples */
static int phy_classify(struct hrx *h)
{
	unsigned int outer, k, c;
	int f;

	for (outer = 0; outer < 10000; outer++) {
		u32 min = 0xffffffffu, max = 0;

		for (k = 0; k < 10; k++) {
			u32 v;

			if (!hrx_5v(h) || STOP())
				return 0;
			if (outer < 10)
				(void)hrx_5v(h);	/* the vendor printf() reads it again */
			v = RD(P(PHY_CLKDET)) & 0xffff;
			if (v < min)
				min = v;
			if (v > max)
				max = v;
			DELAY(50);
		}
		h->clk_counter = min;
		if (max - min < 6 && min > 34) {
			for (f = 0; f < 4; f++) {
				u32 t = fmul(min, f);

				for (c = 0; c < 16; c++)
					if (t < clk_det[c] + 5 && clk_det[c] - 5 < t) {
						h->phy_clk = (int)c;
						h->phy_factor = f;
						return 1;
					}
			}
		}
	}
	LOG("hdmirx: TMDS clock not classified (counter %u)", h->clk_counter, 0);
	return 0;
}

/* XRUkEvYJ-family lane helpers: per-lane fields of PHY 0x18/0x1c, lane order 0,1,2 */
static const u8 eq1c_bit[3] = { 20, 12, 4 };
static const u8 eq18_sh[3] = { 16, 20, 8 };

/* ROeqQSLi@hdmi_rx_phy_hal:347 (n for all lanes) and TtnNHrua@:512 (one value per lane) */
static void phy_eq_set(struct hrx *h, const u32 val[3])
{
	unsigned int l;

	for (l = 0; l < 3; l++) {
		rmw(h, P(PHY_EQ1C), 1u << eq1c_bit[l], ((val[l] >> 4) & 1) << eq1c_bit[l]);
		rmw(h, P(PHY_EQ18), 0xfu << eq18_sh[l], (val[l] & 0xf) << eq18_sh[l]);
	}
}

static void phy_lane(struct hrx *h, unsigned int lane)
{
	rmw(h, P(PHY_LANE_SEL), 3, lane);
}

/* bsDxdeso@hdmi_rx_phy_hal:416: histogram of one lane, reordered as the vendor does */
static void phy_hist(struct hrx *h, unsigned int lane, int out[16])
{
	static const u8 order[16] = { 0, 7, 13, 14, 15, 1, 2, 3, 4, 5, 6, 8, 9, 10, 11, 12 };
	u32 raw[16];
	unsigned int i;

	phy_lane(h, lane);
	for (i = 0; i < 16; i++)
		raw[i] = RD(P(PHY_HIST) + 4 * i);
	for (i = 0; i < 16; i++)
		out[i] = (int)raw[order[i]];
}

/* MUVOTKdP@hdmi_rx_phy_hal:461: longest run (>= 4) of empty bins, circular, per lane */
static void phy_score(int in[3][16], int cmax[3][32], unsigned int n)
{
	unsigned int ch, pass, i, k;

	for (ch = 0; ch < 3; ch++) {
		int buf[7] = { 0 }, cnt = 0, best = 0;

		for (pass = 0; pass < 2; pass++)
			for (i = 0; i < 16; i++) {
				if (in[ch][i] < 1) {
					cnt++;
				} else if (cnt < 4) {
					cnt = 0;
				} else {
					buf[0] = cnt;
					for (k = 6; k > 0; k--)
						buf[k] = buf[k - 1];
					buf[0] = 0;
					cnt = 0;
				}
			}
		for (k = 0; k < 7; k++)
			if (buf[k] > best)
				best = buf[k];
		cmax[ch][n] = best;
	}
}

/* YlWaRayF@hdmi_rx_phy_hal:461: first index of the maximum */
static u32 argmax(const int *d, unsigned int len)
{
	unsigned int i;
	int best = 0;
	u32 idx = 0;

	for (i = 0; i < len; i++)
		if (d[i] > best) {
			best = d[i];
			idx = i;
		}
	return idx;
}

/* zpsCBvDB@hdmi_rx_phy_hal:582: equaliser sweep over `rounds` settings */
static int phy_eq_sweep(struct hrx *h, u32 edge, u32 zero_thrd, u32 rounds, u32 peac)
{
	static int cmax[3][32];
	int hist[3][16];
	u32 n, l, sel[3], zero[3] = { 0, 0, 0 }, total;

	for (l = 0; l < 3; l++)
		for (n = 0; n < 32; n++)
			cmax[l][n] = 0;
	rmw(h, P(PHY_CTRL34), 0xfff0, 0);			/* iTUZlVuo */
	for (l = 0; l < 3; l++) {				/* pyOIqhxm */
		phy_lane(h, l);
		rmw(h, P(PHY_LANE_130), 0xffff, 1);
	}
	for (l = 0; l < 3; l++) {				/* OEUWLQbs */
		phy_lane(h, l);
		WR(P(PHY_LANE_EDGE), edge);
	}
	for (n = 0; n < rounds; n++) {
		u32 f0, nv[3] = { n, n, n };

		if (STOP() || !phy_wait_clock(h))
			return 0;
		phy_eq_set(h, nv);				/* ROeqQSLi(n) */
		f0 = RD(P(PHY_F0)) & ~0xe00u;			/* BvTYVEPF: trigger pulse */
		WR(P(PHY_F0), f0);
		WR(P(PHY_F0), f0 | 0xe00);
		DELAY(50000);
		for (l = 0; l < 3; l++)
			phy_hist(h, l, hist[l]);
		phy_score(hist, cmax, n);
	}
	for (l = 0; l < 3; l++)
		sel[l] = argmax(cmax[l], rounds);
	phy_eq_set(h, sel);					/* TtnNHrua(x, y, z) */
	for (l = 0; l < 3; l++) {
		for (n = 0; n < rounds; n++)
			if (cmax[l][n] == 0)
				zero[l]++;
		if (zero[l] > zero_thrd) {
			LOG("hdmirx: EQ lane %u: %u empty settings", l, zero[l]);
			return 0;
		}
	}
	total = zero[0] + zero[1] + zero[2];
	if (zero_thrd == 7 && peac == 1 && total > 5)
		return 0;
	return 1;
}

/* XEpCPQRy@:2cd8, aIRQKipg@:2d50, vudmYiuX@:2e34: analog profile knobs */
static void phy_cal_ofst(struct hrx *h, u32 en, u32 val)
{
	rmw(h, P(PHY_CTRL10), 0xf00, (val << 8) | (val << 9) | (val << 10) | (en << 11));
}

static void phy_eq_bias(struct hrx *h, u32 val)
{
	rmw(h, P(PHY_CTRL14), 0x03030000, (val << 16) | (val << 24));
	rmw(h, P(PHY_EQ18), 3, val);
}

static void phy_nc_peac(struct hrx *h, u32 val)
{
	rmw(h, P(PHY_CTRL08), 0x00ff0f00, (val << 8) | (val << 16) | (val << 20));
}

/* ByVDqOmr@hdmi_rx_phy_hal:218 */
static u32 phy_ch_lock(struct hrx *h)
{
	u32 v = RD(P(PHY_LOCK_B4));

	if (((v >> 9) & 1) && ((v >> 25) & 1))
		return (RD(P(PHY_LOCK_B8)) >> 9) & 1;
	return 0;
}

/* iSZRPwBT@hdmi_rx_phy_lld:75 */
static int phy_wait_lock(struct hrx *h)
{
	u32 lock = phy_ch_lock(h);
	int n = 1001;

	do {
		if (lock)
			return 1;
		n--;
		lock = phy_ch_lock(h);
		DELAY(1000);
	} while (n && !STOP());
	LOG("hdmirx: channel lock timeout", 0, 0);
	return 0;
}

/* LIDXZPXh@hdmi_rx_phy_lld:299: PHY reset and base analog setup */
void hrx_phy_base(struct hrx *h)
{
	rmw(h, P(PHY_F0), 0x100, 0);			/* qrcrwYOz: ana_rstn, hd_rstn */
	rmw(h, P(PHY_F4), 1, 0);
	DELAY(10000);
	rmw(h, P(PHY_F0), 0, 0x100);
	rmw(h, P(PHY_F4), 0, 1);
	rmw(h, P(PHY_EC), 0x00770000, 0);		/* fGjNFyrN */
	rmw(h, P(PHY_CTRL10), 0, 0x1c0000);		/* sUqkAbed */
	rmw(h, P(PHY_CTRL04), 0, 0x80000000);		/* UzloSzvp */
	WR(P(PHY_CTRL20), 0x28282828);
	rmw(h, P(PHY_PLL30), 9, 0);			/* HkkZDZBM(0) */
	rmw(h, P(PHY_F0), 0, 1);			/* FfAYMzFx: dphd_en */
}

/* IxTWGVZv@hdmi_rx_phy_lld:147: clock class, reference counter, EQ profiles, lane pulses */
static int phy_calibrate(struct hrx *h, int finish_fifo)
{
	unsigned int retry = 0, state_wait = 0;

restart:
	for (;;) {
		const struct hrx_phy_clk *pc;
		u32 ref, prof, peac, thrd, rounds, cpi, cpp, l;
		int ok = 0;

		if (STOP())
			return HRX_CANCEL;
		rmw(h, P(PHY_CTRL08), 0, 1u << 26);		/* xODMHCML */
		if (!phy_wait_clock(h) || !phy_classify(h))
			return HRX_NOSIGNAL;
		pc = &hrx_phy_clks[h->phy_clk];
		ref = fdiv(clk_det[h->phy_clk], h->phy_factor);
		LOG("hdmirx: TMDS class %u, factor %u", (u32)h->phy_clk, (u32)h->phy_factor);
		/* qAYEctAU: reference counter, byte-swapped */
		rmw(h, P(PHY_REFCNT), 0xffff, ((ref & 0xff) << 8) | ((ref >> 8) & 0xff));
		DELAY(5000);
		while ((RD(P(PHY_CLKDET)) >> 28) != 8) {	/* LtICpahI: phy_init_state */
			state_wait++;
			(void)RD(P(PHY_CLKDET));		/* kgwmAAjZ */
			if (state_wait > 100)
				break;
			DELAY(1000);
		}
		h->eq_profile = -1;
		for (prof = 0; prof < 4; prof++) {
			if (prof == 0) {
				phy_nc_peac(h, 1);
				peac = 1; thrd = 7; rounds = 10;
				cpi = pc->cpi_min; cpp = pc->cpp_min;
			} else if (prof == 1) {
				phy_cal_ofst(h, 1, 0);
				phy_eq_bias(h, 2);
				phy_nc_peac(h, 7);
				peac = 7; thrd = 7; rounds = 10;
				cpi = pc->cpi_min; cpp = pc->cpp_min;
			} else if (prof == 2) {
				phy_cal_ofst(h, 0, 0);
				phy_eq_bias(h, 0);
				phy_nc_peac(h, 15);
				peac = 15; thrd = 31; rounds = 32;
				cpi = pc->cpi_max; cpp = pc->cpp_max;
			} else {
				phy_cal_ofst(h, 0, 0);
				phy_eq_bias(h, 0);
				phy_nc_peac(h, 10);
				peac = 10; thrd = 31; rounds = 32;
				cpi = 2; cpp = 2;
			}
			WR(P(PHY_CTRL2C), 0x01000500);			/* yYBkBGyf */
			WR(P(PHY_PLL30), (cpi << 8) | (cpp << 12) | (pc->pll_manual & 0xffff00ffu));
			ok = phy_eq_sweep(h, fmul(pc->sample_edge, h->phy_factor), thrd, rounds, peac);
			if (ok == 1) {
				h->eq_profile = (int)prof;
				break;
			}
			if (STOP())
				return HRX_CANCEL;
			if (!phy_clk_present(h))
				goto restart;
		}
		for (l = 0; l < 3; l++) {				/* IpkRiJHW: lane pulses */
			u32 v;

			phy_lane(h, l);
			v = RD(P(PHY_LANE_104));
			WR(P(PHY_LANE_104), v | 0x80000000u);
			DELAY(60000);
			WR(P(PHY_LANE_104), v & 0x7fffffffu);
		}
		DELAY(10000);
		ok = phy_wait_lock(h);
		retry++;
		if (ok || retry > 2) {
			if (!finish_fifo)
				return ok ? HRX_OK : HRX_TIMEOUT;
			WR(P(PHY_A0), 3);				/* FtbXdGMs */
			WR(P(PHY_B0), 0x80098);
			WR(P(PHY_A0), 0x83);
			rmw(h, P(PHY_AC), 0, 0x11000000);
			WR(P(PHY_B0), 0x380030);
			return HRX_OK;
		}
	}
}

int hrx_phy_calibrate(struct hrx *h)
{
	return phy_calibrate(h, 0);
}

/* NdAtsint@hdmi_rx_ctrl_lld:111 with an all-zero key (vendor default without a key) */
static void hdcp_load_zero_keys(struct hrx *h)
{
	unsigned int k, w;

	for (k = 0; k < 40; k++) {
		for (w = 0; !(RD(C(DW_HDCP_STS)) & 1); w++) {
			if (w >= 20 || STOP()) {
				LOG("hdmirx: HDCP key RAM not ready (key %u)", k, 0);
				return;
			}
			DELAY(1000);
		}
		WR(C(DW_HDCP_KEY1), 0);
		WR(C(DW_HDCP_KEY0), 0);
	}
}

/* ouLgRRqT@hdmi_rx_ctrl_lld:157: controller init after the PHY */
static void ctrl_init(struct hrx *h)
{
	hrx_interface_pulse(h);
	ctrl_sw_reset(h);
	ctrl_2c0(h, 1);
	hdcp_enable(h, 0);					/* EHibWVmi: config_hdcp */
	rmw(h, C(DW_HDCP_SETTINGS), 0x1000, 0x2300);		/* KSMJMPPW(0) */
	rmw(h, C(DW_HDCP_CTRL), 2, 0);
	WR(C(DW_HDCP_BKSV1), 0);				/* vNqLQDDI */
	WR(C(DW_HDCP_BKSV0), 0);
	hdcp_load_zero_keys(h);
	ctrl_2c0(h, 0);
	rmw(h, C(DW_ERR_PROTECT), 0x00070000, 0x40000);		/* rrWmxAuW */
	rmw(h, C(DW_PDEC_ERR_FILTER), 0, 0x27);			/* QpkhQODp */
	rmw(h, C(DW_AUD_MUTE_CTRL), 0x60, (2u << 5) | 0x80180000);	/* WPqkNbAA(FIFO_OVERFLOW) */
	rmw(h, C(DW_AUD_SAO_CTRL), 0x7fe, 0);			/* uoqKnDUZ(1) */
	rmw(h, C(DW_AUD_SAO_CTRL), 1, 0);			/* jlSHQvfm(I2S_16BIT) */
	rmw(h, C(DW_AUD_FIFO_CTRL), 0, 1);			/* reset_aud_fifo */
	DELAY(20);
	rmw(h, C(DW_AUD_FIFO_CTRL), 1, 0);
	rmw(h, C(DW_AUD_FIFO_TH), 0x07ffffff, 0x30 | (0x30 << 9) | (0x50 << 18));	/* ptEKmofm */
	/* gnfVQlHT: PDEC_CTRL, each step as the vendor composes it */
	{
		u32 v = RD(C(DW_PDEC_CTRL));

		v = (v | 0x80000031u) & ~0x40u;
		v = ((v | 0x1100) & 0xffff9fbfu) | 0x8000 | 0x1fff0000;
		WR(C(DW_PDEC_CTRL), v);
	}
	rmw(h, C(DW_PDEC_ASP_CTRL), 0x3c, 0x44);		/* gYfekKTm */
	rmw(h, C(DW_CEAVID_CONFIG), 0x3c0, 10u << 6);		/* MmiiOfYD(10) */
	cec_init(h);
	WR(C(DW_HDMI_ICLR), 0xffffffff);			/* IVCtBXQb */
	WR(C(DW_PDEC_ICLR), 0xffffffff);
	WR(C(DW_MD_ICLR), 0xffffffff);
	WR(C(DW_AUD_FIFO_ICLR), 0xffffffff);
	WR(C(DW_AUD_CEC_ICLR), 0xffffffff);
}

/* wKNgHRIL@hdmi_rx_ctrl_lld:960 (+ FVrOgmCs, iSZRPwBT of the connect path) */
int hrx_acquire(struct hrx *h, unsigned int max_tries)
{
	unsigned int t, n;

	ctrl_2c0(h, 1);		/* kPqNWgxQ: zbOPFcQD(1) after the DDC slave re-init on connect */
	for (t = 0; t < max_tries; t++) {
		int r;

		if (STOP())
			return HRX_CANCEL;
		if (!hrx_5v(h))
			return HRX_NOSIGNAL;
		WR(C(DW_DMI_DISABLE_IF), 1);			/* PJdAkXYD(0) */
		phy_sys_reset(h);
		hrx_phy_base(h);
		hrx_interface_pulse(h);
		ctrl_sw_reset(h);
		cec_init(h);
		ctrl_2c0(h, 1);
		hdcp_enable(h, 0);
		if (t == 0) {
			/* HPD pulse, VF320 "detect" pinmux = T21 function 3 (SbkkfJYU / EYMIQkht) */
			hrx_hpd(h, 0);
			hrx_pinmux(h, PAD_T21, 3);
			DELAY(100000);
			hrx_hpd(h, 1);
			hrx_pinmux(h, PAD_T21, 0);
		}
		r = phy_calibrate(h, 1);
		ctrl_init(h);
		if (r != HRX_OK)
			return r;
		for (n = 0; !(RD(C(DW_PLL_LCK_STS)) & 1); ) {	/* PWaqlPKR */
			if (++n > 30) {
				LOG("hdmirx: controller PLL lock timeout", 0, 0);
				break;
			}
			DELAY(1000);
		}
		n = 0;						/* ZGHApxLB */
		while (!(RD(C(DW_VENDOR_418)) & 1)) {
			if (++n == 1001 || STOP()) {
				LOG("hdmirx: 0x418 (CEA en) timeout", 0, 0);
				break;
			}
			DELAY(1000);
		}
		/* QXmVSAbp: measured counter vs programmed reference */
		{
			u32 m = RD(P(PHY_CLKDET)) & 0xffff, rc = RD(P(PHY_REFCNT)) & 0xffff, d;

			rc = (rc >> 8) | ((rc & 0xff) << 8);
			d = m > rc ? m - rc : rc - m;
			if (d < 6 && rc >= 35) {
				if ((RD(P(PHY_CLKDET)) >> 28) != 8)	/* FVrOgmCs */
					LOG("hdmirx: PHY init state not 8", 0, 0);
				return phy_wait_lock(h) ? HRX_OK : HRX_TIMEOUT;
			}
			LOG("hdmirx: clock moved (counter %u, ref %u), retry", m, rc);
		}
	}
	return HRX_TIMEOUT;
}

int hrx_signal_ok(struct hrx *h)
{
	return hrx_5v(h) && phy_clk_present(h) && (RD(C(DW_PLL_LCK_STS)) & 1) && phy_ch_lock(h);
}

/* YvPMwakC@hdmi_rx_ctrl_hal:422: CEA video realign/reset */
static void ceavid_reset(struct hrx *h)
{
	rmw(h, C(DW_CEAVID_CONFIG), 0, 0x80000400);
	DELAY(200000);
	rmw(h, C(DW_CEAVID_CONFIG), 0x80000000, 0);
}

/* SlRESDPi / tVGNFNuU@hdmi_rx_ctrl_lld:268/320 with the 100 ms selector dwells */
static void md_measure(struct hrx *h, int irq)
{
	u32 ien = irq ? RD(C(DW_MD_IEN)) : 0;				/* rwAfyLWr */

	if (irq) WR(C(0xfc0), 0xffffffff);				/* QwyLlSHv: MD_IEN_CLR */
	h->t.htot = RD16(C(DW_MD_HT1) + 2);			/* kgHomwBA */
	rmw(h, C(DW_MD_HCTRL1), 0, 0x20);			/* pVAxGbwR: hact_pix_src = 1 */
	DELAY(100000);
	(void)RD16(C(DW_MD_HACT_PX));				/* the vendor printf() */
	h->t.hsync = RD16(C(DW_MD_HACT_PX));
	h->t.hofs = RD16(C(DW_MD_HT1));				/* guTyoDOq */
	rmw(h, C(DW_MD_HCTRL1), 0x20, 0);
	DELAY(100000);
	h->t.hact = RD16(C(DW_MD_HACT_PX));
	if (irq) WR(C(DW_MD_ICLR), 0xffffffff);				/* NvfotpUI */
	if (ien)
		WR(C(0xfc4), ien);				/* SkaCqRFW: MD_IEN_SET */
	if (irq) ien = RD(C(DW_MD_IEN));
	if (irq) WR(C(0xfc0), 0xffffffff);
	h->t.vtot = RD16(C(DW_MD_VTL));
	rmw(h, C(DW_MD_VCTRL), 2, 0x10);			/* EMUNUSqQ: v_offs_lin_mode */
	DELAY(100000);
	h->t.vsync = RD16(C(DW_MD_VOL)) + 1;
	rmw(h, C(DW_MD_VCTRL), 0x12, 0);			/* rmwxQPPo */
	DELAY(100000);
	h->t.vofs = RD16(C(DW_MD_VOL)) + 1;
	h->t.vact = RD16(C(DW_MD_VAL));
	if (irq) WR(C(DW_MD_ICLR), 0xffffffff);
	if (ien)
		WR(C(0xfc4), ien);
}

void hrx_mode_selectors(struct hrx *h)
{
	md_measure(h, 0);
}

int hrx_measure(struct hrx *h)
{
	unsigned int i;
	u32 tmds, ftot;

	ceavid_reset(h);
	for (i = 0; i < 300; i++) {		/* AVI InfoFrame (mVfmcleH waits for it too) */
		if ((RD(C(DW_PDEC_ISTS)) >> 18) & 1 || (RD(C(DW_PDEC_STS)) >> 18) & 1)
			break;
		if (!hrx_5v(h) || STOP())
			return HRX_NOSIGNAL;
		DELAY(1000);
	}
	h->pdec_sts = RD(C(DW_PDEC_STS));
	h->avi_hb = RD(C(DW_PDEC_AVI_HB));
	h->avi_pb = RD(C(DW_PDEC_AVI_PB));
	h->vic = (int)((h->avi_pb >> 24) & 0xff);
	h->cfmt = (int)((h->avi_pb >> 5) & 3);
	h->dvi = (int)((h->pdec_sts >> 28) & 1) || !((h->pdec_sts >> 18) & 1);
	if (h->dvi)
		h->cfmt = 0;
	md_measure(h, 1);
	h->md_sts = RD(C(DW_MD_STS));
	h->t.ilace = (h->md_sts >> 3) & 1;
	h->hdmi_sts = RD(C(DW_HDMI_STS));			/* YfpCBEzE reads it twice */
	h->hdmi_sts = RD(C(DW_HDMI_STS));
	h->t.hpol = (h->hdmi_sts >> 8) & 1;
	h->t.vpol = (h->hdmi_sts >> 9) & 1;
	tmds = h->phy_clk >= 0 ? hrx_phy_clks[h->phy_clk].clk_hz : 0;
	h->t.tmds_khz = tmds / 1000;
	ftot = h->t.htot * h->t.vtot;
	h->t.fps_milli = ftot ? (tmds / ftot) * 1000 + ((tmds % ftot) * 1000) / ftot : 0;
	return (h->t.hact && h->t.vact) ? HRX_OK : HRX_TIMEOUT;
}

/* "EN INT" step of iuzUSGfx@hdmi_rx_api:345 after a connect: PHY event sources, status
 * clears and mode-detect thresholds (xNIZElGd, uTlXltkM). No interrupt is unmasked here. */
void hrx_arm(struct hrx *h)
{
	rmw(h, P(PHY_EC), 0, 0x7700);			/* eANPIgvy */
	WR(C(DW_PDEC_ICLR), 0xffffffff);
	WR(C(DW_MD_ICLR), 0xffffffff);
	WR(C(DW_HDMI_ICLR), 0xffffffff);
	WR(C(DW_AUD_FIFO_ICLR), 0xffffffff);
	rmw(h, P(PHY_EC), 0, 0x770000);			/* fBkwDWAT */
	WR(C(DW_MD_HCTRL1), 0x200);
	WR(C(0x144), 0x2300);
	WR(C(0x16c), 0xcd2);
}

void hrx_stop(struct hrx *h)
{
	hrx_vin_quiesce(h, 1);
	hrx_hpd(h, 0);
	WR(C(DW_DMI_DISABLE_IF), 0);		/* PJdAkXYD(1) */
	if (h->ddr_touched) {
		WR(S(SYS_DDR_PRI0), h->ddr_saved[0]);
		WR(S(SYS_DDR_PRI1), h->ddr_saved[1]);
		h->ddr_touched = 0;
	}
}

/* ---------------- VIN (src/driver/vin/H1600/video_in_hal.c) ---------------- */

/* Gate DMA on measured CTA geometry and, for the experimental 1080 mode,
 * 148.5 MHz at 8 bpc. 1080p30 shares the 1080p60 geometry at half the clock. */
u32 hrx_capture_clock(const struct hrx *h, int allow1080)
{
	const struct hrx_timing *t = &h->t;

	if (t->vsync != 5 || t->ilace) return 0;
	if (t->hact == 1280 && t->vact == 720 && t->htot == 1650 && t->vtot == 750 &&
	    t->hsync == 40 && t->hofs == 260 && t->vofs == 25)
		return 74250;
	if (allow1080 && h->phy_clk == 3 && h->phy_factor == 0 &&
	    t->hact == 1920 && t->vact == 1080 && t->htot == 2200 && t->vtot == 1125 &&
	    t->hsync == 44 && t->hofs == 192 && t->vofs == 41)
		return 148500;
	return 0;
}

u32 hrx_vin_pitch(u32 width)
{
	return (width + 31) >> 5;	/* buf_pitch_unit: 32-pixel tiles per row */
}

u32 hrx_vin_plane_size(u32 width, u32 rows)
{
	return hrx_vin_pitch(width) * 512 * ((rows + 15) >> 4);
}

static void vin_update(struct hrx *h)	/* KJWPyQPP: hw_cfg_update */
{
	rmw(h, V(VIN_CNTR), 0, 0x80000000u);
}

static void vin_pos(struct hrx *h, u32 reg, u32 start, u32 end)	/* T_VIN_TIMING_POS */
{
	rmw(h, V(reg), 0x1fff, start & 0x1fff);
	rmw(h, V(reg), 0x1fff0000, (end & 0x1fff) << 16);
}

/* VIN configuration in the vendor order (trace of hdmi_rx_set_state for HDMI -> DE).
 * HRX_NOSIGNAL: the PHY reported no clock after the 10 ms sub-reset, VIN not touched again. */
static int vin_setup(struct hrx *h, const struct hrx_vin_cfg *cfg, int reset)
{
	const struct hrx_timing *t = &h->t;
	u32 trx;

	if (reset) {
		/* nMHgwfck (vin_drv_open): one look at vin_busy (kyyZknTP), no wait; while busy the
		 * sub-reset is skipped ("vin_sub_reset busy return") and VIN is configured anyway.
		 * The module stops a busy VIN before it gets here (vin_leftover in hdmirx_main.c). */
		if (RD(V(VIN_INT_STS)) >> 31) {
			LOG("hdmirx: VIN busy, sub-reset skipped", 0, 0);
		} else {
			sys_rmw(h, S(SYS_RESET), 0, 1u << 2);		/* tAYpxTUW: VIN reset */
			DELAY(10000);
			sys_rmw(h, S(SYS_RESET), 1u << 2, 0);
			/* not in the vendor: the source may have gone during the 10 ms */
			if (!phy_clk_present(h)) {
				LOG("hdmirx: no PHY clock after the VIN sub-reset, VIN left alone", 0, 0);
				return HRX_NOSIGNAL;
			}
		}
	}
	rmw(h, V(VIN_CNTR), 1, 0);				/* MEJsunxV: vin_en = 0 */
	if (reset) WR(V(VIN_INT_STS), 0x8000000f);		/* QKmkYRXT */
	rmw(h, V(VIN_CFG0), 3, 0);				/* color_format = 422 */
	rmw(h, V(VIN_CFG0), 3, 1);				/* = 444 */
	rmw(h, V(VIN_CFG1), 0, 0x80000000u);			/* mem_format = MB (tiles) */
	rmw(h, V(VIN_CFG0), 0xc, 1u << 2);			/* bit_width = high 8 bit */
	rmw(h, V(VIN_CNTR), 0, 1u << 9);			/* capture_mode = continuous */
	rmw(h, V(VIN_CNTR), 0, 1u << 9);
	rmw(h, V(VIN_CFG0), 0x40, 0);				/* cb_cr_sel = Y_CB */
	rmw(h, V(VIN_CFG0), 0x30, 2u << 4);			/* line_format = three */
	trx = cfg->out420 ? (cfg->cfmt == 1 ? 3 : 2) : 1;	/* 444->420 / 422->420 / 444->422 */
	rmw(h, V(VIN_CFG0), 0xf00, trx << 8);			/* color_trx */
	rmw(h, V(VIN_CFG0), 0, 1u << 17);			/* sync polarities, fixed below */
	rmw(h, V(VIN_CFG0), 0, 1u << 18);
	rmw(h, V(VIN_CFG0), 0, 1u << 19);
	rmw(h, V(VIN_CFG0), 1u << 20, 0);			/* active_sel = VIN window */
	rmw(h, V(VIN_CFG0), 1u << 21, 0);			/* active_mode = sync */
	if (cfg->cfmt == 0) {
		/* RGB input: full-range BT.709 to YCbCr, chroma offset 128 (WbXkvYwY..ZxezWCAA) */
		rmw(h, V(VIN_RGB_SET), 0, 0x80000000u);
		vin_update(h);
		rmw(h, V(VIN_RGB_SET), 0x07ff0000, 0x80u << 16);
		rmw(h, V(VIN_RGB_C00), 0xffff, 0x80);
		rmw(h, V(VIN_RGB_SET), 0, 0x40000000u);
		rmw(h, V(VIN_RGB_C00), 0xffff0000u, 0x006du << 16);
		rmw(h, V(VIN_RGB_C01), 0xffff, 0x016e);
		rmw(h, V(VIN_RGB_C01), 0xffff0000u, 0x0025u << 16);
		rmw(h, V(VIN_RGB_C10), 0xffff, 0x1fc5);
		rmw(h, V(VIN_RGB_C10), 0xffff0000u, 0x1f3bu << 16);
		rmw(h, V(VIN_RGB_C12), 0xffff, 0x0100);
		rmw(h, V(VIN_RGB_C12), 0xffff0000u, 0x0100u << 16);
		rmw(h, V(VIN_RGB_C21), 0xffff, 0x1f17);
		rmw(h, V(VIN_RGB_C21), 0xffff0000u, 0x1fe9u << 16);
		vin_update(h);
		rmw(h, V(VIN_CFG0), 3, 2);				/* color_format = RGB888 */
	} else {
		rmw(h, V(VIN_RGB_SET), 0x80000000u, 0);
		rmw(h, V(VIN_CFG0), 3, cfg->cfmt == 1 ? 0 : 1);
	}
	vin_update(h);
	rmw(h, V(VIN_CFG1), 0xfff, hrx_vin_pitch(cfg->width));	/* COIiscnh */
	rmw(h, V(VIN_CFG1), 0x0fff0000, (t->vtot & 0xfff) << 16);	/* CsdfuMsY: vcount_len */
	vin_pos(h, VIN_H_SYNC, 0, t->hsync);			/* JzyUSGAf */
	vin_pos(h, VIN_H_ACT, t->hofs, t->hofs + ((cfg->width + 7) & ~7u));
	vin_pos(h, VIN_OV_SYNC, 0, t->vsync);
	vin_pos(h, VIN_EV_SYNC, 0xfff, 0xfff);
	vin_pos(h, VIN_OV_ACT, t->vofs, t->vofs + cfg->height);
	vin_pos(h, VIN_EV_ACT, 0xfff, 0xfff);
	rmw(h, V(VIN_CFG1), 1u << 29, 0);			/* half_clk_sample */
	rmw(h, V(VIN_CFG1), 1u << 30, 0);			/* half_hor_mode */
	rmw(h, V(VIN_CFG0), 1u << 17, t->hpol << 17);		/* PUICZECz / yBmdtTyo */
	rmw(h, V(VIN_CFG0), 1u << 18, t->vpol << 18);
	vin_update(h);
	return HRX_OK;
}

int hrx_vin_setup(struct hrx *h, const struct hrx_vin_cfg *cfg)
{
	return vin_setup(h, cfg, 1);
}

void hrx_vin_configure_idle(struct hrx *h, const struct hrx_vin_cfg *cfg)
{
	(void)vin_setup(h, cfg, 0);
}

/* uOxyMQJS@video_in:251 (vin_program_next_buffer): for the HDMI instance +5V is voted
 * (DIBvtIKE) before each address write and before the latch; on loss nothing further is
 * written and the new addresses stay unlatched. */
int hrx_vin_set_buffer(struct hrx *h, u32 y_phys, u32 c_phys)
{
	/* ftyFTqJM / bXDUxmET / uWotwTCz / FPQrnbye, golden order 0x50, 0x58, 0x54, 0x5c */
	static const u8 reg[4] = { VIN_Y_O, VIN_Y_E, VIN_C_O, VIN_C_E };
	unsigned int i;

	for (i = 0; i < 4; i++) {
		if (!hrx_5v_vote(h))
			return HRX_NOSIGNAL;
		WR(V(reg[i]), (i < 2 ? y_phys : c_phys) & 0x1fffffff);
	}
	if (!hrx_5v_vote(h))
		return HRX_NOSIGNAL;
	vin_update(h);
	return HRX_OK;
}

void hrx_vin_enable(struct hrx *h, int on)
{
	if (on) {
		WR(V(VIN_INT_STS), 0x8000000f);
		rmw(h, V(VIN_INT_EN), 0xf, 0xe);	/* frame start, overflow, input error */
		rmw(h, V(VIN_CNTR), 0, 1);
	} else {
		rmw(h, V(VIN_INT_EN), 0xf, 0);		/* VWOieOeO */
		rmw(h, V(VIN_CNTR), 1, 0);
	}
	vin_update(h);
}

/* rsCMVRhk@video_in:419 (vin_disable): interrupt enables cleared with a plain store, both
 * active windows closed (end = start), vin_en = 0, hw_cfg_update. The vendor takes the starts
 * from its timing table; here they come from the window registers themselves (the same values
 * once vin_setup programmed them), so a VIN left by an earlier module instance closes too. */
void hrx_vin_disable(struct hrx *h)
{
	u32 start;

	WR(V(VIN_INT_EN), 0);				/* VWOieOeO */
	start = RD(V(VIN_OV_ACT)) & 0x1fff;
	vin_pos(h, VIN_OV_ACT, start, start);		/* nLwLxfVy */
	start = RD(V(VIN_EV_ACT)) & 0x1fff;
	vin_pos(h, VIN_EV_ACT, start, start);		/* cWmZOHkD */
	rmw(h, V(VIN_CNTR), 1, 0);			/* MEJsunxV */
	vin_update(h);					/* KJWPyQPP */
}

/* Stop VIN after a capture. link = 0 when a loss of signal or a mode change ended it. While
 * the link is still up VIN is disabled as in hdmi_rx_stop (video_clk_pre_chg -> vin_disable);
 * otherwise the order of the vendor's unplug / unlock / mode-change interrupts is used:
 * PLL parked on its reference clock, VIN disabled only if the PHY then reports a clock.
 * Returns 1 when VIN was disabled, 0 when it was left untouched (no pixel clock). */
int hrx_vin_quiesce(struct hrx *h, int link)
{
	if (!(link && hrx_signal_ok(h)) && !hrx_phy_park(h))
		return 0;
	hrx_vin_disable(h);
	return 1;
}

u32 hrx_vin_status(struct hrx *h)
{
	u32 s = RD(V(VIN_INT_STS));

	if (s & 0xf)
		WR(V(VIN_INT_STS), s & 0xf);
	return s;
}
