// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * HiChip HC16xx Framebuffer Device driver
 *
 * Copyright © 2021 HiChip Semiconductor Co., Ltd.
 *              http://www.hichiptech.com
 */
#include <linux/of.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/mm.h>
#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/sched/signal.h>
#include <linux/init.h>
#include <linux/version.h>
#include <linux/dma-mapping.h>
#if LINUX_VERSION_CODE < KERNEL_VERSION(5,9,0)
#else
#include <linux/dma-map-ops.h>
#endif
#include <linux/platform_device.h>
#include <linux/fb.h>
#include <linux/overflow.h>
#include <hcuapi/fb.h>
#include <hcuapi/amprpc.h>
#include <hcuapi/dis.h>
#include <hcuapi/mmz.h>
#include <asm/fb.h>
#include "hc16xx_fb_filter.h"

/* --- vendor-infra stubs (absent from mainline) --------------------------------
 * These paths are unused on this port: the framebuffer is dma_alloc_coherent
 * (buffer_source != MMZ0, so mmz_* is never actually called), and the vsync
 * notifier via the AVP 2nd core is disabled (vblank_ntkey stays -1). Empty
 * definitions let the driver link built-in without the vendor mmz/amprpc code. */
void *mmz_memalign(int id, size_t alignment, size_t size) { return NULL; }
void mmz_free(int id, void *ptr) { }
int avp_work_notifier_oneshot_setup_proxy(unsigned int evtype, worker2_t worker, void *arg) { return -1; }
int avp_work_notifier_teardown(int key) { return 0; }

#define HC_GMA_CTL		0x300
#define HC_GMA_CTL_HW		(0x300 + 0x800)
#define HC_GMA_DMBA		0x304
#define HC_GMA_K		0x308
#define HC_GMA_MASK		0x350
#define HC_GMA_LINEBUF		0x3b8

#define SCALE_DIR_OFF		(0)
#define SCALE_DIR_UP		BIT(0)
#define SCALE_DIR_DOWN		BIT(1)

static bool console_flip_y;
module_param(console_flip_y, bool, 0644);
MODULE_PARM_DESC(console_flip_y,
		 "Vertically flip console drawing; raw framebuffer mappings are unchanged");

typedef struct {
	/* Dword0 */
	uint32_t is_last_block : 1;	/* bit[0] */
	uint32_t alpha_closed : 1;	/* bit[1] */

#define SCALE_OFF (0)
#define SCALE_ON  (1)
#define SCALE_DIR(dir) (!!(dir))
	uint32_t scale_on : 1;		/* bit[2] */

#define SCALE_EP_OFF (0)
#define SCALE_EP_ON  (1)
	uint32_t edge_preserve_on : 1;	/* bit[3] */

	uint32_t gma_mode : 4;		/* bit[7:4] see HCFB_FMT_* */
	uint32_t color_by_color : 1;	/* bit[8] */

#define CLUT_MODE_PIO (0)
#define CLUT_MODE_DMA (1)
	uint32_t clut_mode : 1;		/* bit[9] */

	uint32_t clut_update : 1;	/* bit[10] */
	uint32_t pre_multiply : 1;	/* bit[11] */

	uint32_t csc_mode : 1;		/* bit[12] */

	uint32_t rsved3 : 3;		/* bit[15:13] */
	uint32_t edge_preserve_reduce_thr : 7;	/* bit[22:16], value[0,127], default 32 */
	uint32_t rsved4 : 1;		/* bit[23] */
	uint32_t edge_preserve_avg_thr : 8;	/* bit[31:24], value[0,255], default 170 */

	/* Dword1 */
	uint32_t clut_base;		/* bit[31:5], CLUT memory base address. 32Byte aligned */

	/* Dword2 */
	uint32_t sx : 12;		/* bit[11:0], start x position on screen */
	uint32_t rsved5 : 4;		/* bit[15:12] */
	uint32_t ex : 13;		/* bit[28:16], end x position on screen */
	uint32_t rsved6 : 3;		/* bit[31:29] */

	/* Dword3 */
	uint32_t sy : 12;		/* bit[10:0], start y position on screen */
	uint32_t rsved7 : 4;		/* bit[15:11] */
	uint32_t ey : 12;		/* bit[26:16], end y position on screen */
	uint32_t rsved8 : 4;		/* bit[31:27] */

	/* Dword4 */
	uint32_t src_w: 12;		/* bit[11:0], source width in pixel */
	uint32_t rsved9 : 4;		/* bit[15:11] */
	uint32_t src_h: 12;		/* bit[10:0], source height in pixel */
	uint32_t rsved10 : 4;		/* bit[31:27] */

	/* Dword5 */
	uint32_t global_alpha : 8;	/* bit[7:0] */
	uint32_t clut_segment : 4;	/* bit[11:8], color palette segment selection */
	uint32_t rgb_order : 2;		/* bit[13:12], both for CLUT and true color mode */
	uint32_t rsved11 : 2;		/* bit[15:14] */
	uint32_t pitch : 14;		/* bit[29:16], the number of bytes between the conjoint pixel */
	uint32_t rsved12 : 2; // 31:30

	/* Dword6 */
	uint32_t next;			/* bit[31:5], address of next block header, 32Byte aligned */

	/* Dword7 */
	uint32_t bitmap_addr;		/* bit[31:0], aligned in 1 pixel */

	/* Dword8 */
#define SCALE_MODE_FILTER    (0)
#define SCALE_MODE_DUPLICATE (1)
	uint32_t scale_mode : 1;	/* default: SCALE_MODE_FILTER */
	uint32_t rsved13 : 2;

#define FILTER_SELECT_TAP_2 (0)
#define FILTER_SELECT_TAP_3 (1)
	uint32_t filter_select : 1;
	uint32_t rsved14 : 28;

	/* Dword9 */
	uint32_t inc_h_frag : 12;	/* bit[11:0], horizontal scale increment frament part */
	uint32_t inc_h_int : 4;		/* bit[15:12], horizontal scale increment integer part */
	uint32_t inc_v_frag : 12;	/* bit[27:16], vertical scale increment frament part */
	uint32_t inc_v_int : 4;		/* bit[31:28], vertical scale increment integer part */
} gma_header_t;

#define NDWORDS_OF_BLOCK		((8 + 32 + 32 + 8)*2)
#define SIZE_OF_BLOCK			(sizeof(u32) * NDWORDS_OF_BLOCK)
typedef union {
	gma_header_t header;
	uint32_t buf[NDWORDS_OF_BLOCK];
} gma_dmba_block_t;

typedef enum {
	HCFB_LAYER_TYPE_FULL,
	HCFB_LAYER_TYPE_SIMPLE,
	HCFB_LAYER_TYPE_BUTT
} hcfb_layer_type;

struct hcfb_device {
	int open_cnt;
	int hwinited;
	/* DT default-on requires the overlay to survive the last fd close.
	 * On VF320 the framebuffer is the only visible Linux display surface. */
	bool persistent_on;
	u32 pseudo_palette[16];

	void __iomem *iobase;
	struct device *dev;
	spinlock_t lock;

	unsigned char *fb_mem;
	size_t fb_len;
	size_t extra_fb_len;
	dma_addr_t fb_phys;

	uint32_t fb_static_phys;
	uint32_t fb_static_len;

	uint32_t off_pitch;

#define HCFB_BUFFER_SOURCE_SYSTEM 0
#define HCFB_BUFFER_SOURCE_MMZ0   1
#define HCFB_BUFFER_SOURCE_NONE   2
#define HCFB_BUFFER_SOURCE_STATIC_ALLOC 3
	int buffer_source;

	wait_queue_head_t wait;
	int vblank_ntkey;
	unsigned int vblank_count;

	hcfb_enhance_t enhance;

	int enhance_coef[13];
	short filter_coef[4*64];

	uint8_t clut_segment;

	uint8_t clut_mode;
	uint8_t filter_select;
	uint8_t scale_mode;
	uint8_t scale_dir;
	uint8_t scale_ep_on;
	uint16_t h_scale;
	uint16_t v_scale;
	uint16_t h_div;
	uint16_t v_div;
	uint16_t h_mul;
	uint16_t v_mul;
	uint16_t left;
	uint16_t top;
	uint16_t sx;
	uint16_t ex;
	uint16_t sy;
	uint16_t ey;
	uint16_t src_w;
	uint16_t src_h;
	uint16_t green_length;
	uint16_t transp_length;
	uint16_t pitch;

	uint8_t *static_header;
	uint8_t use_static_header;
	uint8_t static_header_size;
	uint8_t static_header_offset;
	uint8_t inlineblock[2*SIZE_OF_BLOCK + 32];
	gma_dmba_block_t *block[2];
	uint8_t sw_block_id;

