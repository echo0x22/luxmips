// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * DRM driver for the graphics layer (GMA) of the HiChip HC16xx/D3100
 * display engine, as found in the VF320 projector.
 *
 * The display engine, the LVDS transmitter and the panel are brought up by
 * the bootloader and are never touched here. The driver only owns the
 * graphics layer: it points the layer at a fixed scanout buffer described
 * by the device tree, enables it and copies damaged areas from shmem-backed
 * framebuffers into that buffer.
 *
 * All register and block-header semantics are taken from the vendor fbdev
 * driver, drivers/video/fbdev/hc16xx-fb/hcfb.c ("hcfb" below). Nothing is
 * programmed that hcfb does not program for the same device-tree node.
 *
 * The driver binds to the same "hichip,hc16xx-fb" node as hcfb, so only one
 * of the two can be bound. It deliberately has no module alias for that
 * compatible: it is an alternative to hcfb and has to be loaded explicitly.
 */

#include <linux/bitfield.h>
#include <linux/bits.h>
#include <linux/dma-direction.h>
#include <linux/io.h>
#include <linux/iosys-map.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/sizes.h>

#include <drm/clients/drm_client_setup.h>
#include <drm/drm_atomic.h>
#include <drm/drm_atomic_helper.h>
#include <drm/drm_atomic_state_helper.h>
#include <drm/drm_connector.h>
#include <drm/drm_crtc_helper.h>
#include <drm/drm_damage_helper.h>
#include <drm/drm_drv.h>
#include <drm/drm_fbdev_shmem.h>
#include <drm/drm_format_helper.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_framebuffer.h>
#include <drm/drm_gem_atomic_helper.h>
#include <drm/drm_gem_framebuffer_helper.h>
#include <drm/drm_gem_shmem_helper.h>
#include <drm/drm_managed.h>
#include <drm/drm_modeset_helper_vtables.h>
#include <drm/drm_print.h>
#include <drm/drm_probe_helper.h>
#include <drm/drm_vblank.h>
#include <drm/drm_vblank_helper.h>

#define DRIVER_NAME	"hc16xx-drm"
#define DRIVER_DESC	"HiChip HC16xx/D3100 graphics layer"
#define DRIVER_MAJOR	1
#define DRIVER_MINOR	0

/*
 * GMA registers, relative to the "reg" base of the fb node (hcfb names).
 */
#define HC_GMA_CTL		0x300
#define HC_GMA_CTL_ON		BIT(0)	/* layer visible */
#define HC_GMA_CTL_SHARPNESS	BIT(18)	/* hcfb: set_enhance_sharpness() */
#define HC_GMA_CTL_CSC_BYPASS	BIT(19)	/* hcfb: set_csc_bypass() */
#define HC_GMA_DMBA		0x304	/* bus address of the block header */
#define HC_GMA_K		0x308
#define HC_GMA_K_ALPHA		GENMASK(7, 0)
#define HC_GMA_K_ALPHA_ON	BIT(16)	/* set by hcfb for alpha < 0xff */
#define HC_GMA_MASK		0x350
#define HC_GMA_MASK_HOLD	BIT(0)	/* held around CTL/DMBA updates */

/*
 * Not used, listed for reference only:
 *
 * 0x3b8 HC_GMA_LINEBUF  hcfb writes it from hcfb_hwinit() only once its
 *                       fb0_valid/fb1_valid flags are set, which happens
 *                       after fbcon has already opened the device. On the
 *                       VF320 it therefore keeps the bootloader's value,
 *                       and so it does here.
 * 0xb00 HC_GMA_CTL_HW   read-only copy of HC_GMA_CTL as currently latched by
 *                       the hardware; hcfb polls bit 0 in its synchronous
 *                       disable path, which this driver does not have.
 */

/*
 * Block header ("DMBA block"). The hardware reads it from RAM at the address
 * in HC_GMA_DMBA. Layout as gma_header_t / gma_dmba_block_t in hcfb, little
 * endian, 160 dwords per block.
 */
#define HC_GMA_BLOCK_DWORDS		160
#define HC_GMA_BLOCK_SIZE		(HC_GMA_BLOCK_DWORDS * sizeof(u32))

