#!/usr/bin/env python3
"""Run the drm1 framebuffer mode-change implementation with fake shadow and active GMA registers."""
import argparse
from pathlib import Path
import subprocess
import tempfile

SOURCE = Path(__file__).resolve().parents[2] / 'worktrees/linux-7.4-rc5/drivers/video/fbdev/hc16xx-fb/hcfb.c'

PRELUDE = r'''
#include <assert.h>
#include <stdbool.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
typedef uint32_t u32;
#define BIT(n) (1u << (n))
#define HC_GMA_CTL 0x300
#define HC_GMA_MASK 0x350
#define HC_GMA_CTL_HW 0xb00
#define FB_VMODE_YWRAP 1
#define FB_VISUAL_PSEUDOCOLOR 3
#define FB_VISUAL_TRUECOLOR 2
#define msecs_to_jiffies(ms) (ms)
#define time_after_eq(now, deadline) ((long)((now) - (deadline)) >= 0)
#define current NULL
#define fb_err(...) ((void)0)
static unsigned long jiffies, writes, waits;
static int commit_after, interrupt_after, configured;
static u32 reg[0xc00/4];
struct hcfb_device {
    void *iobase;
    bool gma_onoff, hwinited;
    u32 bits_per_pixel, src_w, src_h, green_length, transp_length;
};
struct fb_var_screeninfo {
    unsigned xres, yres, xres_virtual, bits_per_pixel, vmode;
    struct { unsigned length; } green, transp;
};
struct fb_info {
    struct hcfb_device *par;
    struct fb_var_screeninfo var;
    struct { unsigned line_length, visual; } fix;
};
static u32 readl(const void *p) {return *(const u32 *)p;}
static void writel(u32 v,void *p) {
    assert(p == &reg[HC_GMA_CTL/4] || p == &reg[HC_GMA_MASK/4]);
    if (p==&reg[HC_GMA_CTL/4]) {assert(reg[HC_GMA_MASK/4]&1);writes++;}
    *(u32 *)p=v;
}
static int signal_pending(const void *p) {(void)p;return interrupt_after>=0 && waits>=(unsigned)interrupt_after;}
static unsigned msleep_interruptible(unsigned ms) {
    if (++waits>90) {fputs("stuck waiting for GMA latch\n",stderr);exit(1);}
    jiffies+=ms;
    if (commit_after>=0 && waits>=(unsigned)commit_after)
        reg[HC_GMA_CTL_HW/4]=reg[HC_GMA_CTL/4];
    return signal_pending(NULL) ? ms : 0;
}
static void hcfb_set_color_format(struct hcfb_device *d,struct fb_var_screeninfo *v) {(void)d;(void)v;configured++;}
static int hcfb_alloc_mem(struct fb_info *i) {(void)i;configured++;return 0;}
static void hcfb_update(struct hcfb_device *d,struct fb_var_screeninfo *v) {(void)d;(void)v;configured++;}
static int gma_dmba_update(struct hcfb_device *d) {(void)d;configured++;return 0;}
'''
CASES = r'''
static void trial(int commit_at, int interrupt_at, bool shadow, int result) {
    commit_after=commit_at;interrupt_after=interrupt_at;
    /* Exercise the deadline across unsigned timer wrap. */
    jiffies=~0ul-36;writes=waits=configured=0;
    reg[HC_GMA_CTL/4]=0x100|shadow;reg[HC_GMA_CTL_HW/4]=0x101;reg[HC_GMA_MASK/4]=0x200;
    struct hcfb_device d={.iobase=reg,.gma_onoff=true,.hwinited=true,.bits_per_pixel=8,
        .src_w=1280,.src_h=720,.green_length=8,.transp_length=8};
    struct fb_info i={.par=&d,.var={.xres=1280,.xres_virtual=1280,.yres=720,
        .bits_per_pixel=32,.green.length=8,.transp.length=8},.fix={1280,FB_VISUAL_PSEUDOCOLOR}};
    assert(hcfb_set_par(&i)==result);
    assert(d.gma_onoff && reg[HC_GMA_MASK/4]==0x200 && writes==2);
    if(result) {
        assert(!configured && i.fix.line_length==1280 && i.fix.visual==FB_VISUAL_PSEUDOCOLOR);
        assert(reg[HC_GMA_CTL/4]==(0x100u|shadow));
        assert(waits<=40);
    } else {
        assert(configured==4 && waits==3 && i.fix.line_length==5120 && i.fix.visual==FB_VISUAL_TRUECOLOR);
        assert(reg[HC_GMA_CTL/4]==0x101);
    }
}
int main(void) {
    trial(-1,-1,true,-ETIMEDOUT);
    trial(-1,2,true,-EINTR);
    trial(-1,2,false,-EINTR);
    trial(3,-1,true,0);
    puts("GMA delayed latch, permanent stall, signal, timer wrap, shadow and framebuffer metadata rollback passed");
    return 0;
}
'''

def run_test(source, compiler, qemu):
    src = source.read_text()

    def section(begin, end):
        start = src.index(begin)
        return src[start:src.index(end, start)]

    text = (PRELUDE + section('static void gma_set_mask(', 'static void gma_set_line_buf_combination(')
            + section('static int hcfb_set_par(', 'static int hcfb_ioctl(') + CASES)
    with tempfile.TemporaryDirectory() as tmp:
        main_c = Path(tmp) / 'test.c'
        exe = Path(tmp) / 'test'
        main_c.write_text(text)
        cmd = [compiler, '-O2', '-std=gnu11', '-Wall', '-Wextra', '-Werror']
        if qemu:
            cmd += ['-march=74kc', '-static']
        subprocess.run([*cmd, str(main_c), '-o', str(exe)], check=True)
        runner = ['qemu-mipsel-static', '-cpu', '74Kf'] if qemu else []
        subprocess.run([*runner, str(exe)], check=True)


def test_fb_mode_latch():
    run_test(SOURCE, 'cc', False)

if __name__=='__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, default=SOURCE)
    parser.add_argument('--cc', default='cc')
    parser.add_argument('--qemu', action='store_true')
    args = parser.parse_args()
    run_test(args.source, args.cc, args.qemu)