	hcfb_color_fmt_e color_format;
	uint16_t bits_per_pixel;

	uint8_t *palette_alloc;
	uint8_t *palette_hw;
	uint8_t *palette_sw;
	hcfb_palette_type_e palette_type_hw;
	hcfb_palette_type_e palette_type_sw;
	uint8_t palette_rgb_order_sw;
	uint8_t palette_alpha_range_sw;
	uint16_t palette_ncolors_sw;

	uint8_t global_alpha_on;
	uint8_t global_alpha;
	uint8_t pre_multiply;
	hcfb_mmap_cache_e mmap_cache;
	bool gma_onoff;
};

static const hcfb_palette_t default_palette = {
	.palette_type = HCFB_PALETTE_RGB,
	.rgb_order = HCFB_RGB_ORDER_AYCbCr,
	.alpha_range = HCFB_ALPHA_RANGE_15,
	.alpha_polarity = HCFB_ALPHA_POLARITY_0,
	.ncolors = 256,
	.palette = NULL,
};

/* MIPS KSEG1 uncached alias; mainline arch_dma_set_uncached() is not
 * EXPORT_SYMBOL'd for modules, so use our own on every kernel version. */
static void *hc_dma_set_uncached(void *addr, size_t size)
{
	return (void *)(CPHYSADDR(addr) + 0xA0000000);
}

static bool fb0_valid = false, fb1_valid = false;
static int gma_dmba_update(struct hcfb_device *fbdev);
static void gma_set_mask(struct hcfb_device *fbdev)
{
	u32 val = readl(fbdev->iobase + HC_GMA_MASK);

	val |= BIT(0);
	writel(val, fbdev->iobase + HC_GMA_MASK);
}

static void gma_clear_mask(struct hcfb_device *fbdev)
{
	u32 val = readl(fbdev->iobase + HC_GMA_MASK);

	val &= ~BIT(0);
	writel(val, fbdev->iobase + HC_GMA_MASK);
}

static void gma_request_onoff(struct hcfb_device *fbdev, bool on)
{
	u32 val = readl(fbdev->iobase + HC_GMA_CTL);

	val &= ~BIT(0);
	val |= !!on;
	gma_set_mask(fbdev);
	writel(val, fbdev->iobase + HC_GMA_CTL);
	gma_clear_mask(fbdev);
}

static void gma_show_onoff(struct hcfb_device *fbdev, bool on)
{
	gma_request_onoff(fbdev, on);
	fbdev->gma_onoff = on;
}

static int gma_show_onoff_sync(struct hcfb_device *fbdev, bool on)
{
	unsigned long deadline = jiffies + msecs_to_jiffies(100);
	bool previous = readl(fbdev->iobase + HC_GMA_CTL) & BIT(0);
	int ret = -ETIMEDOUT;

	gma_request_onoff(fbdev, on);
	while ((readl(fbdev->iobase + HC_GMA_CTL_HW) & BIT(0)) != on) {
		if (signal_pending(current)) {
			ret = -EINTR;
			goto restore;
		}
		if (time_after_eq(jiffies, deadline))
			goto restore;
		msleep_interruptible(5);
	}
	fbdev->gma_onoff = on;
	return 0;

restore:
	/* A late vblank can still latch the last shadow request. */
	gma_request_onoff(fbdev, previous);
	return ret;
}

static void gma_set_line_buf_combination(struct hcfb_device *fbdev, int val)
{
	u32 tmp = readl(fbdev->iobase + HC_GMA_LINEBUF);
	u32 mask = GENMASK(4, 0);

	tmp &= ~mask;
	tmp |= (val & mask);

	gma_set_mask(fbdev);
	writel(tmp, fbdev->iobase + HC_GMA_LINEBUF);
	gma_clear_mask(fbdev);
}

static void gma_update_screen(struct hcfb_device *fbdev, uint32_t dmba_addr)
{
	gma_set_mask(fbdev);
	writel((unsigned long)CPHYSADDR(dmba_addr), fbdev->iobase + HC_GMA_DMBA);
	gma_clear_mask(fbdev);
}

static void set_csc_bypass(struct hcfb_device *fbdev, int bypass)
{
	u32 val = readl(fbdev->iobase + HC_GMA_CTL);

	val &= ~BIT(19);
	if (bypass)
		val |= BIT(19);

	writel(val, fbdev->iobase + HC_GMA_CTL);
}

static void set_enhance_sharpness(struct hcfb_device *fbdev, int enable)
{
	u32 val = readl(fbdev->iobase + HC_GMA_CTL);

	val &= ~BIT(18);
	if (enable)
		val |= BIT(18);

	writel(val, fbdev->iobase + HC_GMA_CTL);
}

static void set_global_alpha(struct hcfb_device *fbdev, uint8_t alpha)
{
	u32 val = readl(fbdev->iobase + HC_GMA_K);
	u32 mask = BIT(16) | GENMASK(7, 0);

	val &= ~mask;
	val |= alpha;

	if (alpha < 0xff) {
		val |= BIT(16);
		fbdev->global_alpha_on = true;
	} else {
		fbdev->global_alpha_on = false;
	}
	writel(val, fbdev->iobase + HC_GMA_K);
	fbdev->global_alpha = alpha;
}

static void set_scale_coef(struct hcfb_device *fbdev)
{
	short tmp0, tmp1, tmp2, tmp3;
	short coef[4 * 16 + 1];
	short coef_v[4 * 16 + 1];
	uint32_t i;
	short *pcoef = fbdev->filter_coef;
	int ret;

	ret = generate_scale_coef(coef, fbdev->h_div, fbdev->h_mul, 4, 16, false);
	if (ret)
		return;

	ret = generate_scale_coef(coef_v, fbdev->v_div, fbdev->v_mul, 3, 16, false);
	if (ret)
		return;

	for (i = 0; i < 4 * 64; i++)
		pcoef[i] = 0;

	/*
	 * fill the block header one depth(128bit,2Qword) after depth,
	 * total 16 depth
	 */
	for (i = 0; i < 16; i++) {
		// hor, tap = 4
		tmp3 = coef[16 * (3 - 3) + i];
		tmp2 = coef[16 * (3 - 2) + i];
		tmp1 = coef[16 * (3 - 1) + i];
		tmp0 = coef[16 * (3 - 0) + i];

		*pcoef = *pcoef | (tmp0 & 0x0FF);
		pcoef++;
		*pcoef = *pcoef | (tmp1 & 0x1FF);
		pcoef++;
		*pcoef = *pcoef | (tmp2 & 0x1FF);
		pcoef++;
		*pcoef = *pcoef | (tmp3 & 0x0FF);
		pcoef += 5;
	}

	/*
	 * fill the block header one depth(128bit,2Qword) after depth,
	 * total 16 depth
	 */
	for (i = 0; i < 16; i++) {
		// hor, tap = 3
		tmp2 = coef_v[16 * (2 - 2) + i];
		tmp1 = coef_v[16 * (2 - 1) + i];
		tmp0 = coef_v[16 * (2 - 0) + i];

		*pcoef = *pcoef | (tmp0 & 0x1FF);
		pcoef++;
		*pcoef = *pcoef | (tmp1 & 0x1FF);
		pcoef++;
		*pcoef = *pcoef | (tmp2 & 0x1FF);
		pcoef += 6;
	}
	return;
}

static void hcfb_update(struct hcfb_device *fbdev,
			  struct fb_var_screeninfo *var)
{
	uint32_t x, y, w, h, h_mul, h_div, v_mul, v_div;

	fbdev->bits_per_pixel = var->bits_per_pixel;
	fbdev->green_length = var->green.length;
	fbdev->transp_length = var->transp.length;

	fbdev->pitch = var->xres_virtual * (var->bits_per_pixel >> 3);

	fbdev->src_w = var->xres;
	if (var->yres_virtual - var->yoffset >= var->yres)
		fbdev->src_h = var->yres;
	else
		fbdev->src_h = var->yres_virtual - var->yoffset;
	
	x = fbdev->left;
	y = fbdev->top;
	w = fbdev->src_w;
	h = fbdev->src_h;
	h_mul = fbdev->h_mul;
	h_div = fbdev->h_div;
	v_mul = fbdev->v_mul;
	v_div = fbdev->v_div;
	fbdev->sx = x * h_mul / h_div;
	fbdev->sy = y * v_mul / v_div;
	fbdev->ex = (uint16_t)((x + w) * h_mul / h_div) - 1;
	fbdev->ey = (uint16_t)((y + h) * v_mul / v_div) - 1;
}

static void hcfb_set_left_top(struct fb_info *info,hcfb_lefttop_pos_t *pos)
{
	struct hcfb_device *fbdev = (struct hcfb_device *)info->par;
	if (fbdev && pos) {
		fbdev->left = pos->left;
		fbdev->top = pos->top;
	}
}