#define HC_GMA_HDR0_LAST_BLOCK		BIT(0)
#define HC_GMA_HDR0_MODE		GENMASK(7, 4)
#define   HC_GMA_MODE_ARGB8888		0x01	/* HCFB_FMT_ARGB8888 */
#define HC_GMA_HDR0_COLOR_BY_COLOR	BIT(8)	/* per-pixel alpha, no global alpha */
#define HC_GMA_HDR0_CLUT_MODE_DMA	BIT(9)
#define HC_GMA_HDR0_PRE_MULTIPLY	BIT(11)
#define HC_GMA_HDR0_CSC_BT709		BIT(12)
#define HC_GMA_HDR0_EP_REDUCE_THR	GENMASK(22, 16)
#define HC_GMA_HDR0_EP_AVG_THR		GENMASK(31, 24)
#define HC_GMA_HDR2_SX			GENMASK(11, 0)
#define HC_GMA_HDR2_EX			GENMASK(28, 16)
#define HC_GMA_HDR3_SY			GENMASK(11, 0)
#define HC_GMA_HDR3_EY			GENMASK(27, 16)
#define HC_GMA_HDR4_SRC_W		GENMASK(11, 0)
#define HC_GMA_HDR4_SRC_H		GENMASK(27, 16)
#define HC_GMA_HDR5_GLOBAL_ALPHA	GENMASK(7, 0)
#define HC_GMA_HDR5_PITCH		GENMASK(29, 16)
#define HC_GMA_HDR_NEXT			6
#define HC_GMA_HDR_BITMAP_ADDR		7
/* dword 8 (scale mode, filter select) and dword 9 (scale increments) stay 0 */

/* dwords 16..143 hold the scaler filter taps: all zero without scaling */
#define HC_GMA_BLOCK_ENHANCE_DWORD	144	/* byte offset 576 */

#define HC_GMA_MAX_SIZE		4095	/* 12-bit position and size fields */
#define HC_GMA_MAX_PITCH	16383	/* 14-bit pitch field */

/*
 * The two block headers live in the last page of the scanout region rather
 * than in kernel memory: the layer stays enabled when the driver is unbound,
 * so the header the hardware keeps reading must outlive the module.
 */
#define HC_GMA_BLOCK_AREA	SZ_4K
#define HC_GMA_NUM_BLOCKS	2

#define HC_GMA_OPAQUE_BLACK	0xff000000

/*
 * Colour-enhancement table as hcfb's generate_enhance_coef() produces it for
 * its defaults (BT.709, brightness/contrast/saturation/hue 50, sharpness 5).
 */
static const s32 hc16xx_drm_enhance_coef[] = {
	93, 314, 32, 0, -52, -173, 225, 0, 225, -204, -21, 0, 0,
};

static bool flip_y = true;
module_param(flip_y, bool, 0444);
MODULE_PARM_DESC(flip_y,
		 "Store the image bottom-up for the upside-down mounted panel (default: Y)");

struct hc16xx_drm {
	struct drm_device drm;

	/* modesetting pipeline */
	struct drm_plane plane;
	struct drm_crtc crtc;
	struct drm_encoder encoder;
	struct drm_connector connector;
	struct drm_display_mode mode;

	/* hardware */
	void __iomem *regs;
	void __iomem *scanout;		/* first pixel of the scanout buffer */
	void __iomem *blocks;		/* HC_GMA_NUM_BLOCKS block headers */
	u32 scanout_bus;
	u32 blocks_bus;
	unsigned int pitch;
	unsigned int next_block;
	bool pre_multiply;
	bool scanout_is_black;
	u32 block[HC_GMA_BLOCK_DWORDS];	/* scratch copy of a block header */
};

static inline struct hc16xx_drm *to_hc16xx_drm(struct drm_device *drm)
{
	return container_of(drm, struct hc16xx_drm, drm);
}

/*
 * Hardware access
 */

static void hc16xx_gma_hold(struct hc16xx_drm *hc, bool hold)
{
	u32 val = readl(hc->regs + HC_GMA_MASK);

	if (hold)
		val |= HC_GMA_MASK_HOLD;
	else
		val &= ~HC_GMA_MASK_HOLD;
	writel(val, hc->regs + HC_GMA_MASK);
}

