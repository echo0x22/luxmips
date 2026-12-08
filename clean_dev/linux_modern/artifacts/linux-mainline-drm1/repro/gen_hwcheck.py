#!/usr/bin/env python3
"""Host-only cross-check: does hc16xx-drm program the GMA exactly like hcfb?

Extracts the relevant functions verbatim from both kernel sources, runs them
against a fake register file seeded with a noise pattern, and compares the
register write trace, the final register contents and the 640-byte block
header. No device access of any kind.
"""
import pathlib, re, subprocess, sys

tree = pathlib.Path(sys.argv[1])
out = pathlib.Path(sys.argv[2])
hcfb = (tree / 'drivers/video/fbdev/hc16xx-fb/hcfb.c').read_text()
filt = (tree / 'drivers/video/fbdev/hc16xx-fb/hc16xx_fb_filter.c').read_text()
drm = (tree / 'drivers/gpu/drm/tiny/hc16xx-drm.c').read_text()


def block(src, start_re):
    """Return the text from the match of start_re through its matching '}' (+ trailer to ';' or newline)."""
    m = re.search(start_re, src, re.M)
    assert m, start_re
    i = src.index('{', m.start())
    depth = 0
    for j in range(i, len(src)):
        if src[j] == '{':
            depth += 1
        elif src[j] == '}':
            depth -= 1
            if depth == 0:
                end = src.index('\n', j)
                return src[m.start():end + 1]
    raise ValueError(start_re)


hcfb_parts = [
    hcfb[hcfb.index('#define HC_GMA_CTL'):hcfb.index('static bool console_flip_y')],
    block(hcfb, r'^typedef struct \{\n\t/\* Dword0 \*/'),
    hcfb[hcfb.index('#define NDWORDS_OF_BLOCK'):hcfb.index('typedef enum {\n\tHCFB_LAYER_TYPE_FULL')],
    block(hcfb, r'^struct hcfb_device \{'),
    block(hcfb, r'^static const hcfb_palette_t default_palette'),
    'static bool fb0_valid = false, fb1_valid = false;\nstatic int gma_dmba_update(struct hcfb_device *fbdev);\n',
] + [block(hcfb, r'^static (?:void|int) %s\([^;{]*\)\s*\{' % name) for name in (
    'gma_set_mask', 'gma_clear_mask', 'gma_show_onoff', 'gma_set_line_buf_combination',
    'gma_update_screen', 'set_csc_bypass', 'set_enhance_sharpness', 'set_global_alpha',
    'hcfb_update', 'hcfb_set_scale', 'alloc_palette', 'set_palette', 'gma_dmba_update',
    'hcfb_set_color_format', 'hcfb_hwinit', 'hcfb_set_default_var', 'hcfb_check_var')]
# hcfb_set_scale() only reaches set_scale_coef() when scaling; make that an abort.
filt_parts = [block(filt, r'^static int enhance_coef_default_bt709'),
              block(filt, r'^static int enhance_coef_default_bt601'),
              block(filt, r'^int generate_enhance_coef\(')]

drm_parts = [
    drm[drm.index('#define HC_GMA_CTL\t'):drm.index('static bool flip_y')],
] + [block(drm, r'^static void %s\(' % name) for name in (
    'hc16xx_gma_hold', 'hc16xx_gma_build_block', 'hc16xx_gma_enable')]