/* Equal pairs mean 1:1 whatever their value; any other pair is divided by both members. */
static bool hcfb_scale_valid(const hcfb_scale_t *scale)
{
	return (scale->h_mul == scale->h_div || (scale->h_mul && scale->h_div)) &&
	       (scale->v_mul == scale->v_div || (scale->v_mul && scale->v_div));
}

static void hcfb_set_scale(struct fb_info *info, hcfb_scale_t *scale)
{
	struct hcfb_device *fbdev = (struct hcfb_device *)info->par;
	uint32_t h_div, v_div, h_mul, v_mul;
	uint8_t h_scale_dir, v_scale_dir;
	uint32_t h_scale, v_scale;
	uint8_t scale_ep_on = SCALE_EP_OFF;

	h_div = scale->h_div;
	v_div = scale->v_div;
	h_mul = scale->h_mul;
	v_mul = scale->v_mul;

	if (h_mul == h_div) {
		h_mul = 1;
		h_div = 1;
		h_scale_dir = SCALE_DIR_OFF;
	} else if (h_mul > h_div) {
		h_scale_dir = SCALE_DIR_UP;
	} else {
		h_scale_dir = SCALE_DIR_DOWN;
	}

	if (v_mul == v_div) {
		v_mul = 1;
		v_div = 1;
		v_scale_dir = SCALE_DIR_OFF;
	} else if (v_mul > v_div) {
		v_scale_dir = SCALE_DIR_UP;
	} else {
		v_scale_dir = SCALE_DIR_DOWN;
	}

	h_scale_dir |= v_scale_dir;

	if (h_scale_dir == SCALE_DIR_OFF)
		fbdev->scale_dir = SCALE_DIR_OFF;
	else if (h_scale_dir == SCALE_DIR_DOWN) {
		fbdev->scale_dir = SCALE_DIR_DOWN;
	} else {
		scale_ep_on = SCALE_EP_ON;
		fbdev->scale_dir = SCALE_DIR_UP;
	}

	fbdev->scale_ep_on = scale_ep_on;
	fbdev->h_div = h_div;
	fbdev->h_mul = h_mul;
	fbdev->v_div = v_div;
	fbdev->v_mul = v_mul;

	h_scale = h_div * 4096 / h_mul;
	v_scale = v_div * 4096 / v_mul;
	fbdev->h_scale = h_scale;
	fbdev->v_scale = v_scale;

	if (fbdev->scale_dir != SCALE_DIR_OFF) {
		set_scale_coef(fbdev);
	}

	hcfb_update(fbdev, &info->var);
	gma_dmba_update(fbdev);
}

#define __clip(x, lower, upper) (((x) < (lower)) ? (lower) : ((x) > (upper)) ? (upper) : (x))
static void palette_yuv2rgb(uint8_t *bgra, uint8_t *yuva, bool is_video_matrix,
			     bool is_Bt709)
{
	int R, G, B;
	uint8_t Y, U, V, k;

	k = yuva[3];
	Y = yuva[2];
	U = yuva[1];
	V = yuva[0];

	if (!is_video_matrix) {
		Y = __clip(Y, 16, 235);
		U = __clip(U, 16, 240);
		V = __clip(V, 16, 240);
		if (!is_Bt709) {
			R = (298 * (Y - 16) + 0   * (U - 128) + 409 * (V - 128) + 128) / 256;
			G = (298 * (Y - 16) - 100 * (U - 128) - 208 * (V - 128) + 128) / 256;
			B = (298 * (Y - 16) + 517 * (U - 128) + 0   * (V - 128) + 128) / 256;
		} else {
			R = (298 * (Y - 16) + 0   * (U - 128) + 459 * (V - 128) + 128) / 256;
			G = (298 * (Y - 16) - 54  * (U - 128) - 136 * (V - 128) + 128) / 256;
			B = (298 * (Y - 16) + 541 * (U - 128) + 0   * (V - 128) + 128) / 256;
		}
	} else {
		if (!is_Bt709) {
			R = (256 * (Y) + 0   * (U - 128) + 351 * (V - 128) + 128) / 256;
			G = (256 * (Y) - 86  * (U - 128) - 179 * (V - 128) + 128) / 256;
			B = (256 * (Y) + 444 * (U - 128) + 0   * (V - 128) + 128) / 256;
		} else {
			R = (256 * (Y) + 0   * (U - 128) + 394 * (V - 128) + 128) / 256;
			G = (256 * (Y) - 47  * (U - 128) - 117 * (V - 128) + 128) / 256;
			B = (256 * (Y) + 464 * (U - 128) + 0   * (V - 128) + 128) / 256;
		}
	}

	bgra[2] = __clip(R, 0, 255);
	bgra[1] = __clip(G, 0, 255);
	bgra[0] = __clip(B, 0, 255);
	bgra[3] = (k << 4) + k;
}

static void alloc_palette(struct hcfb_device *fbdev)
{
	if (fbdev->palette_alloc)
		return;

	if (fbdev->use_static_header) {
		unsigned long addr = (unsigned long)fbdev->static_header + fbdev->static_header_offset;
		fbdev->palette_alloc = (uint8_t *)addr;
		memset(fbdev->palette_alloc, 0, 2048);
		fbdev->palette_hw = hc_dma_set_uncached(fbdev->palette_alloc, 2048);
		fbdev->palette_sw = fbdev->palette_hw + 1024;
		fbdev->static_header_offset += 2048;
	} else {
		fbdev->palette_alloc = kmalloc(2048 + 32, GFP_KERNEL);
		if (!fbdev->palette_alloc)
			return;
		memset(fbdev->palette_alloc, 0, 2048);
		fbdev->palette_hw = hc_dma_set_uncached(
			(void *)ALIGN((unsigned long)fbdev->palette_alloc, 32), 2048);
		fbdev->palette_sw = fbdev->palette_hw + 1024;
	}
}

static void free_palette(struct hcfb_device *fbdev)
{
	if (!fbdev->palette_alloc)
		return;

	if (fbdev->use_static_header) {
		/* always keep the palette_alloc buffer since it can only be allocated from fbdev->static_header once */
		memset(fbdev->palette_alloc, 0, 2048);
	} else {
		kfree(fbdev->palette_alloc);
		fbdev->palette_alloc = NULL;
		fbdev->palette_hw = NULL;
		fbdev->palette_sw = NULL;
	}
}

static void set_palette(struct hcfb_device *fbdev, hcfb_palette_t *palette)
{
	uint8_t type = palette->palette_type;
	uint8_t alpha_range = palette->alpha_range;
	uint8_t rgb_order = palette->rgb_order;
	uint8_t alpha = 0, R = 0, G = 0, B = 0;
	uint8_t *src, *dst;
	int i;

	dst = fbdev->palette_sw;
	src = palette->palette;
	for (i = 0; i < 256; i++, src += 4, dst += 4) {
		if (i < palette->ncolors) {
			switch (rgb_order) {
			case HCFB_RGB_ORDER_ABGR:
				alpha = src[3];
				B = src[2];
				G = src[1];
				R = src[0];
				break;
			case HCFB_RGB_ORDER_RGBA:
				R = src[3];
				G = src[2];
				B = src[1];
				alpha = src[0];
				break;
			case HCFB_RGB_ORDER_BGRA:
				B = src[3];
				G = src[2];
				R = src[1];
				alpha = src[0];
				break;
			case HCFB_RGB_ORDER_ARGB:
			default:
				alpha = src[3];
				R = src[2];
				G = src[1];
				B = src[0];
				break;
			}
		} else {
			alpha = 0;
			if (type == HCFB_PALETTE_YCBCR) {
				R = 0x10;
				B = 0x80;
				G = 0x80;
			} else {
				R = 0;
				B = 0;
				G = 0;
			}
		}

		dst[3] = alpha;
		dst[2] = R;
		dst[1] = G;
		dst[0] = B;
	}

	if (alpha_range != HCFB_ALPHA_RANGE_255) {
		dst = fbdev->palette_sw;
		for (i = 0; i < 256; i++, dst += 4) {
			alpha = dst[3];
			if (alpha_range == HCFB_ALPHA_RANGE_127) {
				alpha <<= 1;
				alpha |= (dst[3] >> 6);
			} else {
				/* HCFB_ALPHA_RANGE_127 */
				alpha <<= 4;
				alpha |= dst[3];
			}
			dst[3] = alpha;
		}
	}

	fbdev->palette_type_sw = type;
	fbdev->palette_rgb_order_sw = rgb_order;
	fbdev->palette_alpha_range_sw = alpha_range;
	fbdev->palette_ncolors_sw = 256;

	if (fbdev->palette_type_sw == HCFB_PALETTE_YCBCR) {
		for (i = 0; i < fbdev->palette_ncolors_sw; i++)
			palette_yuv2rgb(fbdev->palette_hw + i * 4,
					 fbdev->palette_sw + i * 4, true, false);
	} else {
		memcpy(fbdev->palette_hw, fbdev->palette_sw, 1024);
	}
}