static void hc16xx_gma_build_block(struct hc16xx_drm *hc)
{
	const struct drm_display_mode *mode = &hc->mode;
	u32 *block = hc->block;
	unsigned int i;

	memset(block, 0, HC_GMA_BLOCK_SIZE);

	block[0] = HC_GMA_HDR0_LAST_BLOCK |
		   FIELD_PREP(HC_GMA_HDR0_MODE, HC_GMA_MODE_ARGB8888) |
		   HC_GMA_HDR0_COLOR_BY_COLOR |
		   HC_GMA_HDR0_CLUT_MODE_DMA |
		   HC_GMA_HDR0_CSC_BT709 |
		   FIELD_PREP(HC_GMA_HDR0_EP_REDUCE_THR, 32) |
		   FIELD_PREP(HC_GMA_HDR0_EP_AVG_THR, 170);
	if (hc->pre_multiply)
		block[0] |= HC_GMA_HDR0_PRE_MULTIPLY;
	block[2] = FIELD_PREP(HC_GMA_HDR2_SX, 0) |
		   FIELD_PREP(HC_GMA_HDR2_EX, mode->hdisplay - 1);
	block[3] = FIELD_PREP(HC_GMA_HDR3_SY, 0) |
		   FIELD_PREP(HC_GMA_HDR3_EY, mode->vdisplay - 1);
	block[4] = FIELD_PREP(HC_GMA_HDR4_SRC_W, mode->hdisplay) |
		   FIELD_PREP(HC_GMA_HDR4_SRC_H, mode->vdisplay);
	block[5] = FIELD_PREP(HC_GMA_HDR5_GLOBAL_ALPHA, 0xff) |
		   FIELD_PREP(HC_GMA_HDR5_PITCH, hc->pitch);
	block[HC_GMA_HDR_NEXT] = 0;
	block[HC_GMA_HDR_BITMAP_ADDR] = hc->scanout_bus;

	for (i = 0; i < ARRAY_SIZE(hc16xx_drm_enhance_coef); i++)
		block[HC_GMA_BLOCK_ENHANCE_DWORD + i] = (u32)hc16xx_drm_enhance_coef[i];
}

/*
 * Mirrors hcfb_hwinit(), gma_dmba_update() and the probe-time
 * gma_show_onoff(true) of hcfb for a 1:1, 32-bit, default-on layer.
 */
static void hc16xx_gma_enable(struct hc16xx_drm *hc)
{
	unsigned int id = hc->next_block;
	void __iomem *dst = hc->blocks + id * HC_GMA_BLOCK_SIZE;
	unsigned int i;
	u32 val;

	val = readl(hc->regs + HC_GMA_CTL);
	val &= ~HC_GMA_CTL_CSC_BYPASS;
	writel(val, hc->regs + HC_GMA_CTL);

	val = readl(hc->regs + HC_GMA_CTL);
	val |= HC_GMA_CTL_SHARPNESS;
	writel(val, hc->regs + HC_GMA_CTL);

	val = readl(hc->regs + HC_GMA_K);
	val &= ~(HC_GMA_K_ALPHA_ON | HC_GMA_K_ALPHA);
	val |= FIELD_PREP(HC_GMA_K_ALPHA, 0xff);
	writel(val, hc->regs + HC_GMA_K);

	/*
	 * Like hcfb, alternate between two headers so that the one the
	 * hardware may be reading is not the one being written. After a
	 * reload the hardware can still point at either of them; rewriting
	 * that one is harmless as the contents are identical, so only words
	 * that differ are touched.
	 */
	hc16xx_gma_build_block(hc);
	for (i = 0; i < HC_GMA_BLOCK_DWORDS; i++) {
		if (readl(dst + i * sizeof(u32)) != hc->block[i])
			writel(hc->block[i], dst + i * sizeof(u32));
	}

	hc16xx_gma_hold(hc, true);
	writel(hc->blocks_bus + id * HC_GMA_BLOCK_SIZE, hc->regs + HC_GMA_DMBA);
	hc16xx_gma_hold(hc, false);
	hc->next_block = (id + 1) % HC_GMA_NUM_BLOCKS;

	val = readl(hc->regs + HC_GMA_CTL);
	val |= HC_GMA_CTL_ON;
	hc16xx_gma_hold(hc, true);
	writel(val, hc->regs + HC_GMA_CTL);
	hc16xx_gma_hold(hc, false);
}

/*
 * There is no layer-off path on purpose. hcfb keeps a "default-on" layer
 * visible for as long as the system runs, and anything below the layer is
 * whatever the bootloader left in the display engine. Disabling the plane
 * or the CRTC, and unbinding the driver, show an opaque black frame instead.
 */