shim = r'''
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/fb.h>

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef int32_t s32;
typedef unsigned long dma_addr_t;
typedef int spinlock_t; typedef int wait_queue_head_t;
struct device { int dummy; };
#define __iomem
#define BIT(n) (1u << (n))
#define GENMASK(h, l) ((~0u >> (31 - (h))) & (~0u << (l)))
#define FIELD_PREP(mask, val) (((u32)(val) << __builtin_ctz(mask)) & (mask))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define ALIGN(x, a) (((x) + (a) - 1) & ~((unsigned long)(a) - 1))
#define SZ_4K 4096
#define GFP_KERNEL 0
#define kmalloc(n, f) malloc(n)
#define kfree(p) free(p)
#define WARN(c, ...) do { if (c) abort(); } while (0)
#define printk(...) do { } while (0)
#define fb_err(info, ...) abort()
#define spin_lock_irqsave(l, f) ((void)(f))
#define spin_unlock_irqrestore(l, f) ((void)(f))
#define init_waitqueue_head(w) ((void)(w))
#define CPHYSADDR(a) ((unsigned long)(a) & 0x1fffffffUL)

/* fake GMA register file + write trace */
static uint8_t regfile[0x1000];
static struct { u32 off, val; } trace[2][64];
static unsigned int ntrace[2], side;
static bool is_reg(const void *p)
{
	return (const uint8_t *)p >= regfile && (const uint8_t *)p < regfile + sizeof(regfile);
}
static u32 readl(const void *p) { u32 v; memcpy(&v, p, 4); return v; }
static void writel(u32 v, void *p)
{
	if (is_reg(p)) {
		trace[side][ntrace[side]].off = (uint8_t *)p - regfile;
		trace[side][ntrace[side]++].val = v;
	}
	memcpy(p, &v, 4);
}
'''

hcfb_shim = r'''
#include "hcuapi/fb.h"
struct fb_info { struct fb_var_screeninfo var; struct fb_fix_screeninfo fix; void *par; };
struct hcfb_device;
static void *hc_dma_set_uncached(void *addr, size_t size) { (void)size; return addr; }
static void set_scale_coef(struct hcfb_device *fbdev) { (void)fbdev; abort(); }
static void palette_yuv2rgb(uint8_t *bgra, uint8_t *yuva, bool m, bool b)
{ (void)bgra; (void)yuva; (void)m; (void)b; abort(); }
int generate_enhance_coef(int *coef, hcfb_enhance_t *enhance);
'''

drm_shim = r'''
struct drm_display_mode { unsigned int hdisplay, vdisplay; };
struct hc16xx_drm {
	struct drm_display_mode mode;
	void *regs, *scanout, *blocks;
	u32 scanout_bus, blocks_bus;
	unsigned int pitch, next_block;
	bool pre_multiply, scanout_is_black;
	u32 block[160];
};
'''