static int gma_dmba_update(struct hcfb_device *fbdev)
{
	gma_dmba_block_t *block = fbdev->block[fbdev->sw_block_id];
	gma_header_t *header = &block->header;
	unsigned long flags = 0;

	if (fbdev->fb_mem == NULL)
		return 0;

	spin_lock_irqsave(&fbdev->lock, flags);

	header->is_last_block = true;
	header->alpha_closed = false;
	if (fbdev->scale_dir == SCALE_DIR_OFF) {
		header->scale_on = false;
	} else {
		header->inc_h_frag = fbdev->h_scale & GENMASK(11, 0);
		header->inc_h_int = (fbdev->h_scale & GENMASK(15, 12)) >> 12;
		header->inc_v_frag = fbdev->v_scale & GENMASK(11, 0);
		header->inc_v_int = (fbdev->v_scale & GENMASK(15, 12)) >> 12;
		if (fbdev->scale_dir == SCALE_DIR_UP) {
			header->scale_on = true;
			header->edge_preserve_on = fbdev->scale_ep_on;
		} else if (fbdev->scale_dir == SCALE_DIR_DOWN) {
			header->scale_on = true;
			header->edge_preserve_on = false;
		}
	}

	header->gma_mode = fbdev->color_format;
	header->color_by_color = !!!fbdev->global_alpha_on;
	header->global_alpha  = fbdev->global_alpha;
	header->clut_mode = fbdev->clut_mode;
	if (fbdev->color_format >= HCFB_FMT_CLUT2 && fbdev->color_format <= HCFB_FMT_ACLUT88) {
		header->clut_base = (uint32_t)CPHYSADDR(fbdev->palette_hw);
		header->clut_segment = fbdev->clut_segment;
		header->clut_update = true;
		header->rgb_order = fbdev->palette_rgb_order_sw;
	} else {
		header->clut_base = 0;
		header->clut_update = false;
		header->rgb_order = HCFB_RGB_ORDER_ARGB;
	}

	header->pre_multiply = fbdev->pre_multiply;
	header->csc_mode = fbdev->enhance.cscmode;
	header->edge_preserve_reduce_thr = 32;
	header->edge_preserve_avg_thr = 170;

	header->sx = fbdev->sx;
	header->ex = fbdev->ex;
	header->sy = fbdev->sy;
	header->ey = fbdev->ey;
	header->src_w = fbdev->src_w;
	header->src_h = fbdev->src_h;
	header->pitch = fbdev->pitch;
	header->next = 0;
	header->bitmap_addr = (uint32_t)CPHYSADDR(fbdev->fb_mem + fbdev->off_pitch);
	header->scale_mode  = fbdev->scale_mode;
	header->filter_select  = fbdev->filter_select;

	memcpy((void *)block->buf + 576, fbdev->enhance_coef, sizeof(fbdev->enhance_coef));
	memcpy((void *)block->buf + 64, fbdev->filter_coef, sizeof(fbdev->filter_coef));

	gma_update_screen(fbdev, (uint32_t)header);
	fbdev->sw_block_id = (fbdev->sw_block_id + 1) % 2;

	spin_unlock_irqrestore(&fbdev->lock, flags);
	return 0;
}

static void hcfb_notify_vblank(void *arg, unsigned long param)
{
	struct hcfb_device *fbdev = (struct hcfb_device *)arg;

	fbdev->vblank_count++;
	wake_up_interruptible(&fbdev->wait);
}

static int hcfb_set_color_format(struct hcfb_device *fbdev, struct fb_var_screeninfo *var)
{
	if (var->bits_per_pixel == 8) {
		fbdev->color_format = HCFB_FMT_CLUT8;
	} else if (var->bits_per_pixel == 16) {
		if (var->green.length == 6) {
			fbdev->color_format = HCFB_FMT_RGB565;
		} else if (var->green.length == 5) {
			fbdev->color_format = HCFB_FMT_ARGB1555;
		} else {
			if (var->transp.length == 0) {
				fbdev->color_format = HCFB_FMT_RGB444;
			} else if (var->transp.length == 4) {
				fbdev->color_format = HCFB_FMT_ARGB4444;
			} else {
				return -1;
			}
		}
	} else if (var->bits_per_pixel == 32) {
		if (var->transp.length == 8) {
			fbdev->color_format = HCFB_FMT_ARGB8888;
		} else if (var->transp.length == 0) {
			fbdev->color_format = HCFB_FMT_RGB888;
		} else {
			return -1;
		}
	} else {
		return -1;
	}

	return 0;
}

static void hcfb_hwdeinit(struct hcfb_device *fbdev,
			  struct fb_var_screeninfo *var)
{
	if (fbdev->vblank_ntkey != -1) {
		avp_work_notifier_teardown(fbdev->vblank_ntkey);
		fbdev->vblank_ntkey = -1;
	}
	fbdev->block[0] = NULL;
	fbdev->block[1] = NULL;
}

static void hcfb_hwinit(struct hcfb_device *fbdev,
			  struct fb_var_screeninfo *var)
{
	hcfb_palette_t palette = default_palette;
	uint32_t x, y, w, h, h_mul, h_div, v_mul, v_div;

	init_waitqueue_head(&fbdev->wait);

	fbdev->vblank_ntkey = -1;

	hcfb_set_color_format(fbdev, var);
	fbdev->bits_per_pixel = var->bits_per_pixel;
	fbdev->green_length = var->green.length;
	fbdev->transp_length = var->transp.length;

	fbdev->filter_select = 0;
	fbdev->clut_mode = CLUT_MODE_DMA;
	fbdev->global_alpha = 0xff;
	fbdev->global_alpha_on = false;
	fbdev->enhance.cscmode = HCFB_ENHANCE_CSCMODE_BT709;
	fbdev->enhance.brightness = 50;
	fbdev->enhance.contrast = 50;
	fbdev->enhance.saturation = 50;
	fbdev->enhance.hue = 50;
	fbdev->enhance.sharpness = 5;

	if (fbdev->use_static_header && !fbdev->block[0]) {
		if (!fbdev->block[0]) {
			unsigned long addr = (unsigned long)fbdev->static_header + fbdev->static_header_offset;
			fbdev->block[0] = (gma_dmba_block_t *)hc_dma_set_uncached((void *)addr, 4096);
			fbdev->block[1] = fbdev->block[0] + 1;
			fbdev->static_header_offset += sizeof(gma_dmba_block_t) * 2;
		}
	} else {
		fbdev->block[0] = (gma_dmba_block_t *)hc_dma_set_uncached(
				fbdev->inlineblock, sizeof(fbdev->inlineblock));
		fbdev->block[0] = (gma_dmba_block_t *)ALIGN((unsigned long)fbdev->block[0], 32);
		fbdev->block[1] = fbdev->block[0] + 1;
	}
	fbdev->palette_type_hw = HCFB_PALETTE_RGB; /* Always RGB for HW */

	fbdev->pitch = var->xres_virtual * (var->bits_per_pixel >> 3);
	fbdev->src_w = var->xres;
	fbdev->src_h = var->yres;

	generate_enhance_coef(fbdev->enhance_coef, &fbdev->enhance);

	set_csc_bypass(fbdev, 0);
	set_enhance_sharpness(fbdev, 1);
	set_global_alpha(fbdev, 0xff);

	x = 0;
	y = 0;
	w = var->xres;
	h = var->yres;
	h_mul = fbdev->h_mul;
	h_div = fbdev->h_div;
	v_mul = fbdev->v_mul;
	v_div = fbdev->v_div;
	fbdev->sx = x * h_mul / h_div;
	fbdev->sy = y * v_mul / v_div;
	fbdev->ex = (uint16_t)((x + w) * h_mul / h_div) - 1;
	fbdev->ey = (uint16_t)((y + h) * v_mul / v_div) - 1;

	if(fbdev->src_w == 1920 && fbdev->color_format == HCFB_FMT_ARGB8888){
		gma_set_line_buf_combination(fbdev, 0xb);
		printk("Error: to do ...\n");// need fine tune, pls ask window pic for help.
	}
	else if(fbdev->src_w <=1280){
		if(fb0_valid && fb1_valid)
			gma_set_line_buf_combination(fbdev, 0x2);
		else if(fb0_valid)
			gma_set_line_buf_combination(fbdev, 0xa);
		else if(fb1_valid)
			gma_set_line_buf_combination(fbdev, 0x12);
	}
	else
		gma_set_line_buf_combination(fbdev, 0x2);