static void hc16xx_gma_clear_scanout(struct hc16xx_drm *hc)
{
	const struct drm_display_mode *mode = &hc->mode;
	unsigned int x, y;

	if (hc->scanout_is_black)
		return;

	for (y = 0; y < mode->vdisplay; y++) {
		void __iomem *line = hc->scanout + y * hc->pitch;

		for (x = 0; x < mode->hdisplay; x++)
			writel(HC_GMA_OPAQUE_BLACK, line + x * sizeof(u32));
	}
	hc->scanout_is_black = true;
}

/*
 * Primary plane
 */

static const u32 hc16xx_drm_plane_formats[] = {
	DRM_FORMAT_XRGB8888,
	DRM_FORMAT_ARGB8888,
};

static const u64 hc16xx_drm_plane_format_modifiers[] = {
	DRM_FORMAT_MOD_LINEAR,
	DRM_FORMAT_MOD_INVALID
};

static int hc16xx_drm_plane_atomic_check(struct drm_plane *plane,
					 struct drm_atomic_commit *state)
{
	struct drm_plane_state *new_plane_state = drm_atomic_get_new_plane_state(state, plane);
	struct drm_crtc *new_crtc = new_plane_state->crtc;
	struct drm_crtc_state *new_crtc_state = NULL;

	if (new_crtc)
		new_crtc_state = drm_atomic_get_new_crtc_state(state, new_crtc);

	return drm_atomic_helper_check_plane_state(new_plane_state, new_crtc_state,
						   DRM_PLANE_NO_SCALING,
						   DRM_PLANE_NO_SCALING,
						   false, false);
}

/*
 * Copies one damage rectangle, given in framebuffer coordinates, into the
 * scanout buffer. The scanout buffer always holds ARGB8888, the only layer
 * format in use by hcfb on this device; XRGB8888 gets an opaque alpha
 * channel on the way.
 *
 * The VF320's panel is mounted upside down without being mirrored, so the
 * hardware shows the first line in memory at the bottom of the picture.
 * With flip_y the copy therefore goes line by line, and line y of the
 * picture lands in line (height - 1 - y) of the scanout buffer. Userspace
 * and the fbdev emulation see a normally oriented display and must not
 * compensate, which is why no panel-orientation or rotation property is
 * exposed.
 */
static void hc16xx_drm_blit(struct hc16xx_drm *hc, struct drm_plane_state *plane_state,
			    const struct drm_rect *damage)
{
	struct drm_shadow_plane_state *shadow_plane_state = to_drm_shadow_plane_state(plane_state);
	struct drm_framebuffer *fb = plane_state->fb;
	int dx = plane_state->dst.x1 - (plane_state->src.x1 >> 16);
	int dy = plane_state->dst.y1 - (plane_state->src.y1 >> 16);
	unsigned int pitch = hc->pitch;
	struct drm_rect row = *damage;
	int y;

	hc->scanout_is_black = false;
	for (y = damage->y1; y < damage->y2; y++) {
		struct iosys_map dst = IOSYS_MAP_INIT_VADDR_IOMEM(hc->scanout);
		unsigned int line = y + dy;

		if (flip_y)
			line = hc->mode.vdisplay - 1 - line;
		iosys_map_incr(&dst, line * pitch + (damage->x1 + dx) * sizeof(u32));

		row.y1 = y;
		row.y2 = y + 1;
		if (fb->format->format == DRM_FORMAT_XRGB8888)
			drm_fb_xrgb8888_to_argb8888(&dst, &pitch, shadow_plane_state->data,
						    fb, &row, &shadow_plane_state->fmtcnv_state);
		else
			drm_fb_memcpy(&dst, &pitch, shadow_plane_state->data, fb, &row);
	}
}

static void hc16xx_drm_plane_atomic_update(struct drm_plane *plane,
					   struct drm_atomic_commit *state)
{
	struct hc16xx_drm *hc = to_hc16xx_drm(plane->dev);
	struct drm_plane_state *plane_state = drm_atomic_get_new_plane_state(state, plane);
	struct drm_plane_state *old_plane_state = drm_atomic_get_old_plane_state(state, plane);
	struct drm_framebuffer *fb = plane_state->fb;
	struct drm_crtc_state *crtc_state;
	struct drm_atomic_helper_damage_iter iter;
	struct drm_rect damage;
	int idx;

	if (!fb || !plane_state->crtc)
		return;

	/*
	 * An inactive CRTC shows the black frame of atomic_disable; the
	 * commit that activates it again comes with full-plane damage.
	 */
	crtc_state = drm_atomic_get_new_crtc_state(state, plane_state->crtc);
	if (!crtc_state || !crtc_state->active)
		return;