main = r'''
static void seed(u32 s)
{
	unsigned int i;
	for (i = 0; i < sizeof(regfile); i++) {
		s = s * 1664525u + 1013904223u;
		regfile[i] = s >> 24;
	}
}

int main(void)
{
	static uint8_t after[2][sizeof(regfile)];
	static u32 drm_blocks[SZ_4K / 4];
	unsigned int run, i, fail = 0;
	u32 *ref = NULL;

	for (run = 0; run < 64; run++) {
		/* --- reference: hcfb as it runs for the VF320 device tree --- */
		struct hcfb_device *fbdev = calloc(1, sizeof(*fbdev));
		struct fb_info info = { .par = fbdev };
		hcfb_scale_t scale = { 1280, 720, 1280, 720 };	/* DT: scale */
		struct hc16xx_drm hc = { 0 };

		side = 0; ntrace[0] = ntrace[1] = 0;
		seed(run * 2654435761u + 1);
		fbdev->iobase = regfile;
		hcfb_set_default_var(&info.var);		/* DT values equal the defaults */
		if (hcfb_check_var(&info.var, &info)) abort();
		fbdev->pre_multiply = true;			/* DT: no "pre-multiply" */
		hcfb_set_scale(&info, &scale);			/* probe; fb_mem still NULL */
		fbdev->buffer_source = HCFB_BUFFER_SOURCE_STATIC_ALLOC;
		fbdev->fb_mem = (unsigned char *)(0xa0000000UL + 0x04700000UL); /* ioremap() */
		alloc_palette(fbdev);				/* end of hcfb_alloc_mem() */
		/* register_framebuffer() -> fbcon -> hcfb_open(): fb0_valid is still false */
		hcfb_hwinit(fbdev, &info.var);
		fbdev->hwinited = 1;
		gma_dmba_update(fbdev);
		gma_show_onoff(fbdev, true);			/* DT: default-on */
		memcpy(after[0], regfile, sizeof(regfile));
		ref = fbdev->block[0]->buf;

		/* --- hc16xx-drm, same initial register contents --- */
		side = 1;
		seed(run * 2654435761u + 1);
		memset(drm_blocks, run & 1 ? 0xa5 : 0, sizeof(drm_blocks));
		hc.mode.hdisplay = 1280; hc.mode.vdisplay = 720;
		hc.regs = regfile; hc.blocks = drm_blocks;
		hc.scanout_bus = 0x04700000; hc.blocks_bus = 0x04aff000;
		hc.pitch = 1280 * 4; hc.pre_multiply = true;
		hc.next_block = run & 1;
		hc16xx_gma_enable(&hc);
		memcpy(after[1], regfile, sizeof(regfile));

		if (sizeof(gma_dmba_block_t) != HC_GMA_BLOCK_SIZE) { puts("block size differs"); fail = 1; }
		if (memcmp(ref, (uint8_t *)drm_blocks + (run & 1) * HC_GMA_BLOCK_SIZE, HC_GMA_BLOCK_SIZE)) {
			puts("block header differs");
			for (i = 0; i < 160; i++) {
				u32 d = drm_blocks[(run & 1) * 160 + i];
				if (ref[i] != d) printf("  dword %u: hcfb %08x drm %08x\n", i, ref[i], d);
			}
			fail = 1;
		}
		if (ntrace[0] != ntrace[1]) { printf("trace length %u vs %u\n", ntrace[0], ntrace[1]); fail = 1; }
		for (i = 0; i < ntrace[0] && i < ntrace[1]; i++) {
			bool dmba = trace[0][i].off == HC_GMA_DMBA;
			if (trace[0][i].off != trace[1][i].off ||
			    (!dmba && trace[0][i].val != trace[1][i].val)) {
				printf("write %u: hcfb %03x=%08x drm %03x=%08x\n", i, trace[0][i].off,
				       trace[0][i].val, trace[1][i].off, trace[1][i].val);
				fail = 1;
			}
			if (dmba && trace[1][i].val != 0x04aff000 + (run & 1) * HC_GMA_BLOCK_SIZE) {
				printf("DMBA %08x\n", trace[1][i].val); fail = 1;
			}
		}
		memset(after[0] + HC_GMA_DMBA, 0, 4); memset(after[1] + HC_GMA_DMBA, 0, 4);
		if (memcmp(after[0], after[1], sizeof(regfile))) { puts("final registers differ"); fail = 1; }
		if (run == 0) {
			printf("hcfb write trace (%u writes):", ntrace[0]);
			for (i = 0; i < ntrace[0]; i++) printf(" %03x", trace[0][i].off);
			printf("\nblock header dwords 0..9:");
			for (i = 0; i < 10; i++) printf(" %08x", ref[i]);
			printf("\nenhance dwords 144..156:");
			for (i = 144; i < 157; i++) printf(" %d", (int)ref[i]);
			printf("\n");
		}
		if (fail) return 1;
	}
	printf("OK: %u runs, register writes, final registers and block header identical\n", run);
	return 0;
}
'''

out.write_text('/* GENERATED by gen_hwcheck.py from the kernel sources - do not edit */\n' + shim +
               '\n/* ===== hcfb.c (verbatim extracts) ===== */\n' + hcfb_shim + '\n'.join(hcfb_parts) +
               '\n/* ===== hc16xx_fb_filter.c (verbatim extracts) ===== */\n' +
               '#define FLOOR(x,y) 0\n' + '\n'.join(filt_parts) +
               '\n/* ===== hc16xx-drm.c (verbatim extracts) ===== */\n' + drm_shim + '\n'.join(drm_parts) + main)