	palette.palette = kmalloc(1024, GFP_KERNEL);
	if (WARN(palette.palette == NULL, "Error check!\n"))
		return;
	memset(palette.palette, 0, 1024);
	set_palette(fbdev, &palette);
	kfree(palette.palette);
}

static void hcfb_free_mem(struct fb_info *info)
{
	struct hcfb_device *fbdev = (struct hcfb_device *)(info->par);

	free_palette(fbdev);

	if (fbdev->buffer_source == HCFB_BUFFER_SOURCE_NONE)
		return;

	if (fbdev->buffer_source == HCFB_BUFFER_SOURCE_MMZ0)
		mmz_free(0, fbdev->fb_mem);
	else if (fbdev->buffer_source == HCFB_BUFFER_SOURCE_STATIC_ALLOC)
		iounmap(fbdev->fb_mem);
	else{
		dma_free_coherent(fbdev->dev, fbdev->fb_len, fbdev->fb_mem, fbdev->fb_phys);
	}

	fbdev->fb_mem = NULL;
	fbdev->fb_phys = 0;
	fbdev->fb_len = 0;
	info->fix.smem_start = 0;
	info->fix.smem_len = 0;
	info->screen_base = NULL;
	info->screen_size = 0;
}

static int hcfb_alloc_mem(struct fb_info *info)
{
	struct hcfb_device *fbdev = (struct hcfb_device *)(info->par);
	int layer_size;

	fbdev->pitch = info->var.xres_virtual * (info->var.bits_per_pixel >> 3);
	info->fix.line_length = fbdev->pitch;

	if (fbdev->buffer_source == HCFB_BUFFER_SOURCE_NONE)
		return 0;

	if (fbdev->fb_mem == NULL) {
		layer_size = info->var.xres_virtual * info->var.yres_virtual * (info->var.bits_per_pixel >> 3) + fbdev->extra_fb_len;
		if (fbdev->buffer_source == HCFB_BUFFER_SOURCE_MMZ0){
			fbdev->fb_mem = mmz_memalign(0, 32, layer_size);
		}else if(fbdev->buffer_source == HCFB_BUFFER_SOURCE_STATIC_ALLOC){
			if (fbdev->use_static_header) {
				if (!fbdev->static_header) {
					fbdev->static_header = ioremap(fbdev->fb_static_phys, fbdev->fb_static_len);
					memset(fbdev->static_header, 0, fbdev->static_header_size);
				}
				fbdev->fb_mem = fbdev->static_header + fbdev->static_header_size;
				fbdev->fb_phys = fbdev->fb_static_phys + fbdev->static_header_size;
				layer_size = fbdev->fb_static_len - fbdev->static_header_size;
			} else {
				if (fbdev->fb_static_len < (u32)layer_size) {
					fb_err(info, "static buffer (%uK) is smaller than the mode (%dK)\n",
					       fbdev->fb_static_len / 1024, layer_size / 1024);
					return -ENOMEM;
				}
				fbdev->fb_mem = ioremap(fbdev->fb_static_phys, fbdev->fb_static_len);
				fbdev->fb_phys = fbdev->fb_static_phys;
				layer_size = fbdev->fb_static_len;
			}
		}else{
			fbdev->fb_mem = dma_alloc_coherent(fbdev->dev, PAGE_ALIGN(layer_size),
						    &fbdev->fb_phys, GFP_KERNEL);
			if (!fbdev->fb_mem && layer_size <= 0x00400000) {
				fbdev->fb_static_phys = 0x04c00000;
				fbdev->fb_static_len = 0x00400000;
				fbdev->fb_mem = ioremap(fbdev->fb_static_phys, fbdev->fb_static_len);
				fbdev->fb_phys = fbdev->fb_static_phys;
				layer_size = fbdev->fb_static_len;
				fb_info(info, "VF320 static fallback framebuffer phys=0x%08x size=%dK\n",
					fbdev->fb_static_phys, layer_size / 1024);
			}
		}
		
		if (!fbdev->fb_mem) {
			fb_err(info, "fail to allocate framebuffer (size: %dK))",
			       layer_size / 1024);
			return -ENOMEM;
		}
	
		/*memset(fbdev->fb_mem, 0, fbdev->fb_len);*/
	
		info->fix.smem_start = fbdev->fb_phys;
		info->fix.smem_len = layer_size;
		fbdev->fb_len = layer_size;

		info->screen_base = fbdev->fb_mem;
		info->screen_size = info->var.xres * info->var.yres * (info->var.bits_per_pixel >> 3);
	} else {
		layer_size = info->var.xres_virtual * info->var.yres_virtual * (info->var.bits_per_pixel >> 3);
		if (layer_size > fbdev->fb_len)
			return -ENOMEM;
	}

	alloc_palette(fbdev);
	if (!fbdev->palette_alloc)
		return -ENOMEM;

	return 0;
}

static void hcfb_set_default_fix(struct fb_fix_screeninfo *fix)
{
	fix->xpanstep = 1;		/* zero if no hardware panning  */
	fix->ypanstep = 1;		/* zero if no hardware panning  */
	fix->ywrapstep = 1;		/* zero if no hardware ywrap    */

	memcpy(fix->id, "hcfb", strlen("hcfb"));
	fix->type = FB_TYPE_PACKED_PIXELS;
	fix->visual = FB_VISUAL_TRUECOLOR;
	fix->type_aux = 0;
	fix->accel = FB_ACCEL_NONE;
}

static void hcfb_set_default_var(struct fb_var_screeninfo *var)
{
	var->xres = 1280;
	var->yres = 720;
	var->xres_virtual = 1280;
	var->yres_virtual = 720;
	var->xoffset = 0;
	var->yoffset = 0;
	var->bits_per_pixel = 32;

	var->red = (struct fb_bitfield){ 16, 8, 0 };
	var->green = (struct fb_bitfield){ 8, 8, 0 };
	var->blue = (struct fb_bitfield){ 0, 8, 0 };
	var->transp = (struct fb_bitfield){ 24, 8, 0 };

	var->grayscale = 0;
	var->activate = FB_ACTIVATE_NOW;
	var->height = -1;
	var->width = -1;
	var->accel_flags = 0;
}

static void hcfb_set_default_par(struct hcfb_device *fbdev)
{
	fbdev->scale_mode = SCALE_MODE_FILTER;
	fbdev->buffer_source = HCFB_BUFFER_SOURCE_SYSTEM;
}

static int hcfb_blank(int blank, struct fb_info *info)
{
	struct hcfb_device *fbdev = (struct hcfb_device *)info->par;

	if (blank == FB_BLANK_UNBLANK) {
		gma_show_onoff(fbdev, 1);
	} else if (blank == FB_BLANK_NORMAL) {
		gma_show_onoff(fbdev, 0);
	} else {
		return -1;
	}

	return 0;
}

static int hcfb_waitforvblank(struct hcfb_device *fbdev)
{
	unsigned int count = fbdev->vblank_count;
	int ret;

	fbdev->vblank_ntkey = avp_work_notifier_oneshot_setup_proxy(DIS_NOTIFY_VBLANK,
						   hcfb_notify_vblank,
						   (void *)fbdev);
	ret = wait_event_interruptible_timeout(fbdev->wait, count != fbdev->vblank_count, HZ/30);
	if (ret == 0) {
		ret = -1;
		avp_work_notifier_teardown(fbdev->vblank_ntkey);
		fbdev->vblank_ntkey = -1;
	} else {
		ret = 0;
	}

	return ret;
}

static int hcfb_pan_display(struct fb_var_screeninfo *var, struct fb_info *info)
{
	struct hcfb_device *fbdev = (struct hcfb_device *)info->par;

	fbdev->off_pitch = info->fix.line_length * var->yoffset +
			     var->xoffset * (fbdev->bits_per_pixel >> 3);

	info->var.xoffset = var->xoffset;
	info->var.yoffset = var->yoffset;

	hcfb_update(fbdev, &info->var);
	gma_dmba_update(fbdev);

	return 0;
}