	if (drm_gem_fb_begin_cpu_access(fb, DMA_FROM_DEVICE))
		return;

	if (!drm_dev_enter(&hc->drm, &idx))
		goto out_end_cpu_access;

	drm_atomic_helper_damage_iter_init(&iter, old_plane_state, plane_state);
	drm_atomic_for_each_plane_damage(&iter, &damage)
		hc16xx_drm_blit(hc, plane_state, &damage);

	drm_dev_exit(idx);
out_end_cpu_access:
	drm_gem_fb_end_cpu_access(fb, DMA_FROM_DEVICE);
}

static void hc16xx_drm_plane_atomic_disable(struct drm_plane *plane,
					    struct drm_atomic_commit *state)
{
	struct hc16xx_drm *hc = to_hc16xx_drm(plane->dev);
	int idx;

	if (!drm_dev_enter(&hc->drm, &idx))
		return;

	hc16xx_gma_clear_scanout(hc);

	drm_dev_exit(idx);
}

static const struct drm_plane_helper_funcs hc16xx_drm_plane_helper_funcs = {
	DRM_GEM_SHADOW_PLANE_HELPER_FUNCS,
	.atomic_check = hc16xx_drm_plane_atomic_check,
	.atomic_update = hc16xx_drm_plane_atomic_update,
	.atomic_disable = hc16xx_drm_plane_atomic_disable,
};

static const struct drm_plane_funcs hc16xx_drm_plane_funcs = {
	.update_plane = drm_atomic_helper_update_plane,
	.disable_plane = drm_atomic_helper_disable_plane,
	.destroy = drm_plane_cleanup,
	DRM_GEM_SHADOW_PLANE_FUNCS,
};

/*
 * CRTC
 *
 * VBLANK: no interrupt is wired up. The display-engine interrupt of the
 * SoC (DE_INTR, line 10 of "hichip,generic-intc" in the vendor SDK) is
 * serviced by a vendor library that is not available as source, so the
 * status and acknowledge registers are unknown. VBLANK events therefore
 * come from the DRM vblank timer, which runs at the refresh rate of the
 * fixed mode but is not phase-locked to the real scanout.
 *
 * IRQ HOOK: once those registers are known, request the interrupt in
 * hc16xx_drm_probe(), call drm_crtc_handle_vblank() from the handler and
 * replace DRM_CRTC_VBLANK_TIMER_FUNCS below with enable_vblank and
 * disable_vblank callbacks that unmask and mask it.
 */

static enum drm_mode_status hc16xx_drm_crtc_mode_valid(struct drm_crtc *crtc,
						       const struct drm_display_mode *mode)
{
	struct hc16xx_drm *hc = to_hc16xx_drm(crtc->dev);

	return drm_crtc_helper_mode_valid_fixed(crtc, mode, &hc->mode);
}

static void hc16xx_drm_crtc_atomic_enable(struct drm_crtc *crtc,
					  struct drm_atomic_commit *state)
{
	struct hc16xx_drm *hc = to_hc16xx_drm(crtc->dev);
	int idx;

	if (drm_dev_enter(&hc->drm, &idx)) {
		hc16xx_gma_enable(hc);
		drm_dev_exit(idx);
	}

	drm_crtc_vblank_on(crtc);
}

static void hc16xx_drm_crtc_atomic_disable(struct drm_crtc *crtc,
					   struct drm_atomic_commit *state)
{
	struct hc16xx_drm *hc = to_hc16xx_drm(crtc->dev);
	int idx;

	drm_crtc_vblank_off(crtc);

	if (drm_dev_enter(&hc->drm, &idx)) {
		hc16xx_gma_clear_scanout(hc);
		drm_dev_exit(idx);
	}
}

static const struct drm_crtc_helper_funcs hc16xx_drm_crtc_helper_funcs = {
	.mode_valid = hc16xx_drm_crtc_mode_valid,
	.atomic_check = drm_crtc_helper_atomic_check,
	.atomic_flush = drm_crtc_vblank_atomic_flush,
	.atomic_enable = hc16xx_drm_crtc_atomic_enable,
	.atomic_disable = hc16xx_drm_crtc_atomic_disable,
};

static const struct drm_crtc_funcs hc16xx_drm_crtc_funcs = {
	.atomic_create_state = drm_atomic_helper_crtc_create_state,
	.destroy = drm_crtc_cleanup,
	.set_config = drm_atomic_helper_set_config,
	.page_flip = drm_atomic_helper_page_flip,
	.atomic_duplicate_state = drm_atomic_helper_crtc_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_crtc_destroy_state,
	DRM_CRTC_VBLANK_TIMER_FUNCS,
};

/*
 * Encoder and connector
 */

static const struct drm_encoder_funcs hc16xx_drm_encoder_funcs = {
	.destroy = drm_encoder_cleanup,
};

static int hc16xx_drm_connector_get_modes(struct drm_connector *connector)
{
	struct hc16xx_drm *hc = to_hc16xx_drm(connector->dev);

	return drm_connector_helper_get_modes_fixed(connector, &hc->mode);
}

static const struct drm_connector_helper_funcs hc16xx_drm_connector_helper_funcs = {
	.get_modes = hc16xx_drm_connector_get_modes,
};

static const struct drm_connector_funcs hc16xx_drm_connector_funcs = {
	.atomic_create_state = drm_atomic_helper_connector_create_state,
	.fill_modes = drm_helper_probe_single_connector_modes,
	.destroy = drm_connector_cleanup,
	.atomic_duplicate_state = drm_atomic_helper_connector_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_connector_destroy_state,
};

static const struct drm_mode_config_funcs hc16xx_drm_mode_config_funcs = {
	.fb_create = drm_gem_fb_create_with_dirty,
	.atomic_check = drm_atomic_helper_check,
	.atomic_commit = drm_atomic_helper_commit,
};

/*
 * Panel timings of the VF320 as its stock firmware's device tree gives them
 * (de-engine/VPInitInfo/rgb-cfg/timing-para: 1360x760 total, 30/20/30 and
 * 19/2/19 porches and sync, 60.000 Hz). Only the refresh rate matters here:
 * the display engine is not reprogrammed, the mode is informational and
 * paces the vblank timer.
 */
static const struct drm_display_mode hc16xx_drm_mode_vf320 = {
	DRM_MODE("1280x720", DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
		 62016, 1280, 1310, 1330, 1360, 0, 720, 739, 741, 760, 0, 0),
};

static int hc16xx_drm_modeset_init(struct hc16xx_drm *hc)
{
	struct drm_device *drm = &hc->drm;
	const struct drm_display_mode *mode = &hc->mode;
	int ret;

	ret = drmm_mode_config_init(drm);
	if (ret)
		return ret;

	drm->mode_config.min_width = mode->hdisplay;
	drm->mode_config.max_width = max_t(unsigned int, mode->hdisplay,
					   DRM_SHADOW_PLANE_MAX_WIDTH);
	drm->mode_config.min_height = mode->vdisplay;
	drm->mode_config.max_height = max_t(unsigned int, mode->vdisplay,
					    DRM_SHADOW_PLANE_MAX_HEIGHT);
	drm->mode_config.preferred_depth = 24;
	drm->mode_config.funcs = &hc16xx_drm_mode_config_funcs;

	ret = drm_universal_plane_init(drm, &hc->plane, 0, &hc16xx_drm_plane_funcs,
				       hc16xx_drm_plane_formats,
				       ARRAY_SIZE(hc16xx_drm_plane_formats),
				       hc16xx_drm_plane_format_modifiers,
				       DRM_PLANE_TYPE_PRIMARY, NULL);
	if (ret)
		return ret;
	drm_plane_helper_add(&hc->plane, &hc16xx_drm_plane_helper_funcs);
	drm_plane_enable_fb_damage_clips(&hc->plane);

	ret = drm_crtc_init_with_planes(drm, &hc->crtc, &hc->plane, NULL,
					&hc16xx_drm_crtc_funcs, NULL);
	if (ret)
		return ret;
	drm_crtc_helper_add(&hc->crtc, &hc16xx_drm_crtc_helper_funcs);

	ret = drm_encoder_init(drm, &hc->encoder, &hc16xx_drm_encoder_funcs,
			       DRM_MODE_ENCODER_LVDS, NULL);
	if (ret)
		return ret;
	hc->encoder.possible_crtcs = drm_crtc_mask(&hc->crtc);

	ret = drm_connector_init(drm, &hc->connector, &hc16xx_drm_connector_funcs,
				 DRM_MODE_CONNECTOR_LVDS);
	if (ret)
		return ret;
	drm_connector_helper_add(&hc->connector, &hc16xx_drm_connector_helper_funcs);

	ret = drm_connector_attach_encoder(&hc->connector, &hc->encoder);
	if (ret)
		return ret;

	ret = drm_vblank_init(drm, 1);
	if (ret)
		return ret;

	drm_mode_config_reset(drm);

	return 0;
}