static int hcfb_check_var(struct fb_var_screeninfo *var, struct fb_info *info)
{
	struct hcfb_device *fbdev = (struct hcfb_device *)info->par;
	size_t bytes;

	/* written so that a huge offset cannot wrap the sum */
	if (var->xres > var->xres_virtual ||
	    var->xoffset > var->xres_virtual - var->xres ||
	    var->yres > var->yres_virtual ||
	    var->yoffset > var->yres_virtual - var->yres) {
		return -1;
	}

	if (var->bits_per_pixel <= 8) {
		var->bits_per_pixel = 8;
	} else if (var->bits_per_pixel <= 16) {
		var->bits_per_pixel = 16;
	} else if (var->bits_per_pixel <= 32) {
		var->bits_per_pixel = 32;
	}

	/*
	 * The mode has to fit the buffer that is already there. Refuse it here,
	 * before hcfb_set_par() switches the layer off, and without letting
	 * xres_virtual * yres_virtual * bytes wrap to a small number.
	 */
	if (fbdev->fb_len &&
	    (check_mul_overflow((size_t)var->xres_virtual, (size_t)var->yres_virtual, &bytes) ||
	     check_mul_overflow(bytes, (size_t)(var->bits_per_pixel >> 3), &bytes) ||
	     bytes > fbdev->fb_len))
		return -EINVAL;

	switch (var->bits_per_pixel) {
	case 8:
		var->red.offset = 0;
		var->red.length = 8;
		var->red.msb_right = 0;
		var->green.offset = 0;
		var->green.length = 0;
		var->green.msb_right = 0;
		var->blue.offset = 0;
		var->blue.length = 0;
		var->blue.msb_right = 0;
		var->transp.offset = 0;
		var->transp.length = 0;
		var->transp.msb_right = 0;
		break;

	case 16:
		if (var->xres_virtual > 2560) {
			fb_err(info,
			       "don't support > 2560 x resolution when 16bit output\n");
			return -1;
		}

		if (var->green.length <= 4) {
			var->green.length = 4;
		} else if (var->green.length <= 5) {
			var->green.length = 5;
		} else {
			var->green.length = 6;
		}

		var->blue.offset = 0;
		var->blue.length =
			(var->green.length == 6) ? 5 : var->green.length;
		var->blue.msb_right = 0;
		var->green.offset = var->blue.offset + var->blue.length;
		var->green.msb_right = 0;
		var->red.offset = var->green.offset + var->green.length;
		var->red.length =
			(var->green.length == 6) ? 5 : var->green.length;
		var->red.msb_right = 0;
		if (var->transp.length == 0) {
			var->transp.offset = 0;
			var->transp.length = 0;
		} else {
			var->transp.offset =
				(var->red.offset + var->red.length) & 0xF;
			var->transp.length = 16 - var->transp.offset;
		}
		var->transp.msb_right = 0;
		break;

	case 32:
		var->red.offset = 16;
		var->red.length = 8;
		var->red.msb_right = 0;
		var->green.offset = 8;
		var->green.length = 8;
		var->green.msb_right = 0;
		var->blue.offset = 0;
		var->blue.length = 8;
		var->blue.msb_right = 0;
		var->transp.offset = 24;
		if (var->transp.length) {
			var->transp.length = 8;
		}
		var->transp.msb_right = 0;
		break;

	default:
		return -1;
	}

	return 0;
}

static int hcfb_set_par(struct fb_info *info)
{
	struct hcfb_device *fbdev = (struct hcfb_device *)info->par;
	struct fb_var_screeninfo *var = &info->var;
	int ret = 0;
	bool onoff = fbdev->gma_onoff;
	bool same_format = fbdev->hwinited &&
		fbdev->bits_per_pixel == var->bits_per_pixel &&
		fbdev->src_w == var->xres && fbdev->src_h == var->yres &&
		fbdev->green_length == var->green.length &&
		fbdev->transp_length == var->transp.length;

	if (fbdev->hwinited && !same_format && onoff) {
		ret = gma_show_onoff_sync(fbdev, false);
		if (ret)
			return ret;
	}

	info->fix.line_length = var->xres_virtual * (var->bits_per_pixel >> 3);
	info->fix.visual = var->bits_per_pixel == 8 ?
		FB_VISUAL_PSEUDOCOLOR : FB_VISUAL_TRUECOLOR;

	if (same_format) {
		if (onoff && !(var->vmode & FB_VMODE_YWRAP))
			gma_show_onoff(fbdev, true);
		return 0;
	}

	hcfb_set_color_format(fbdev, var);

	ret = hcfb_alloc_mem(info);
	if (ret) {
		fb_err(info,
		       "Failed to alloc memory for framebuffer device: %d\n",
		       ret);
		return ret;
	}

	hcfb_update(fbdev, var);
	gma_dmba_update(fbdev);

	if (onoff&&!(var->vmode & FB_VMODE_YWRAP)) {
		gma_show_onoff(fbdev, 1);
	}

	return 0;
}

static int hcfb_ioctl(struct fb_info *info, u32 cmd, unsigned long arg)
{
	struct hcfb_device *fbdev = (struct hcfb_device *)info->par;
	hcfb_scale_t scale_param = { 0 };
	hcfb_lefttop_pos_t lt_pos = {0};
	void __user *argp = (void __user *)arg;
	int rc = 0;

	switch (cmd) {
	case HCFBIOSET_SCALE:
		if (copy_from_user(&scale_param, argp, sizeof(scale_param)))
			return -EFAULT;
		if (!hcfb_scale_valid(&scale_param))
			return -EINVAL;

		hcfb_set_scale(info, &scale_param);
		rc = 0;
		break;

	case HCFBIOGET_SCALE_ONOFF:{
		unsigned long on = 0;

		if(fbdev->scale_dir != SCALE_DIR_OFF)
			on = 1;
		if (copy_to_user(argp,&on,  sizeof(on)))
			return -EFAULT;
		rc = 0;
		break;

	}
	case HCFBIOGET_ENHANCE:
		rc = copy_to_user(argp, &fbdev->enhance, sizeof(hcfb_enhance_t)) ? -EFAULT : 0;
		break;

	case HCFBIOSET_ENHANCE:
		if (copy_from_user(&fbdev->enhance, argp, sizeof(hcfb_enhance_t)))
			return -EFAULT;

		generate_enhance_coef(fbdev->enhance_coef, &fbdev->enhance);
		gma_dmba_update(fbdev);
		rc = 0;
		break;

	case FBIO_WAITFORVSYNC:
		rc = hcfb_waitforvblank(fbdev);
		break;

	case HCFBIOSET_MMAP_CACHE:
		if((hcfb_mmap_cache_e)argp == HCFB_MMAP_CACHE)
			fbdev->mmap_cache = HCFB_MMAP_CACHE;
		else
			fbdev->mmap_cache = HCFB_MMAP_NO_CACHE;
		break;
	case HCFBIOSET_SET_LEFTTOP_POS:
		if (copy_from_user(&lt_pos, argp, sizeof(lt_pos)))
			return -EFAULT;
		/* the copy, not the user pointer */
		hcfb_set_left_top(info, &lt_pos);
		rc = 0;
		break;
	default:
		break;
	}

	return 0;
}

static int hcfb_open(struct fb_info *info, int user)
{
	struct hcfb_device *fbdev = (struct hcfb_device *)info->par;
	int ret;

	if (info == NULL) {
		fb_err(info, " info is null, 0x%x\n", (unsigned int)info);
		return -1;
	}

	if (fbdev == NULL) {
		fb_err(info, "fbdev is %x\n", (unsigned int)fbdev);
		return -1;
	}

	ret = hcfb_alloc_mem(info);
	if (ret) {
		fb_err(info,
		       "Failed to alloc memory for framebuffer device: %d\n",
		       ret);
		return ret;
	}

	if (fbdev->hwinited == 0) {
		hcfb_hwinit(fbdev, &info->var);
		fbdev->hwinited = 1;
	}

	gma_dmba_update(fbdev);

	if (user) {
		fbdev->open_cnt++;
	}

	return 0;
}

static int hcfb_release(struct fb_info *info, int user)
{
	struct hcfb_device *fbdev = (struct hcfb_device *)info->par;

	if (user) {
		fbdev->open_cnt--;
	}

	/* Preserve the default-on GMA when an application closes /dev/fb0.
	 * Previously the last close blanked the projector until the next open,
	 * even though the framebuffer contents remained valid.  Non-default-on
	 * boards retain their original power-down behavior. */
	if (fbdev->open_cnt == 0 && fbdev->hwinited == 1 &&
	    !fbdev->persistent_on) {
		gma_show_onoff(fbdev, 0);
		hcfb_hwdeinit(fbdev, &info->var);
		//hcfb_free_mem(info);
		fbdev->hwinited = 0;
	}

	return 0;
}

static u32 hcfb_color_field(unsigned int value, const struct fb_bitfield *field)
{
	if (!field->length || field->length > 16 ||
	    field->offset > 32 - field->length)
		return 0;

	return ((value & 0xffff) >> (16 - field->length)) << field->offset;
}

static void hcfb_palette_reg(struct hcfb_device *fbdev, unsigned int regno,
			     unsigned int red, unsigned int green,
			     unsigned int blue, unsigned int transp)
{
	u8 *palette = fbdev->palette_sw + regno * 4;

	palette[0] = blue >> 8;
	palette[1] = green >> 8;
	palette[2] = red >> 8;
	palette[3] = transp >> 8;
}

static void hcfb_palette_update(struct hcfb_device *fbdev, unsigned int end)
{
	fbdev->palette_ncolors_sw = max_t(unsigned int, fbdev->palette_ncolors_sw, end);
	fbdev->palette_type_sw = HCFB_PALETTE_RGB;
	fbdev->palette_alpha_range_sw = HCFB_ALPHA_RANGE_255;
	fbdev->palette_rgb_order_sw = HCFB_RGB_ORDER_ARGB;

	memcpy(fbdev->palette_hw, fbdev->palette_sw, 1024);
	if (fbdev->hwinited)
		gma_dmba_update(fbdev);
}

static int hcfb_setcolreg(unsigned int regno, unsigned int red, unsigned int green,
			  unsigned int blue, unsigned int transp, struct fb_info *info)
{
	struct hcfb_device *fbdev = info->par;
	struct fb_var_screeninfo *var = &info->var;

	if (info->fix.visual == FB_VISUAL_TRUECOLOR) {
		if (regno >= ARRAY_SIZE(fbdev->pseudo_palette))
			return -EINVAL;

		if (var->grayscale) {
			unsigned int gray = (red * 77 + green * 151 + blue * 28) >> 8;

			red = gray;
			green = gray;
			blue = gray;
		}

		/* fbcon colors must remain visible even with a zero cmap alpha. */
		fbdev->pseudo_palette[regno] =
			hcfb_color_field(red, &var->red) |
			hcfb_color_field(green, &var->green) |
			hcfb_color_field(blue, &var->blue) |
			hcfb_color_field(0xffff, &var->transp);
		return 0;
	}

	if (regno >= 256 || !fbdev->palette_sw || !fbdev->palette_hw)
		return -EINVAL;
	hcfb_palette_reg(fbdev, regno, red, green, blue, transp);
	hcfb_palette_update(fbdev, regno + 1);
	return 0;
}

static int hcfb_setcmap(struct fb_cmap *cmap, struct fb_info *info)
{
	struct hcfb_device *fbdev = info->par;
	unsigned int i, len = cmap->len;

	if (cmap->start > 256 || len > 256 - cmap->start)
		return -EINVAL;
	if (!len)
		return 0;
	if (!cmap->red || !cmap->green || !cmap->blue)
		return -EINVAL;

	if (info->fix.visual == FB_VISUAL_TRUECOLOR) {
		/* A 256-entry user cmap is valid; only the first 16 are used. */
		if (cmap->start >= ARRAY_SIZE(fbdev->pseudo_palette))
			return 0;
		len = min_t(unsigned int, len,
			    ARRAY_SIZE(fbdev->pseudo_palette) - cmap->start);
		for (i = 0; i < len; i++)
			hcfb_setcolreg(cmap->start + i, cmap->red[i],
				       cmap->green[i], cmap->blue[i], 0xffff, info);
		return 0;
	}

	if (!fbdev->palette_sw || !fbdev->palette_hw)
		return -EINVAL;
	for (i = 0; i < len; i++)
		hcfb_palette_reg(fbdev, cmap->start + i, cmap->red[i],
				 cmap->green[i], cmap->blue[i],
				 cmap->transp ? cmap->transp[i] : 0xffff);
	hcfb_palette_update(fbdev, cmap->start + len);
	return 0;
}

/* cfb helpers expect valid geometry and use 32-bit framebuffer bit offsets. */
static bool hcfb_console_rect_valid(struct fb_info *info, u32 x, u32 y,
				    u32 width, u32 height)
{
	u32 bpp = info->var.bits_per_pixel;
	u64 line_bits = (u64)info->fix.line_length * 8;
	u64 end_bit;

	if (!info->screen_base || !width || !height ||
	    (bpp != 8 && bpp != 16 && bpp != 32) ||
	    x > info->var.xres_virtual || width > info->var.xres_virtual - x ||
	    y > info->var.yres_virtual || height > info->var.yres_virtual - y ||
	    width > INT_MAX / bpp || !line_bits || line_bits > INT_MAX ||
	    (u64)(x + width) * bpp > line_bits)
		return false;

	end_bit = (u64)(y + height - 1) * line_bits + (u64)(x + width) * bpp;
	return end_bit <= U32_MAX - (BITS_PER_LONG - 1) &&
		end_bit <= (u64)info->fix.smem_len * 8;
}

static bool hcfb_console_y(struct fb_info *info, u32 y, u32 height,
			   bool flip, u32 *mapped_y)
{
	if (flip) {
		/* Reflection is about the visible frame, not virtual pan storage. */
		if (y > info->var.yres || height > info->var.yres - y)
			return false;
		*mapped_y = info->var.yres - y - height;
	} else {
		*mapped_y = y;
	}
	return true;
}

static void hcfb_fillrect(struct fb_info *info, const struct fb_fillrect *rect)
{
	struct fb_fillrect mapped = *rect;

	if (!hcfb_console_y(info, rect->dy, rect->height,
			    READ_ONCE(console_flip_y), &mapped.dy) ||
	    !hcfb_console_rect_valid(info, mapped.dx, mapped.dy,
				     mapped.width, mapped.height))
		return;
	cfb_fillrect(info, &mapped);
}

static void hcfb_copyarea(struct fb_info *info, const struct fb_copyarea *area)
{
	struct fb_copyarea mapped = *area;
	bool flip = READ_ONCE(console_flip_y);

	if (!hcfb_console_y(info, area->sy, area->height, flip, &mapped.sy) ||
	    !hcfb_console_y(info, area->dy, area->height, flip, &mapped.dy) ||
	    !hcfb_console_rect_valid(info, mapped.sx, mapped.sy,
				     mapped.width, mapped.height) ||
	    !hcfb_console_rect_valid(info, mapped.dx, mapped.dy,
				     mapped.width, mapped.height))
		return;
	/* Let cfb choose the overlap-safe direction after reflection. */
	cfb_copyarea(info, &mapped);
}

static void hcfb_imageblit(struct fb_info *info, const struct fb_image *image)
{
	struct fb_image mapped = *image;
	bool flip = READ_ONCE(console_flip_y);
	size_t row_bytes, size;
	u32 row;

	if (!image->data ||
	    !hcfb_console_y(info, image->dy, image->height, flip, &mapped.dy) ||
	    !hcfb_console_rect_valid(info, mapped.dx, mapped.dy,
				     mapped.width, mapped.height))
		return;

	/* cfb consumes packed mono rows, or one byte per color index. */
	row_bytes = image->depth == 1 ? DIV_ROUND_UP(image->width, 8) : image->width;
	if (check_mul_overflow(row_bytes, (size_t)image->height, &size) ||
	    size > ULONG_MAX - (unsigned long)image->data)
		return;
	if (!flip) {
		cfb_imageblit(info, image);
		return;
	}

	/* Reverse glyph rows as well as their placement, without allocating. */
	mapped.height = 1;
	for (row = 0; row < image->height; row++) {
		mapped.dy = info->var.yres - image->dy - 1 - row;
		mapped.data = image->data + (size_t)row * row_bytes;
		cfb_imageblit(info, &mapped);
	}
}

static int hcfb_mmap(struct fb_info *info, struct vm_area_struct *vma)
{
	struct hcfb_device *fbdev = (struct hcfb_device *)info->par;
	unsigned long mmio_pgoff;
	unsigned long start;
	u32 len;

	/*
	 * Ugh. This can be either the frame buffer mapping, or
	 * if pgoff points past it, the mmio mapping.
	 */
	start = info->fix.smem_start;
	len = info->fix.smem_len;
	mmio_pgoff = PAGE_ALIGN((start & ~PAGE_MASK) + len) >> PAGE_SHIFT;
	if (vma->vm_pgoff >= mmio_pgoff) {
		if (info->var.accel_flags) {
			return -EINVAL;
		}

		vma->vm_pgoff -= mmio_pgoff;
		start = info->fix.mmio_start;
		len = info->fix.mmio_len;
	}

	vma->vm_page_prot = vm_get_page_prot(vma->vm_flags);
	if(fbdev->mmap_cache == HCFB_MMAP_NO_CACHE){
		fb_pgprotect(NULL, vma, start);
	}

	return vm_iomap_memory(vma, start, len);
}