/*
 * DRM driver
 */

DEFINE_DRM_GEM_FOPS(hc16xx_drm_fops);

static const struct drm_driver hc16xx_drm_driver = {
	DRM_GEM_SHMEM_DRIVER_OPS,
	DRM_FBDEV_SHMEM_DRIVER_OPS,
	.name			= DRIVER_NAME,
	.desc			= DRIVER_DESC,
	.major			= DRIVER_MAJOR,
	.minor			= DRIVER_MINOR,
	.driver_features	= DRIVER_ATOMIC | DRIVER_GEM | DRIVER_MODESET,
	.fops			= &hc16xx_drm_fops,
};

/*
 * Platform driver
 */

/*
 * The node is the one hcfb uses and is read the same way. Only what hcfb is
 * known to work with on the VF320 is accepted: a 32-bit, unscaled layer on a
 * static scanout buffer.
 */
static int hc16xx_drm_parse_dt(struct hc16xx_drm *hc, struct device *dev,
			       u32 *buf_start, u32 *buf_len)
{
	struct device_node *np = dev->of_node;
	u32 xres = 1280, yres = 720, bpp = 32, pre_multiply = 1;
	u32 scale[4];
	const char *source;
	u32 start, len;

	of_property_read_u32(np, "xres", &xres);
	of_property_read_u32(np, "yres", &yres);
	of_property_read_u32(np, "bits_per_pixel", &bpp);
	of_property_read_u32(np, "pre-multiply", &pre_multiply);

	if (bpp != 32)
		return dev_err_probe(dev, -EINVAL, "unsupported bits_per_pixel %u\n", bpp);
	if (!xres || !yres || xres > HC_GMA_MAX_SIZE || yres > HC_GMA_MAX_SIZE ||
	    xres * sizeof(u32) > HC_GMA_MAX_PITCH)
		return dev_err_probe(dev, -EINVAL, "unsupported size %ux%u\n", xres, yres);

	if (!of_property_read_u32_array(np, "scale", scale, ARRAY_SIZE(scale)) &&
	    (scale[0] != scale[2] || scale[1] != scale[3]))
		return dev_err_probe(dev, -EINVAL, "scaled layers are not supported\n");

	if (of_property_read_string(np, "buffer-source", &source) || strcmp(source, "static") ||
	    of_property_read_u32_index(np, "buffer-phy-static", 0, &start) ||
	    of_property_read_u32_index(np, "buffer-phy-static", 1, &len))
		return dev_err_probe(dev, -EINVAL, "a static scanout buffer is required\n");

	/* hcfb rounds the start of the buffer up to a page boundary */
	if (len <= PAGE_ALIGN(start) - start)
		return dev_err_probe(dev, -EINVAL, "static scanout buffer too small\n");
	len -= PAGE_ALIGN(start) - start;
	start = PAGE_ALIGN(start);

	if (xres == hc16xx_drm_mode_vf320.hdisplay && yres == hc16xx_drm_mode_vf320.vdisplay) {
		hc->mode = hc16xx_drm_mode_vf320;
	} else {
		const struct drm_display_mode mode = {
			DRM_MODE_INIT(60, xres, yres, 0, 0)
		};

		hc->mode = mode;
		drm_mode_set_name(&hc->mode);
	}
	hc->pitch = xres * sizeof(u32);
	hc->pre_multiply = pre_multiply;

	if (len < HC_GMA_BLOCK_AREA || len - HC_GMA_BLOCK_AREA < yres * hc->pitch)
		return dev_err_probe(dev, -EINVAL,
				     "static scanout buffer too small for %ux%u\n", xres, yres);

	*buf_start = start;
	*buf_len = len;

	return 0;
}

static int hc16xx_drm_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct hc16xx_drm *hc;
	struct drm_device *drm;
	void __iomem *buf;
	u32 buf_start, buf_len;
	int ret;

	hc = devm_drm_dev_alloc(dev, &hc16xx_drm_driver, struct hc16xx_drm, drm);
	if (IS_ERR(hc))
		return PTR_ERR(hc);
	drm = &hc->drm;
	platform_set_drvdata(pdev, hc);

	ret = hc16xx_drm_parse_dt(hc, dev, &buf_start, &buf_len);
	if (ret)
		return ret;

	/*
	 * Both regions are requested exclusively. hcfb does not request
	 * them, but it binds to the same device, so the driver core already
	 * keeps the two apart; this catches every other user.
	 */
	hc->regs = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(hc->regs))
		return dev_err_probe(dev, PTR_ERR(hc->regs),
				     "GMA registers are not available\n");

	if (!devm_request_mem_region(dev, buf_start, buf_len, DRIVER_NAME))
		return dev_err_probe(dev, -EBUSY,
				     "scanout buffer at 0x%08x is already in use\n", buf_start);

	/* uncached, like hcfb: the hardware reads this memory behind the CPU's back */
	buf = devm_ioremap(dev, buf_start, buf_len);
	if (!buf)
		return -ENOMEM;

	hc->scanout = buf;
	hc->scanout_bus = buf_start;
	hc->blocks = buf + buf_len - HC_GMA_BLOCK_AREA;
	hc->blocks_bus = buf_start + buf_len - HC_GMA_BLOCK_AREA;

	ret = hc16xx_drm_modeset_init(hc);
	if (ret)
		return ret;

	ret = drm_dev_register(drm, 0);
	if (ret)
		return ret;

	drm_info(drm, "%ux%u ARGB8888 scanout at 0x%08x, %s, timer vblank\n",
		 hc->mode.hdisplay, hc->mode.vdisplay, hc->scanout_bus,
		 flip_y ? "stored bottom-up" : "stored top-down");

	drm_client_setup(drm, drm_format_info(DRM_FORMAT_XRGB8888));

	return 0;
}

static void hc16xx_drm_remove(struct platform_device *pdev)
{
	struct hc16xx_drm *hc = platform_get_drvdata(pdev);

	drm_dev_unplug(&hc->drm);
	drm_atomic_helper_shutdown(&hc->drm);

	/*
	 * The layer stays enabled and keeps reading its header and pixels
	 * from the scanout region, which is not kernel memory. Do not leave
	 * a stale picture behind.
	 */
	hc16xx_gma_clear_scanout(hc);
}

static void hc16xx_drm_shutdown(struct platform_device *pdev)
{
	struct hc16xx_drm *hc = platform_get_drvdata(pdev);

	drm_atomic_helper_shutdown(&hc->drm);
}

/* No MODULE_DEVICE_TABLE(): see the comment at the top of the file. */
static const struct of_device_id hc16xx_drm_of_match[] = {
	{ .compatible = "hichip,hc16xx-fb", },
	{ }
};

static struct platform_driver hc16xx_drm_platform_driver = {
	.driver = {
		.name = DRIVER_NAME,
		.of_match_table = hc16xx_drm_of_match,
	},
	.probe = hc16xx_drm_probe,
	.remove = hc16xx_drm_remove,
	.shutdown = hc16xx_drm_shutdown,
};

/*
 * A device that is bound to hcfb never reaches hc16xx_drm_probe(); say so
 * instead of loading silently without a DRM device.
 */
static void hc16xx_drm_report_other_driver(void)
{
	struct device_node *np;

	for_each_matching_node(np, hc16xx_drm_of_match) {
		struct platform_device *pdev = of_find_device_by_node(np);

		if (!pdev)
			continue;

		device_lock(&pdev->dev);
		if (pdev->dev.driver && pdev->dev.driver != &hc16xx_drm_platform_driver.driver)
			pr_warn(DRIVER_NAME ": %s is bound to driver \"%s\"; unbind it first\n",
				dev_name(&pdev->dev), pdev->dev.driver->name);
		device_unlock(&pdev->dev);

		put_device(&pdev->dev);
	}
}

static int __init hc16xx_drm_init(void)
{
	int ret;

	if (drm_firmware_drivers_only())
		return -ENODEV;

	ret = platform_driver_register(&hc16xx_drm_platform_driver);
	if (ret)
		return ret;

	hc16xx_drm_report_other_driver();

	return 0;
}
module_init(hc16xx_drm_init);

static void __exit hc16xx_drm_exit(void)
{
	platform_driver_unregister(&hc16xx_drm_platform_driver);
}
module_exit(hc16xx_drm_exit);

MODULE_DESCRIPTION(DRIVER_DESC " DRM driver");
MODULE_LICENSE("GPL");