static struct fb_ops hcfb_ops = {
	.owner = THIS_MODULE,
	.fb_read = fb_io_read,
	.fb_write = fb_io_write,
	.fb_open = hcfb_open,
	.fb_release = hcfb_release,
	.fb_ioctl = hcfb_ioctl,
	.fb_check_var = hcfb_check_var,
	.fb_set_par = hcfb_set_par,
	.fb_setcolreg = hcfb_setcolreg,
	.fb_setcmap = hcfb_setcmap,
	.fb_pan_display = hcfb_pan_display,
	.fb_fillrect = hcfb_fillrect,
	.fb_copyarea = hcfb_copyarea,
	.fb_imageblit = hcfb_imageblit,
	.fb_blank = hcfb_blank,
	.fb_mmap = hcfb_mmap,
};

static int hcfb_probe(struct platform_device *pdev)
{
	struct fb_info *info = NULL;
	struct hcfb_device *fbdev = NULL;
	struct resource *res;
	hcfb_scale_t scale;
	u32 h_div = 1, v_div = 1, h_mul = 1, v_mul = 1;
	const char *buffer_source = NULL;
	int ret = 0;
	int pre_multiply = 0;
	u32 fb_static_phys = 0;
	u32 static_header_size = 0;

	info = framebuffer_alloc(sizeof(struct hcfb_device), &pdev->dev);
	if (!info) {
		return -ENOMEM;
	}

	ret = fb_alloc_cmap(&info->cmap, 256, 1);
	if (ret < 0) {
		fb_err(info, "alloc cmap fail\n");
		goto err_fb;
	}

	info->fbops = &hcfb_ops;
	platform_set_drvdata(pdev, info);

	fbdev = (struct hcfb_device *)info->par;
	memset((void *)fbdev, 0, sizeof(*fbdev));
	info->pseudo_palette = fbdev->pseudo_palette;

	fbdev->dev = &pdev->dev;
	fbdev->dev->coherent_dma_mask = DMA_BIT_MASK(32);
	if (!fbdev->dev->dma_mask)
		fbdev->dev->dma_mask = &fbdev->dev->coherent_dma_mask;
	spin_lock_init(&fbdev->lock);
	
	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	if (!res) {
		ret = -ENODEV;
		goto err_fb;
	}
	fbdev->iobase = ioremap(res->start, res->end - res->start + 1);
	if (!fbdev->iobase) {
		ret = -ENOMEM;
		goto err_fb;
	}
	info->fix.mmio_start = res->start;
	info->fix.mmio_len = resource_size(res);

	hcfb_set_default_var(&info->var);
	hcfb_set_default_fix(&info->fix);
	hcfb_set_default_par(fbdev);

	of_property_read_u32(pdev->dev.of_node, "bits_per_pixel", (u32 *)&info->var.bits_per_pixel);
	of_property_read_u32(pdev->dev.of_node, "xres", (u32 *)&info->var.xres);
	of_property_read_u32(pdev->dev.of_node, "yres", (u32 *)&info->var.yres);
	of_property_read_u32(pdev->dev.of_node, "xres_virtual", (u32 *)&info->var.xres_virtual);
	of_property_read_u32(pdev->dev.of_node, "yres_virtual", (u32 *)&info->var.yres_virtual);
	of_property_read_u32(pdev->dev.of_node, "xoffset", (u32 *)&info->var.xoffset);
	of_property_read_u32(pdev->dev.of_node, "yoffset", (u32 *)&info->var.yoffset);
	of_property_read_u32(pdev->dev.of_node, "extra-buffer-size", (u32 *)&fbdev->extra_fb_len);

	of_property_read_u32_index(pdev->dev.of_node, "buffer-phy-static", 0, (u32 *)&fb_static_phys);
	of_property_read_u32_index(pdev->dev.of_node, "buffer-phy-static", 1, (u32 *)&fbdev->fb_static_len);

	fbdev->fb_static_phys = (fb_static_phys + PAGE_SIZE - 1) & PAGE_MASK;
	fbdev->fb_static_len -= fbdev->fb_static_phys - fb_static_phys;

	ret = hcfb_check_var(&info->var, info);
	if (ret) {
		goto err_fb;
	}
	info->fix.visual = info->var.bits_per_pixel == 8 ?
		FB_VISUAL_PSEUDOCOLOR : FB_VISUAL_TRUECOLOR;
	if (info->fix.visual == FB_VISUAL_TRUECOLOR)
		hcfb_setcmap(&info->cmap, info);

	if (!of_property_read_u32(pdev->dev.of_node, "pre-multiply", (u32 *)&pre_multiply)) {
		fbdev->pre_multiply = (uint8_t)pre_multiply;
	}
	else {
		fbdev->pre_multiply = true;
	}

	of_property_read_u32_index(pdev->dev.of_node, "scale", 0, (u32 *)&h_div);
	of_property_read_u32_index(pdev->dev.of_node, "scale", 1, (u32 *)&v_div);
	of_property_read_u32_index(pdev->dev.of_node, "scale", 2, (u32 *)&h_mul);
	of_property_read_u32_index(pdev->dev.of_node, "scale", 3, (u32 *)&v_mul);
	scale.h_div = h_div;
	scale.v_div = v_div;
	scale.h_mul = h_mul;
	scale.v_mul = v_mul;
	if (!hcfb_scale_valid(&scale)) {
		fb_err(info, "scale: 0 in a ratio other than 0:0\n");
		ret = -EINVAL;
		goto err_fb;
	}
	fbdev->left = 0;
	fbdev->top = 0;
	hcfb_set_scale(info, &scale);

	fbdev->buffer_source = HCFB_BUFFER_SOURCE_SYSTEM;
	if (!of_property_read_string(pdev->dev.of_node, "buffer-source", &buffer_source)) {
		if (!strcmp(buffer_source, "mmz0"))
			fbdev->buffer_source = HCFB_BUFFER_SOURCE_MMZ0;
		else if (!strcmp(buffer_source, "static")) {
				fbdev->buffer_source = HCFB_BUFFER_SOURCE_STATIC_ALLOC;
		} else
			fbdev->buffer_source = HCFB_BUFFER_SOURCE_SYSTEM;
	}

	if (of_property_read_bool(pdev->dev.of_node, "use-static-header")) {
		/* a u32 read into the 8-bit field also wrote the three bytes after it */
		of_property_read_u32_index(pdev->dev.of_node, "buffer-header-size", 0, &static_header_size);
		fbdev->static_header_size = static_header_size;
		if (fbdev->static_header_size >= (2 * sizeof(gma_dmba_block_t) + 2048))
			fbdev->use_static_header = 1;
	}

	ret = hcfb_alloc_mem(info);
	if (ret) {
		goto err_fb;
	}

	ret = register_framebuffer(info);
	if (ret < 0) {
		fb_err(info, "Failed to register framebuffer device: %d\n", ret);
		goto err_hcfb;
	}

	fbdev->persistent_on =
		of_property_read_bool(pdev->dev.of_node, "default-on");
	if (fbdev->persistent_on)
		gma_show_onoff(fbdev, true);
	else
		gma_show_onoff(fbdev, false);

	printk("fb node name: %s!\n", pdev->dev.of_node->name);
	if(!strcmp(pdev->dev.of_node->name, "fb0"))
	{	
		printk("fb0 enable!\n");
		fb0_valid = true;
	}
	
	if(!strcmp(pdev->dev.of_node->name, "fb1"))
	{
		printk("fb1 enable!\n");
		fb1_valid = true;
	}

	return 0;

err_hcfb:
	hcfb_free_mem(info);
err_fb:
	if (fbdev && fbdev->iobase)
		iounmap(fbdev->iobase);
	fb_dealloc_cmap(&info->cmap);
	framebuffer_release(info);
	platform_set_drvdata(pdev, NULL);
	return ret;
}

static void hcfb_remove(struct platform_device *pdev)
{
	struct fb_info *info = platform_get_drvdata(pdev);

	/*
	 * Detach fbcon and /dev/fbN before the module text can go away. The
	 * GMA stays enabled and keeps reading its block header from
	 * fbdev->inlineblock, which is part of the fb_info allocation, so
	 * that allocation (and its cmap) is leaked on purpose until another
	 * driver has reprogrammed HC_GMA_DMBA.
	 */
	unregister_framebuffer(info);
}

static const struct of_device_id hcfb_id_table[] = {
	{
		.compatible = "hichip,hc16xx-fb",
	},
	{},
};
MODULE_DEVICE_TABLE(of, hcfb_id_table);

static struct platform_driver hcfb_driver = {
	.driver =
		{
			.name = "hcfb",
			.of_match_table = hcfb_id_table,
		},
	.probe = hcfb_probe,
	.remove = hcfb_remove,
};
module_platform_driver(hcfb_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Banner Xia <banner.xia@hichiptech.com>");
MODULE_DESCRIPTION("HiChip Framebuffer Device Driver");
